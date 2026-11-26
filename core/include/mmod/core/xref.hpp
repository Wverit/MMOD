#pragma once

// Searching code and data: which instructions call, jump to, read, write or take the address of
// something (cross-references), and the text strings in a program. Works on anything MMOD can
// read: a running game's modules or a file opened from disk (PeImage).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mmod/core/pe.hpp"
#include "mmod/core/process.hpp"

namespace mmod {

// Reads bytes at an address; returns how many it could.
using ByteReader = std::function<std::size_t(Address address, void* out, std::size_t size)>;
// Address ranges to search: {start, size}.
using Ranges = std::vector<std::pair<Address, std::size_t>>;

enum class ReferenceKind { Call, Jump, Read, Write, Address };
std::string_view to_string(ReferenceKind kind) noexcept;  // "call", "jump", "read", "write", "address"

struct CodeReference {
    Address from = 0;    // the instruction
    ReferenceKind kind = ReferenceKind::Call;
    std::string text;    // the instruction, e.g. "call 0x7FF6..."
};

// Instructions in `ranges` that refer to `target`: direct calls and jumps to it, and
// RIP-relative operands pointing at it (reads, writes, lea). With `pointer_slots` (pointer slots that
// hold `target`, e.g. import table entries), calls and jumps through them count as calls/jumps.
// At most `max`, in address order.
std::vector<CodeReference> find_references(const ByteReader& read, const Ranges& ranges, Address target,
                                           std::size_t max = 500, const std::vector<Address>& pointer_slots = {});

struct FoundString {
    Address address = 0;
    std::string text;   // UTF-8
    bool wide = false;  // UTF-16 in memory
};

// Text in `ranges`: runs ending at a zero, with at least `min_length` printable ASCII characters
// (line breaks and non-English text included; UTF-8 or UTF-16), read whole even across the
// chunks they're read in, that
// contain `filter` (case-insensitive; empty: all). At most `max`, in address order.
std::vector<FoundString> find_strings(const ByteReader& read, const Ranges& ranges, std::size_t min_length = 5,
                                      std::string_view filter = {}, std::size_t max = 2000);

// A module's (or file's) executable sections, and its other readable sections, as ranges at
// `base` (where it's loaded, or the file's image base).
Ranges code_ranges(const PeImage& image, Address base);
Ranges data_ranges(const PeImage& image, Address base);

// Readers for a running game and for a file's image (addresses: image base + RVA).
ByteReader process_reader(const Process& process);
ByteReader image_reader(const PeImage& image);

}  // namespace mmod
