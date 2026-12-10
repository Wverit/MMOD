#pragma once

// Unreal mappings files (.usmap): every class, struct and enum of a running Unreal game, with
// each property's name and type, in the format asset tools such as FModel read to open games whose
// assets are saved without property names (unversioned, most Unreal 5 games). Read-only.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "unreal.hpp"

namespace mmod::unreal {

struct UsmapSummary {
    std::size_t structs = 0;  // classes and structs
    std::size_t enums = 0;
    std::size_t names = 0;
    int version = 0;          // the .usmap version written (3, or 4 when an enum's values skip)
};

// The game's mappings as a .usmap file's bytes (not compressed). `progress(done, total)` is
// called now and then while the objects are read; returning false stops (an empty result).
std::vector<std::uint8_t> make_usmap(const Reader& reader, UsmapSummary* summary = nullptr,
                                     const std::function<bool(std::int32_t, std::int32_t)>& progress = {});

// What a .usmap file holds, read back (for tests and for saying what was written).
struct UsmapContents {
    struct Property {
        std::uint16_t index = 0;
        std::uint8_t array_dim = 1;
        std::string name;
        std::string type;  // e.g. "IntProperty", "ArrayProperty<StructProperty<Vector>>"
    };
    struct Struct {
        std::string name;
        std::string super;  // "" for none
        std::uint16_t property_count = 0;
        std::vector<Property> properties;
    };
    struct Enum {
        std::string name;
        std::vector<std::pair<std::int64_t, std::string>> entries;
    };
    int version = 0;
    std::vector<Struct> structs;
    std::vector<Enum> enums;
};
bool read_usmap(const std::vector<std::uint8_t>& data, UsmapContents* out, std::string* error);

}  // namespace mmod::unreal
