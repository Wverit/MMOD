#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mmod {

// The kinds of value MMOD can scan for, read and write.
enum class ValueType {
    Int8,
    Int16,
    Int32,
    Int64,
    Float,
    Double,
    Text,    // UTF-8 / ASCII text
    Text16,  // UTF-16 text (Windows "wide" strings; Unreal's FString uses these)
    Bytes,   // array of bytes, may contain ?? wildcards when searching
    Bool,    // true/false: one byte, 0 is false and anything else true (written as 1). Kept last:
             // the order is part of saved trainers.
};

// Short identifier, e.g. "int32", "text16". Used in logs, project files and AI tools.
std::string_view to_string(ValueType type) noexcept;
std::optional<ValueType> value_type_from_string(std::string_view id) noexcept;

bool is_numeric(ValueType type) noexcept;
bool is_floating(ValueType type) noexcept;

// Size in bytes of a numeric type; 0 for text and byte arrays (their size comes from the value).
std::size_t fixed_size(ValueType type) noexcept;

// Step used by "fast scan": values are expected at addresses that are multiples of this.
std::size_t natural_alignment(ValueType type) noexcept;

// A value typed by the user, converted to the bytes it has in memory.
struct ParsedValue {
    ValueType type = ValueType::Int32;
    std::vector<std::byte> bytes;     // as stored in memory (little-endian numbers)
    std::vector<std::uint8_t> mask;   // Bytes only: 0 = wildcard (??), 1 = must match
    std::int64_t integer = 0;         // integer types: the number as typed
    double real = 0;                  // float types: the number as typed
    double tolerance = 0;             // float types: +/- range implied by the typed decimals
                                      // ("75.5" matches 75.45..75.55, "100" matches 99.5..100.5)

    bool has_wildcards() const noexcept;
};

// Parses text typed by a person. Throws std::invalid_argument with a readable message.
//  - integers: decimal or 0x-prefixed hex, negative allowed; unsigned range also accepted
//    (e.g. 200 for a 1-byte value)
//  - floats: "75.5", "-3", "1e6"; a comma works as the decimal point too
//  - text: used as-is (not trimmed)
//  - bytes: "48 8B ?? 05" or "488B05"; ?? (or ?) is a wildcard
//  - true/false: true, false, on, off, yes, no, 1 or 0 (any case)
ParsedValue parse_value(ValueType type, std::string_view text);

// True/false values kept in some bits of a byte (Unreal's bitfield bools, several to a byte):
// `mask` says which bits (0: the whole byte, as for any other true/false).
inline bool bool_in_byte(std::uint8_t byte, std::uint8_t mask) noexcept {
    return (byte & (mask ? mask : 0xFF)) != 0;
}
// `byte` with the value's bits set to `on` and the other bits left as they are.
inline std::uint8_t set_bool_in_byte(std::uint8_t byte, std::uint8_t mask, bool on) noexcept {
    if (!mask) return on ? 1 : 0;
    return static_cast<std::uint8_t>(on ? byte | mask : byte & ~mask);
}

// Formats bytes read from memory for display, e.g. "-5", "75.5", "48 8B 05", "Hello", "true".
std::string format_value(ValueType type, std::span<const std::byte> bytes);

}  // namespace mmod
