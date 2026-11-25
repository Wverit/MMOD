#pragma once

#include <atomic>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod::unreal {

// Byte offsets inside Unreal's own structures. The defaults are Unreal Engine 5.4's (shipping
// builds), checked against MISERY; attach() verifies them and works out the rest.
struct Layout {
    std::size_t item_size = 24;  // FUObjectItem
    // UObject
    std::size_t object_index = 0x0C;
    std::size_t object_class = 0x10;
    std::size_t object_name = 0x18;
    std::size_t object_outer = 0x20;
    // UStruct
    std::size_t struct_super = 0x40;
    std::size_t struct_properties = 0x50;  // ChildProperties (FField*)
    std::size_t struct_size = 0x58;
    // FField / FProperty
    std::size_t field_class = 0x08;
    std::size_t field_next = 0x18;
    std::size_t field_name = 0x20;
    std::size_t property_array_dim = 0x30;
    std::size_t property_element_size = 0x34;
    std::size_t property_offset = 0x44;
    std::size_t property_extra = 0x70;  // where type-specific data starts (found at attach)
};

// One field of a class or struct, e.g. "Health" (FloatProperty at offset 0x4C0).
struct Property {
    std::string name;
    std::string type;          // Unreal's property class, e.g. "FloatProperty", "ObjectProperty"
    std::int32_t offset = 0;   // from the start of the object or struct
    std::int32_t element_size = 0;
    std::int32_t array_dim = 1;
    Address field = 0;         // the FProperty itself
    // Type details:
    Address object_class = 0;  // ObjectProperty / ClassProperty...: the class it points to
    Address struct_type = 0;   // StructProperty: the struct
    Address inner = 0;         // ArrayProperty / SetProperty: the element property
    std::uint8_t bool_byte_offset = 0;  // BoolProperty: which byte and bit(s)
    std::uint8_t bool_mask = 0;

    bool is_object() const;    // a pointer to a UObject
    bool is_struct() const { return type == "StructProperty"; }
    bool is_array() const { return type == "ArrayProperty"; }
};

struct ObjectInfo {
    Address address = 0;
    std::int32_t index = 0;
    std::string name;
    std::string class_name;
};

// Reads a running Unreal Engine 5 game's objects, names and reflection data.
// Everything is read-only; values are read on demand, so it always shows the live state.
class Reader {
public:
    // Finds the name pool, object array and GWorld in the game's main module.
    // Returns nullptr (and a reason in *error) if this doesn't look like a UE5 game.
    static std::unique_ptr<Reader> attach(const Process& process, const ModuleMap& modules,
                                          std::string* error = nullptr);

    const Layout& layout() const noexcept { return layout_; }
    const ModuleInfo& main_module() const noexcept { return main_; }
    Address name_pool() const noexcept { return names_; }
    Address object_array() const noexcept { return objects_; }
    // Where the GWorld pointer lives (static), or 0 if it wasn't found. Games can have more than
    // one static pointer to a World (caches of temporary worlds); if the chosen one stops pointing
    // at a live World, the next candidate that does is used from then on.
    Address gworld() const;
    const std::vector<Address>& gworld_candidates() const noexcept { return gworld_candidates_; }
    Address world() const;  // the current UWorld object

    // ---- Names ----
    std::string name(std::uint32_t index, std::uint32_t number = 0) const;

    // ---- Objects ----
    std::int32_t object_count() const;
    Address object_at(std::int32_t index) const;  // 0 for an empty slot
    bool is_object(Address address) const;        // a live UObject (checked via its index)
    std::string object_name(Address object) const;
    Address class_of(Address object) const;
    Address outer_of(Address object) const;
    std::string class_name(Address object) const;
    std::string path_name(Address object) const;  // "Outer.Outer.Name"
    bool is_a(Address object, std::string_view class_name) const;  // checks parent classes too

    // Objects whose name contains `text` (case-insensitive); Default__ objects skipped
    // unless `include_defaults`. Slow-ish (reads every object): call it off the UI thread.
    std::vector<ObjectInfo> find_objects(std::string_view text, std::size_t max,
                                         bool include_defaults = false) const;
    Address find_class(std::string_view name) const;  // a UClass by exact name

    // ---- Classes and structs ----
    Address super_of(Address strukt) const;
    std::int32_t struct_size(Address strukt) const;
    std::vector<Property> own_properties(Address strukt) const;
    // Reads one FProperty (e.g. an ArrayProperty's element type, Property::inner).
    Property read_property(Address field) const;
    // Including inherited ones, sorted by offset.
    std::vector<Property> properties(Address strukt) const;
    std::optional<Property> find_property(Address strukt, std::string_view name) const;

    // Formats a property's current value inside `container` (an object or struct address).
    std::string format_value(Address container, const Property& property) const;

    // The local player's pawn, following GWorld -> OwningGameInstance -> LocalPlayers[0] ->
    // PlayerController -> AcknowledgedPawn. Returns the offsets of that chain from GWorld
    // (for a pointer path) in *offsets, or 0 if any step is missing.
    Address player_pawn(std::vector<std::int64_t>* offsets = nullptr) const;

private:
    Reader(const Process& process, const ModuleInfo& main) : process_(&process), main_(main) {}

    template <class T>
    T read(Address a) const {
        return process_->read<T>(a).value_or(T{});
    }

    bool find_names(std::string* error);
    bool find_objects_array(std::string* error);
    bool find_property_extra(std::string* error);
    void find_gworld();
    std::string read_name_entry(std::uint32_t index) const;

    const Process* process_;
    ModuleInfo main_;
    Layout layout_;
    Address names_ = 0;
    Address objects_ = 0;  // FChunkedFixedUObjectArray
    mutable std::atomic<Address> gworld_{0};
    std::vector<Address> gworld_candidates_;  // static slots that pointed at a World, best first
    bool live_world(Address slot, bool* played = nullptr) const;
    mutable std::mutex name_mutex_;
    mutable std::unordered_map<std::uint32_t, std::string> name_cache_;
};

}  // namespace mmod::unreal
