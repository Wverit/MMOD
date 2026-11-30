// Code signatures: finding where a pointer chain starts again after the game is updated (see
// pointer.hpp). The game's code refers to the chain's static start (a global variable) in
// instructions like `mov rax, [rip+x]`; those instructions' bytes, with the parts an update changes
// left out, find the instruction in the new version, and it says where the variable is now.

#include "mmod/core/pointer.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <tuple>

#include "mmod/core/disasm.hpp"
#include "mmod/core/pe.hpp"
#include "mmod/core/xref.hpp"

namespace mmod {
namespace {

// A signature's bytes: fixed ones, wildcards (??) and the operand (**: the 4 bytes that say where
// the variable is). `end`: where the instruction ends (64-bit code: the operand is relative to it),
// or -1 when the operand is the variable's address itself (32-bit code).
struct Pattern {
    std::vector<std::uint8_t> bytes;
    std::vector<bool> fixed;
    int operand = -1;
    int end = -1;
};

std::optional<Pattern> parse(std::string_view text) {
    Pattern p;
    std::istringstream in{std::string(text)};
    std::string token;
    while (in >> token) {
        if (token == "|") {
            p.end = static_cast<int>(p.bytes.size());
        } else if (token == "**") {
            if (p.operand < 0) p.operand = static_cast<int>(p.bytes.size());
            p.bytes.push_back(0);
            p.fixed.push_back(false);
        } else if (token == "??" || token == "?") {
            p.bytes.push_back(0);
            p.fixed.push_back(false);
        } else if (token.size() == 2 && std::isxdigit(static_cast<unsigned char>(token[0])) &&
                   std::isxdigit(static_cast<unsigned char>(token[1]))) {
            p.bytes.push_back(static_cast<std::uint8_t>(std::stoul(token, nullptr, 16)));
            p.fixed.push_back(true);
        } else {
            return std::nullopt;
        }
    }
    if (p.operand < 0 || p.operand + 4 > static_cast<int>(p.bytes.size())) return std::nullopt;
    return p;
}

std::string format(const Pattern& p) {
    std::string out;
    for (std::size_t i = 0; i < p.bytes.size(); ++i) {
        if (static_cast<int>(i) == p.end) out += "| ";
        if (static_cast<int>(i) >= p.operand && static_cast<int>(i) < p.operand + 4) {
            out += "** ";
        } else if (!p.fixed[i]) {
            out += "?? ";
        } else {
            char byte[4];
            std::snprintf(byte, sizeof(byte), "%02X ", p.bytes[i]);
            out += byte;
        }
    }
    if (p.end == static_cast<int>(p.bytes.size())) out += "| ";
    if (!out.empty()) out.pop_back();
    return out;
}

// A module's code, read once.
struct Section {
    Address address = 0;
    std::vector<std::uint8_t> bytes;
};

std::vector<Section> readCode(const Process& process, const ModuleInfo& module) {
    std::vector<Section> out;
    const auto image = PeImage::from_process(process, module.base);
    if (!image) return out;
    for (const auto& [start, size] : code_ranges(*image, module.base)) {
        Section s;
        s.address = start;
        s.bytes.resize(size);
        s.bytes.resize(process.read(start, s.bytes.data(), size));
        if (!s.bytes.empty()) out.push_back(std::move(s));
    }
    return out;
}

// Where `p` matches in the code, up to `max` places.
std::vector<Address> matches(const std::vector<Section>& code, const Pattern& p, std::size_t max) {
    std::vector<Address> out;
    const std::size_t n = p.bytes.size();
    // The first fixed byte, to skip quickly.
    std::size_t lead = 0;
    while (lead < n && !p.fixed[lead]) ++lead;
    for (const auto& s : code) {
        if (s.bytes.size() < n) continue;
        const std::uint8_t* data = s.bytes.data();
        const std::size_t last = s.bytes.size() - n;
        for (std::size_t i = 0; i <= last; ++i) {
            if (lead < n) {
                const void* hit = std::memchr(data + i + lead, p.bytes[lead], last - i + 1);
                if (!hit) break;
                i = static_cast<std::size_t>(static_cast<const std::uint8_t*>(hit) - data) - lead;
            }
            bool match = true;
            for (std::size_t k = 0; k < n && match; ++k) match = !p.fixed[k] || data[i + k] == p.bytes[k];
            if (match) {
                out.push_back(s.address + i);
                if (out.size() >= max) return out;
            }
        }
    }
    return out;
}

// Where the variable is, from a match of `p` at `at`.
std::optional<Address> target(const Process& process, const Pattern& p, Address at) {
    if (p.end >= 0) {
        const auto disp = process.read<std::int32_t>(at + static_cast<Address>(p.operand));
        if (!disp) return std::nullopt;
        return at + static_cast<Address>(p.end) + static_cast<Address>(static_cast<std::int64_t>(*disp));
    }
    const auto absolute = process.read<std::uint32_t>(at + static_cast<Address>(p.operand));
    if (!absolute) return std::nullopt;
    return static_cast<Address>(*absolute);
}

std::uint8_t byteAt(const std::vector<Section>& code, Address a, bool* ok) {
    for (const auto& s : code) {
        if (a >= s.address && a < s.address + s.bytes.size()) return s.bytes[static_cast<std::size_t>(a - s.address)];
    }
    *ok = false;
    return 0;
}

// Where a 4-byte displacement in `i` leads `want` (relative to the instruction's end): its offset
// in the instruction, or -1.
int displacementTo(const Instruction& i, Address want) {
    for (int k = static_cast<int>(i.length) - 4; k >= 1; --k) {
        std::int32_t disp = 0;
        std::memcpy(&disp, i.bytes.data() + k, 4);
        if (i.address + i.length + static_cast<Address>(static_cast<std::int64_t>(disp)) == want) return k;
    }
    return -1;
}

// 64-bit code: starts at an instruction that refers to `slot` RIP-relatively, and takes the
// instructions after it until the bytes are found only there. Relative jumps and calls and
// other RIP-relative operands are left out (an update moves what they point at).
std::optional<Pattern> fromReference64(const Process& process, const std::vector<Section>& code, Address from,
                                       Address slot) {
    Pattern p;
    Address at = from;
    for (int count = 0; count < 12 && p.bytes.size() < 64; ++count) {
        std::uint8_t raw[16] = {};
        if (process.read(at, raw, sizeof(raw)) == 0) return std::nullopt;
        const auto i = decode(raw, at);
        if (!i || i->length == 0) return std::nullopt;
        const std::size_t start = p.bytes.size();
        for (std::size_t b = 0; b < i->length; ++b) {
            p.bytes.push_back(i->bytes[b]);
            p.fixed.push_back(true);
        }
        auto wildcard = [&](int offset, int size) {
            for (int b = 0; b < size; ++b) p.fixed[start + static_cast<std::size_t>(offset + b)] = false;
        };
        if (count == 0) {
            const int k = displacementTo(*i, slot);
            if (k < 0) return std::nullopt;
            wildcard(k, 4);
            p.operand = static_cast<int>(start) + k;
            p.end = static_cast<int>(start + i->length);
        } else {
            if (i->memory_target) {
                if (const int k = displacementTo(*i, *i->memory_target); k >= 0) wildcard(k, 4);
            }
            if (i->target) {  // a relative jump or call: its last 1 or 4 bytes
                if (const int k = displacementTo(*i, *i->target); k >= 0) {
                    wildcard(k, 4);
                } else {
                    wildcard(static_cast<int>(i->length) - 1, 1);
                }
            }
        }
        at += i->length;
        if (p.bytes.size() >= 8 && matches(code, p, 2).size() == 1) return p;
        if (i->text.starts_with("ret") || i->text.starts_with("int3")) break;
    }
    return std::nullopt;
}

// 32-bit code: the variable's address is written into the instruction itself. Bytes around it,
// with other addresses in the module (they move with an update too) and call/jump distances left
// out, growing until they're found only there.
std::optional<Pattern> fromReference32(const std::vector<Section>& code, const ModuleInfo& module, Address operand) {
    for (int before = 2; before <= 8; before += 2) {
        for (int after = 4; after <= 40; after += 4) {
            Pattern p;
            bool ok = true;
            const Address start = operand - static_cast<Address>(before);
            const int length = before + 4 + after;
            for (int k = 0; k < length; ++k) {
                p.bytes.push_back(byteAt(code, start + static_cast<Address>(k), &ok));
                p.fixed.push_back(true);
            }
            if (!ok) break;
            p.operand = before;
            for (int k = 0; k < 4; ++k) p.fixed[static_cast<std::size_t>(before + k)] = false;
            for (int k = 0; k + 4 <= length; ++k) {
                std::uint32_t v = 0;
                std::memcpy(&v, p.bytes.data() + k, 4);
                const bool address = v >= module.base && v < module.base + module.size;
                const bool relative = k >= 1 && (p.bytes[static_cast<std::size_t>(k - 1)] == 0xE8 || p.bytes[static_cast<std::size_t>(k - 1)] == 0xE9) &&
                                      [&] {
                                          const Address to = start + static_cast<Address>(k) + 4 +
                                                             static_cast<Address>(static_cast<std::int64_t>(static_cast<std::int32_t>(v)));
                                          return to >= module.base && to < module.base + module.size;
                                      }();
                if (address || relative) {
                    for (int b = 0; b < 4; ++b) p.fixed[static_cast<std::size_t>(k + b)] = false;
                }
            }
            // A call or jump cut off at the start: the end of its distance is in, and changes too.
            for (int k = 1; k <= 4; ++k) {
                bool readable = true;
                const auto b = byteAt(code, start - static_cast<Address>(k), &readable);
                if (readable && (b == 0xE8 || b == 0xE9)) {
                    for (int j = 0; j < 4 - k + 1 && j < before; ++j) p.fixed[static_cast<std::size_t>(j)] = false;
                    break;
                }
            }
            // A call or jump cut off by the end: its distance (whatever of it is in) changes too.
            for (int k = std::max(0, length - 4); k < length; ++k) {
                const auto b = p.bytes[static_cast<std::size_t>(k)];
                if (k > before + 3 && (b == 0xE8 || b == 0xE9) && p.fixed[static_cast<std::size_t>(k)]) {
                    for (int j = k + 1; j < length; ++j) p.fixed[static_cast<std::size_t>(j)] = false;
                    break;
                }
            }
            if (matches(code, p, 2).size() == 1) return p;
        }
    }
    return std::nullopt;
}

std::mutex g_cacheLock;
// (process, module base, signature) -> where it leads (0: not found).
std::map<std::tuple<std::uint32_t, Address, std::string>, Address> g_cache;

}  // namespace

std::optional<std::string> make_signature(const Process& process, const ModuleMap& modules, Address slot, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<std::string> {
        if (error) *error = why;
        return std::nullopt;
    };
    const ModuleInfo* module = modules.find(slot);
    if (!module) return fail("It isn't inside one of the game's modules, so there's no code to find it by.");
    const auto code = readCode(process, *module);
    if (code.empty()) return fail("Can't read the code of the module it's in.");
    // Big games have a lot of code to search: a few seconds at most.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    auto late = [&] { return std::chrono::steady_clock::now() > deadline; };
    if (process.pointer_size() == 8) {
        Ranges ranges;
        for (const auto& s : code) ranges.emplace_back(s.address, s.bytes.size());
        for (const auto& ref : find_references(process_reader(process), ranges, slot, 16)) {
            if (late()) break;
            if (ref.kind == ReferenceKind::Call || ref.kind == ReferenceKind::Jump) continue;
            if (auto p = fromReference64(process, code, ref.from, slot)) return format(*p);
        }
    } else {
        const auto value = static_cast<std::uint32_t>(slot);
        int tried = 0;
        for (const auto& s : code) {
            for (std::size_t i = 0; i + 4 <= s.bytes.size() && tried < 16; ++i) {
                if (std::memcmp(s.bytes.data() + i, &value, 4) != 0) continue;
                if (late()) break;
                ++tried;
                if (auto p = fromReference32(code, *module, s.address + i)) return format(*p);
            }
        }
    }
    return fail("No code in the game was found that uses it in a way that can be recognised again.");
}

std::optional<Address> find_signature(const Process& process, const ModuleMap& modules, const std::wstring& module,
                                      const std::string& signature) {
    const auto p = parse(signature);
    if (!p) return std::nullopt;
    const auto base = modules.base_of(module);
    if (!base) return std::nullopt;
    const auto key = std::make_tuple(process.pid(), *base, signature);
    {
        std::lock_guard lock(g_cacheLock);
        if (const auto it = g_cache.find(key); it != g_cache.end()) {
            if (!it->second) return std::nullopt;
            return it->second;
        }
    }
    const ModuleInfo* info = modules.find(*base);
    Address found = 0;
    if (info) {
        const auto hits = matches(readCode(process, *info), *p, 2);
        if (hits.size() == 1) found = target(process, *p, hits.front()).value_or(0);
    }
    std::lock_guard lock(g_cacheLock);
    if (g_cache.size() > 4096) g_cache.clear();
    g_cache[key] = found;
    if (!found) return std::nullopt;
    return found;
}

}  // namespace mmod
