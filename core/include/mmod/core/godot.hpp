#pragma once

// Godot 4 games: the scene tree (nodes by name, with their class) and the variables of the
// GDScripts attached to them, read from the game's memory. Everything is read-only here; values
// are changed through the addresses resolve_path() gives.
//
// How it's found (worked out from Godot 4.1's source, checked on a 4.1 game):
//  - ObjectDB: a static pointer to an array of 16-byte slots {validator bits, Object*}; every
//    object keeps its ObjectID (slot index in the low 24 bits) at +88, which identifies the array.
//  - Class names from the C++ run-time type information of each object's vtable (MSVC or GCC/Clang
//    builds), since Godot fills in its own class name pointer lazily.
//  - The SceneTree object, a static pointer to it (SceneTree::singleton, which pointer paths
//    start from), and its root Window: the node whose `tree` field points back at it. Node
//    fields are placed relative to that field and checked on the root ("root", no parent).
//  - A node's GDScript instance: {vtable, owner_id, owner, GDScript*, Vector<Variant> members};
//    the variable names come from the script's member_indices map (name -> index).

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/pointer.hpp"
#include "mmod/core/process.hpp"
#include "mmod/core/value.hpp"

namespace mmod::godot {

// Whether the game's EXE says it's made with Godot ("Godot Engine v4..." in its read-only data).
// Cheap; attach() does the real work.
bool is_godot(const Process& process, const ModuleMap& modules, std::string* version = nullptr);

// Byte offsets (Godot 4.1, release export template); the node ones are checked at attach.
struct Layout {
    std::uint32_t instance_id = 88;
    std::uint32_t script_instance = 104;
    std::uint32_t node_parent = 368;
    std::uint32_t node_children_count = 440;  // children_cache: LocalVector<Node*> {u32 count, u32 capacity, Node** data}
    std::uint32_t node_children = 448;
    std::uint32_t node_name = 536;            // StringName
    std::uint32_t node_tree = 544;
    std::uint32_t tree_root = 848;            // SceneTree -> root Window
    std::uint32_t instance_script = 24;       // GDScriptInstance -> GDScript*
    std::uint32_t instance_members = 40;      // GDScriptInstance -> Variant* (Vector<Variant>'s data)
    std::uint32_t script_member_indices = 704;  // GDScript -> HashMap<StringName, MemberInfo>
};

// Godot's Variant types MMOD reads (the rest are shown by name).
enum VariantType : std::uint32_t { Nil = 0, Bool = 1, Int = 2, Float = 3, String = 4, Vector2 = 5, Vector3 = 9,
                                   Color = 20, StringName = 21, NodePath = 22, Object = 24, Dictionary = 27,
                                   Array = 28 };
std::string variant_type_name(std::uint32_t type);

// One variable of a node's GDScript.
struct Variable {
    std::string name;
    std::int32_t index = 0;   // in the instance's members
    std::uint32_t type = 0;   // VariantType of its current value
    Address variant = 0;      // where the Variant is ({u32 type, ..., value at +8})
};

class Reader {
public:
    static std::unique_ptr<Reader> attach(const Process& process, const ModuleMap& modules, std::string* error = nullptr);

    const Layout& layout() const noexcept { return layout_; }
    const std::string& version() const noexcept { return version_; }  // "4.1.1" (may be empty)
    std::string engine_name() const { return version_.empty() ? "Godot" : "Godot " + version_; }
    Address tree() const;  // the SceneTree object
    Address root() const;  // its root Window
    // Where SceneTree::singleton is: pointer paths start there.
    PointerPath tree_slot() const { return {main_.name, tree_slot_ - main_.base, {}}; }
    std::size_t object_count() const;
    std::vector<Address> objects() const;  // every live Object (ObjectDB)

    std::string class_name(Address object) const;  // "Node3D", "Window" ("" if not an object)
    std::string node_name(Address node) const;
    Address parent(Address node) const;
    std::vector<Address> children(Address node) const;  // in scene order
    std::string node_path(Address node) const;           // "main/Camera" (from the root)
    // A node by path: "main/Camera" or "/root/main/Camera" (names may have spaces); 0 if none.
    Address find_node(std::string_view path) const;
    // Nodes whose name contains `text` (case-insensitive), walking the tree from the root.
    std::vector<Address> find_nodes(std::string_view text, std::size_t max) const;

    // The node's GDScript variables (empty if it has none), and the script's file if known.
    std::vector<Variable> variables(Address node) const;
    // A Variant's value as text: "true", "42", "1.5", "\"text\"", "Node3D camera", "Array"...
    std::string format_variant(Address variant) const;
    // A StringName's / String's text.
    std::string string_name(Address data) const;
    std::string string(Address chars) const;

private:
    Reader(const Process& process, const ModuleInfo& main) : process_(&process), main_(main) {}
    template <class T>
    T read(Address a) const {
        return process_->read<T>(a).value_or(T{});
    }
    bool find_object_db(std::string* error);
    bool find_tree(std::string* error);
    bool check_script_layout(Address node) const;
    Address slot_object(std::size_t index) const;

    const Process* process_;
    ModuleInfo main_;
    Layout layout_;
    std::string version_;
    Address slots_at_ = 0;    // the static pointer to ObjectDB's slots
    Address tree_slot_ = 0;   // the static pointer to the SceneTree
    Address tree_ = 0;
    mutable bool script_layout_checked_ = false;
};

// "godot:main/Camera.checkingOverride" (a variable of a node's script) or "godot:/root/main/Camera".
bool is_path(std::string_view text);

struct PathTarget {
    PointerPath path;          // from SceneTree::singleton (survives the objects moving; not a restart of the scene)
    Address node = 0;
    std::optional<Variable> variable;  // none: the path names a node
    std::string description;   // "main/Camera.checkingOverride"
    // For bool, int and float variables: how the value is read and written (bool as a byte,
    // int as int64, float as double, at the Variant's +8).
    std::optional<std::pair<ValueType, int>> value_type;
};

std::optional<PathTarget> resolve_path(const Reader& reader, std::string_view text, std::string* error = nullptr);

}  // namespace mmod::godot
