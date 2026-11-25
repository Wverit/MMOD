#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "mmod/core/process.hpp"
#include "mmod/core/value.hpp"

namespace mmod {

// The data dissector: a named layout ("struct") laid over memory, field by field.

struct StructField {
    std::int32_t offset = 0;       // from the start of the struct
    ValueType type = ValueType::Int32;
    std::int32_t length = 4;       // bytes
    bool pointer = false;          // an 8-byte address (shown as one, can be followed)
    std::string name;              // e.g. "Health" or "field_0x10"
    std::string note;              // where the type came from, e.g. "FloatProperty"
    std::uint64_t source = 0;      // engine data it came from (Unreal: the FProperty), or 0

    std::int32_t end() const noexcept { return offset + length; }
};

struct StructDef {
    std::string name;
    std::int32_t size = 0x100;
    std::vector<StructField> fields;  // sorted by offset (bit fields can share a byte)
};

// A field's default name, e.g. "field_0x1C".
std::string default_field_name(std::int32_t offset);

// A first guess at the fields of `size` bytes at `address`, from what the memory looks like:
// pointers (values that point into the game's memory), doubles, floats and 4-byte integers,
// aligned like a compiler would lay them out. Unreadable memory becomes 4-byte fields.
std::vector<StructField> guess_fields(const Process& process, Address address, std::int32_t size);

// The field's value as text (numbers, or a pointer in hex). `bytes` is the field's own bytes.
std::string format_field(const StructField& field, std::span<const std::uint8_t> bytes);

// The bytes of a struct at one moment.
struct Snapshot {
    Address address = 0;
    std::vector<std::uint8_t> bytes;
    std::vector<bool> readable;  // per byte

    bool empty() const noexcept { return bytes.empty(); }
    // The field's bytes, or empty if any of them weren't readable / are outside the snapshot.
    std::span<const std::uint8_t> field_bytes(const StructField& field) const;
};

Snapshot take_snapshot(const Process& process, Address address, std::int32_t size);

// Whether the field's bytes differ between two snapshots (false if either can't tell).
bool field_changed(const StructField& field, const Snapshot& a, const Snapshot& b);

// The offsets (aligned to `step` bytes) whose bytes differ between two snapshots.
std::vector<std::int32_t> changed_offsets(const Snapshot& a, const Snapshot& b, std::int32_t step = 4);

}  // namespace mmod
