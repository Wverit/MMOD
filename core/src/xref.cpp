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
    constexpr std::size_t kLongest = 4096;  // characters
    // Text characters: printable ASCII, tabs and line breaks, and non-ASCII (UTF-8 bytes, or UTF-16
    // characters outside the ASCII range, not surrogates of broken pairs).
    auto narrowChar = [](std::uint8_t c) { return (c >= 0x20 && c < 0x7F) || c == '\t' || c == '\n' || c == '\r' || c >= 0x80; };
    auto wideChar = [](std::uint16_t c) {
        return (c >= 0x20 && c < 0x7F) || c == '\t' || c == '\n' || c == '\r' || (c >= 0xA0 && (c < 0xD800 || c > 0xDFFF));
    };
    auto plain = [](unsigned c) { return c >= 0x20 && c < 0x7F; };
    auto keep = [&](Address at, std::string text, bool wide) {
        if (!wanted.empty() && lower(text).find(wanted) == std::string::npos) return;
        out.push_back({at, std::move(text), wide});
    };
    std::vector<std::uint8_t> whole(kLongest * 2 + 2);
    for (const auto& range : ranges) {
        Address skipUntil = 0;  // the end of the last string kept (a chunk may start inside it)
        scan(read, {range}, [&](const std::uint8_t* bytes, std::size_t size, Address base, std::size_t fresh) {
            for (std::size_t i = 0; i < fresh && out.size() < max;) {
                const Address at = base + i;
                if (at < skipUntil) {
                    i = static_cast<std::size_t>(skipUntil - base);
                    continue;
                }
                // A run that reaches the end of what's read is read again whole, from its start.
                const std::uint8_t* p = bytes + i;
                std::size_t avail = size - i;
                auto wholeRun = [&](std::size_t runBytes) {
                    if (runBytes < avail || avail >= whole.size()) return;
                    const std::size_t got = read(at, whole.data(), whole.size());
                    if (got > avail) {
                        p = whole.data();
                        avail = got;
                    }
                };
                // Narrow (ASCII / UTF-8): ends at a zero byte.
                std::size_t n = 0;
                while (n < avail && n < kLongest && narrowChar(p[n])) ++n;
                wholeRun(n);
                n = 0;
                std::size_t plainCount = 0;
                while (n < avail && n < kLongest && narrowChar(p[n])) plainCount += plain(p[n++]) ? 1 : 0;
                if (plainCount >= min_length && plainCount * 2 >= n && (n >= avail || p[n] == 0)) {
                    keep(at, std::string(reinterpret_cast<const char*>(p), n), false);
                    skipUntil = at + n;
                    i += n;
                    continue;
                }
                // Wide (UTF-16).
                p = bytes + i;
                avail = size - i;
                auto wideAt = [&](std::size_t k) { return static_cast<std::uint16_t>(p[2 * k] | (p[2 * k + 1] << 8)); };
                std::size_t w = 0;
                while (2 * w + 1 < avail && w < kLongest && wideChar(wideAt(w))) ++w;
                wholeRun(2 * w + 1);
                w = 0;
                std::size_t plainWide = 0;
                while (2 * w + 1 < avail && w < kLongest && wideChar(wideAt(w))) plainWide += plain(wideAt(w++)) ? 1 : 0;
                if (plainWide >= min_length && plainWide * 2 >= w) {
                    std::wstring text(w, L'\0');
                    for (std::size_t k = 0; k < w; ++k) text[k] = static_cast<wchar_t>(wideAt(k));
                    const int bytesOut = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(w), nullptr, 0, nullptr, nullptr);
                    std::string utf8(static_cast<std::size_t>(std::max(bytesOut, 0)), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(w), utf8.data(), bytesOut, nullptr, nullptr);
                    keep(at, std::move(utf8), true);
                    skipUntil = at + 2 * w;
                    i += 2 * w;
                    continue;
                }
                i += n > 0 ? n : 1;
            }
            return out.size() < max;
        });
        if (out.size() >= max) break;
    }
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
