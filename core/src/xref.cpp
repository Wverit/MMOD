#include "mmod/core/xref.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <set>

#include "mmod/core/disasm.hpp"

namespace mmod {
namespace {

constexpr std::size_t kChunk = 1 << 20;
constexpr std::size_t kOverlap = 32;  // so instructions across chunk edges are seen

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Walks `ranges` in overlapping chunks: fn(buffer, size, address of buffer[0], bytes that are new).
template <class Fn>
void scan(const ByteReader& read, const Ranges& ranges, Fn fn) {
    std::vector<std::uint8_t> buffer(kChunk + kOverlap);
    for (const auto& [start, size] : ranges) {
        for (std::size_t at = 0; at < size; at += kChunk) {
            const std::size_t want = std::min(kChunk + kOverlap, size - at);
            const std::size_t got = read(start + at, buffer.data(), want);
            if (got == 0) continue;
            const std::size_t fresh = std::min(got, kChunk);
            if (!fn(buffer.data(), got, start + at, fresh)) return;
        }
    }
}

}  // namespace

std::string_view to_string(ReferenceKind kind) noexcept {
    switch (kind) {
        case ReferenceKind::Call: return "call";
        case ReferenceKind::Jump: return "jump";
        case ReferenceKind::Read: return "read";
        case ReferenceKind::Write: return "write";
        case ReferenceKind::Address: return "address";
    }
    return "?";
}

std::vector<CodeReference> find_references(const ByteReader& read, const Ranges& ranges, Address target,
                                           std::size_t max, const std::vector<Address>& pointer_slots) {
    std::vector<CodeReference> out;
    std::set<Address> seen;
    const std::set<Address> slotSet(pointer_slots.begin(), pointer_slots.end());
    // Candidates are found arithmetically (a 32-bit displacement that would point at the target,
    // or at a slot), then confirmed by decoding the instruction around them.
    Address lowest = target;
    Address highest = target;
    for (const Address slot : pointer_slots) {
        lowest = std::min(lowest, slot);
        highest = std::max(highest, slot);
    }
    auto matches = [&](Address value) {
        if (value < lowest || value > highest) return false;  // (most positions end here)
        return value == target || slotSet.count(value) != 0;
    };
    scan(read, ranges, [&](const std::uint8_t* bytes, std::size_t size, Address base, std::size_t fresh) {
        // (Up to a few bytes past the new part: an instruction may start just before the next chunk.)
        for (std::size_t j = 1; j + 4 <= size && j < fresh + 12; ++j) {
            std::int32_t disp = 0;
            std::memcpy(&disp, bytes + j, 4);
            // The instruction ends 0, 1, 2 or 4 bytes after the displacement (an immediate after it).
            bool candidate = false;
            for (const int imm : {0, 1, 2, 4}) {
                const Address next = base + j + 4 + static_cast<Address>(imm);
                if (matches(next + static_cast<Address>(static_cast<std::int64_t>(disp)))) candidate = true;
            }
            if (!candidate) continue;
            // Decode from a few bytes back: the instruction holding this displacement.
            for (std::size_t back = 1; back <= 10 && back <= j; ++back) {
                const std::size_t s = j - back;
                if (s >= fresh) continue;  // starts in the next chunk: found there
                const auto i = decode({bytes + s, size - s}, base + s);
                if (!i || s + i->length < j + 4 || s + i->length > j + 4 + 4) continue;
                const Address from = base + s;
                if (seen.count(from)) break;
                CodeReference r;
                r.from = from;
                r.text = i->text;
                const bool isCall = i->text.rfind("call", 0) == 0;
                const bool isJump = !isCall && i->is_branch && i->text.rfind("ret", 0) != 0;
                if (i->target && *i->target == target) {
                    r.kind = isCall ? ReferenceKind::Call : ReferenceKind::Jump;
                } else if (i->memory_target && matches(*i->memory_target)) {
                    if (isCall || isJump) {
                        r.kind = isCall ? ReferenceKind::Call : ReferenceKind::Jump;  // through a pointer slot
                    } else if (slotSet.count(*i->memory_target)) {
                        continue;  // reading a slot without calling through it: not a use of the target
                    } else if (i->takes_address) {
                        r.kind = ReferenceKind::Address;
                    } else if (i->writes_memory) {
                        r.kind = ReferenceKind::Write;
                    } else {
                        r.kind = ReferenceKind::Read;
                    }
                } else {
                    continue;
                }
                seen.insert(from);
                out.push_back(std::move(r));
                break;
            }
            if (out.size() >= max) return false;
        }
        return true;
    });
    std::sort(out.begin(), out.end(), [](const CodeReference& a, const CodeReference& b) { return a.from < b.from; });
    return out;
}

std::vector<FoundString> find_strings(const ByteReader& read, const Ranges& ranges, std::size_t min_length,
                                      std::string_view filter, std::size_t max) {
    std::vector<FoundString> out;
    const std::string wanted = lower(filter);
    std::set<Address> seen;
    auto printable = [](unsigned c) { return (c >= 0x20 && c < 0x7F) || c == '\t'; };
    auto keep = [&](Address at, std::string text, bool wide) {
        if (text.size() < min_length || seen.count(at)) return;
        if (!wanted.empty() && lower(text).find(wanted) == std::string::npos) return;
        seen.insert(at);
        out.push_back({at, std::move(text), wide});
    };
    const std::size_t longest = 4096;
    scan(read, ranges, [&](const std::uint8_t* bytes, std::size_t size, Address base, std::size_t fresh) {
        for (std::size_t i = 0; i < fresh && out.size() < max;) {
            // ASCII: a run ending at a zero byte (or the end of what's read).
            std::size_t n = 0;
            while (i + n < size && n < longest && printable(bytes[i + n])) ++n;
            if (n >= min_length && (i + n >= size || bytes[i + n] == 0)) {
                keep(base + i, std::string(reinterpret_cast<const char*>(bytes + i), n), false);
                i += n;
                continue;
            }
            // UTF-16 (ASCII range): character, zero, character, zero...
            std::size_t w = 0;
            while (i + 2 * w + 1 < size && w < longest && printable(bytes[i + 2 * w]) && bytes[i + 2 * w + 1] == 0) ++w;
            if (w >= min_length) {
                std::string text;
                for (std::size_t k = 0; k < w; ++k) text += static_cast<char>(bytes[i + 2 * k]);
                keep(base + i, std::move(text), true);
                i += 2 * w;
                continue;
            }
            i += n > 0 ? n : 1;
        }
        return out.size() < max;
    });
    std::sort(out.begin(), out.end(), [](const FoundString& a, const FoundString& b) { return a.address < b.address; });
    return out;
}

Ranges code_ranges(const PeImage& image, Address base) {
    Ranges out;
    for (const auto& s : image.sections()) {
        if (s.executable()) out.emplace_back(base + s.rva, std::max(s.size, s.file_size));
    }
    return out;
}

Ranges data_ranges(const PeImage& image, Address base) {
    Ranges out;
    for (const auto& s : image.sections()) {
        const bool discardable = (s.characteristics & IMAGE_SCN_MEM_DISCARDABLE) != 0;
        if (!s.executable() && !discardable && (s.characteristics & IMAGE_SCN_MEM_READ)) {
            out.emplace_back(base + s.rva, std::max(s.size, s.file_size));
        }
    }
    return out;
}

ByteReader process_reader(const Process& process) {
    return [&process](Address at, void* out, std::size_t size) {
        std::size_t got = process.read(at, out, size);
        if (got == 0 && size > 0x1000) {
            // Part of it may be unreadable: take what's readable, page by page.
            auto* bytes = static_cast<std::uint8_t*>(out);
            std::memset(bytes, 0, size);
            for (std::size_t off = 0; off < size; off += 0x1000) {
                got += process.read(at + off, bytes + off, std::min<std::size_t>(0x1000, size - off));
            }
            got = size;
        }
        return got;
    };
}

ByteReader image_reader(const PeImage& image) {
    return [&image](Address at, void* out, std::size_t size) -> std::size_t {
        const Address base = image.image_base();
        if (at < base || at - base >= image.image_size()) return 0;
        return image.read(static_cast<std::uint32_t>(at - base), out, size);
    };
}

}  // namespace mmod
