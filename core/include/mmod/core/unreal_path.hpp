#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "mmod/core/pointer.hpp"
#include "mmod/core/dissect.hpp"
#include "mmod/core/unreal.hpp"
#include "mmod/core/value.hpp"

namespace mmod::unreal {

// Where a dotted Unreal path leads, e.g. "player.PlayerInventory.CurrentHealth".
//
// Paths start at a root:
//   player        the local player's pawn (stable pointer chain from GWorld)
//   world         the current UWorld (stable pointer chain from GWorld)
//   object:N      object number N in the object list (absolute address; changes on restart)
// followed by field names. Object fields are followed automatically, struct fields are entered,
// and "Field[3]" picks an array element.
struct PathTarget {
    // Object targets: resolves to the object. Field targets: resolves to the field's address.
    PointerPath path;
    bool is_object = false;
    Address object = 0;   // object targets: the object right now
    Property property;    // field targets: the field
    std::string description;  // the path as resolved, e.g. "player.PlayerInventory.CurrentHealth"
};

std::optional<PathTarget> resolve_path(const Reader& reader, const Process& process, const ModuleMap& modules,
                                       std::string_view path, std::string* error = nullptr);

// "What changed?": the numbers and bools of an object (the player) and of the objects its fields
// point to, `depth` steps on (its components, inventory, controller and so on), with their
// paths and values as text; then which of them changed between two snapshots.
struct FieldValue {
    std::string path;   // e.g. "player.PlayerInventory.Ammo"
    std::string type;   // e.g. "IntProperty"
    std::string value;  // as format_value shows it
};
std::vector<FieldValue> snapshot_fields(const Reader& reader, const Process& process, Address root,
                                        const std::string& root_name, int depth = 2, std::size_t max = 20000);
struct FieldChange {
    std::string path, type, before, after;
};
std::vector<FieldChange> compare_fields(const std::vector<FieldValue>& before, const std::vector<FieldValue>& after);

// The ValueType and byte length used to read/write/freeze a property, if it's a plain number or
// bool (a bool is Bool, read from value_path(); only its Property::bool_mask bits of that byte are its own).
std::optional<std::pair<ValueType, int>> value_type_of(const Property& property);

// The game's speed: the current world's time dilation (what Unreal's "slomo" command sets),
// 1 = normal, 2 = twice as fast, 0.5 = half speed. It's per world, so it resets when a new map
// loads.
inline constexpr std::string_view kGameSpeedPath = "world.PersistentLevel.WorldSettings.TimeDilation";
inline constexpr float kMinGameSpeed = 0.01f;
inline constexpr float kMaxGameSpeed = 20.0f;
std::optional<float> game_speed(const Reader& reader, const Process& process, const ModuleMap& modules,
                                 std::string* error = nullptr);
// Sets it (clamped to kMinGameSpeed..kMaxGameSpeed), widening the engine's own limits
// (Min/MaxGlobalTimeDilation) if they'd clamp it.
bool set_game_speed(const Reader& reader, Process& process, const ModuleMap& modules, float speed,
                    std::string* error = nullptr);

// The player character's own speed: its actor's time dilation, on top of the world's. Movement,
// animations and whatever the character itself updates run faster; the rest of the world doesn't.
// The character keeps it until it's replaced (death, a new map).
inline constexpr std::string_view kCharacterSpeedPath = "player.CustomTimeDilation";
std::optional<float> character_speed(const Reader& reader, const Process& process, const ModuleMap& modules,
                                     std::string* error = nullptr);
// Sets it, clamped to kMinGameSpeed..kMaxGameSpeed.
bool set_character_speed(const Reader& reader, Process& process, const ModuleMap& modules, float speed,
                         std::string* error = nullptr);

// A class's or struct's fields as a dissector layout, named and typed by the engine: numbers and
// bools by value, object references as pointers, everything else as bytes. Inherited fields too.
std::vector<StructField> struct_fields(const Reader& reader, Address strukt);

// The pointer path adjusted to a property's value: for a BoolProperty, the byte holding its bit.
PointerPath value_path(const PathTarget& target);

}  // namespace mmod::unreal
