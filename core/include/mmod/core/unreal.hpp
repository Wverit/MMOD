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
// builds), checked against a UE 5.4 game; attach() verifies them and works out the rest.
struct Layout {
    std::size_t item_size = 24;  // FUObjectItem
    std::size_t item_object = 0; // where its UObject* is (8 in Unreal 5.7)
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
    // MapProperty: key and value properties, and the layout of one entry (FScriptMapLayout).
    // SetProperty: `inner` is the element; set_stride the entry size.
    Address map_key = 0;
    Address map_value = 0;
    std::int32_t map_value_offset = 0;  // from the start of an entry
    std::int32_t map_stride = 0;        // bytes per entry (sets too)
    Address enum_type = 0;     // ByteProperty / EnumProperty: the UEnum, if it has one
    Address underlying = 0;    // EnumProperty: the number property it's kept in
    std::uint8_t bool_byte_offset = 0;  // BoolProperty: which byte and bit(s)
    std::uint8_t bool_mask = 0;

    bool is_object() const;    // a pointer to a UObject
    bool is_struct() const { return type == "StructProperty"; }
    bool is_array() const { return type == "ArrayProperty"; }
    bool is_map() const { return type == "MapProperty"; }
    bool is_set() const { return type == "SetProperty"; }
};

// One entry of a TMap (or TSet: then `value` is the element itself).
struct MapEntry {
    std::int32_t slot = 0;  // entry index in the sparse array
    std::string key;        // the key as text: enum name, number, name or string (no quotes)
    Address value = 0;      // where the value is now
};

struct ObjectInfo {
    Address address = 0;
    std::int32_t index = 0;
    std::string name;
    std::string class_name;
};

// Whether the game's EXE is named like an Unreal Engine game's ("Game-Win64-Shipping.exe"), for
// saying so when Reader::attach can't read it (Unreal 4 before 4.25, or a custom engine build).
bool named_like_unreal(const Process& process);

// Reads a running Unreal Engine game (4.25 to 4.27, or 5)'s objects, names and reflection data.
// Everything is read-only; values are read on demand, so it always shows the live state.
class Reader {
public:
    // Finds the name pool, object array and GWorld in the game's main module.
    // Returns nullptr (and a reason in *error) if this doesn't look like one.
    static std::unique_ptr<Reader> attach(const Process& process, const ModuleMap& modules,
                                          std::string* error = nullptr);

    const Layout& layout() const noexcept { return layout_; }
    // Unreal Engine 4 (4.25 to 4.27: the same name pool and object list as Unreal 5, a slightly
    // bigger FField) rather than 5.
    bool unreal4() const noexcept { return unreal4_; }
    // "Unreal Engine 4.27" from the version the game's EXE carries ("++UE4+Release-4.27"), or
    // just "Unreal Engine 4" / "Unreal Engine 5" from the layout if it carries none.
    std::string engine_name() const;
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
    // The objects of a class or of a class made from it (e.g. "UserWidget": every widget), by the
    // class's exact name; Default__ objects skipped. Off the UI thread, like find_objects.
    std::vector<ObjectInfo> instances_of(std::string_view class_name, std::size_t max) const;

    // ---- Classes and structs ----
    Address super_of(Address strukt) const;
    std::int32_t struct_size(Address strukt) const;
    std::vector<Property> own_properties(Address strukt) const;
    // Reads one FProperty (e.g. an ArrayProperty's element type, Property::inner).
    // Whether `field` is an FProperty (or, in old engines, a UProperty): its class is a "...Property".
    bool looks_like_property(Address field) const;
    Property read_property(Address field) const;

    // TMap / TSet at `at` (the field's address): how many entries, and the indexes of the used
    // entry slots (entry i is at data + i * map_stride, where data is the pointer at `at`).
    std::int32_t container_count(Address at) const;
    std::vector<std::int32_t> used_slots(Address at, std::size_t max) const;
    // The entries of the TMap / TSet property `map` at `at`, keys as text, in slot order.
    std::vector<MapEntry> map_entries(Address at, const Property& map, std::size_t max) const;
    // An FText's display string, if it can be found (the text data's layout varies by engine
    // version, so this looks for the string inside it). Read-only.
    std::optional<std::string> text_value(Address at) const;
    // The name of an enum value, e.g. "Sprinting": a Blueprint enum's display name, or the C++
    // name without its "EnumName::" prefix. Empty if the value isn't in the enum.
    std::string enum_name(Address uenum, std::int64_t value) const;
    // A UEnum's names and values as the engine keeps them ("EColor::Red", 0), in order.
    std::vector<std::pair<std::string, std::int64_t>> enum_entries(Address uenum) const;
    // The Blueprint (script) functions running on a thread, innermost first, found from its stack
    // pointer: the engine's script interpreter keeps an FFrame on the stack for each Blueprint
    // function it runs ({vtable, flags, UFunction* Node, UObject* Object, ...}). Each entry is
    // "Class.Function" (e.g. "BP_PlayerInventory_C.ExecuteUbergraph_BP_PlayerInventory").
    // Empty if the thread isn't running Blueprint code. Safe to call while the thread is paused.
    std::vector<std::string> script_frames(Address stack_pointer, std::size_t max_frames = 3,
                                           std::size_t stack_bytes = 0x8000) const;
    // script_frames() as one line, innermost first: "A.Inner <- B.Outer" ("" if none).
    std::string script_frames_text(Address stack_pointer) const;
    // An FString at `at`, as UTF-8 (nullopt if it doesn't look like one).
    std::optional<std::string> string_value(Address at) const;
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
    bool unreal4_ = false;
    // Unreal 4 before 4.23: a TNameEntryArray name table (legacy_), one flat object array found by
    // searching memory (legacy_count_ objects), and UProperty objects as fields (legacy_props_).
    bool legacy_ = false;
    bool legacy_props_ = false;
    std::int32_t legacy_count_ = 0;
    std::size_t legacy_count_offset_ = 0;  // old chunk table: where its element count is
    bool find_legacy_names();
    bool find_legacy_chunk_table();
    bool find_legacy_objects(std::string* error);
    bool find_legacy_property_layout(Address actor);
    std::string version_;  // "4.27", "5.4", from the EXE (empty if not found)
    void find_version(const std::wstring& exe);
    Address names_ = 0;
    Address objects_ = 0;  // FChunkedFixedUObjectArray
    mutable std::atomic<Address> gworld_{0};
    std::vector<Address> gworld_candidates_;  // static slots that pointed at a World, best first
    bool live_world(Address slot, bool* played = nullptr) const;
    mutable std::mutex name_mutex_;
    mutable std::unordered_map<std::uint32_t, std::string> name_cache_;
    // find_property() results by struct and field name. Each FField's name is re-read on use, so
    // an entry for a struct that was unloaded (and its memory reused) is noticed and replaced.
    struct CachedProperty {
        Property property;
        std::uint64_t name_id = 0;  // the FField's FName (index and number) when it was cached
    };
    mutable std::mutex property_mutex_;
    mutable std::unordered_map<std::string, CachedProperty> property_cache_;
};

}  // namespace mmod::unreal
