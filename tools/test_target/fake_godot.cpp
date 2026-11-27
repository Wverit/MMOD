// A small imitation of a Godot 4.1 game's memory (release build): ObjectDB, a SceneTree with its
// root Window, a few nodes and a GDScript with variables, laid out the way MMOD reads Godot (see
// core/include/mmod/core/godot.hpp). The classes are real C++ classes so that their vtables
// carry run-time type information, which is how MMOD tells Godot's classes apart.
// MMOD-TestTarget.exe builds it when started with --godot.

#include "fake_godot.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// What Godot's EXE says about itself (MMOD looks for this to know it's a Godot game). Filled in
// only with --godot, so the practice program isn't taken for a Godot game otherwise.
extern "C" char g_fake_godot_version[64] = "(no fake Godot)";

namespace fake_godot {

struct Object {
    virtual ~Object() = default;
    unsigned char bytes[1024 - 8] = {};
    template <class T>
    void put(std::size_t offset, T value) {
        std::memcpy(reinterpret_cast<unsigned char*>(this) + offset, &value, sizeof(T));
    }
};
struct Node : Object {};
struct Node3D : Node {};
struct Window : Node {};
struct SceneTree : Object {};
struct GDScript : Object {};
struct GDScriptInstance {
    virtual ~GDScriptInstance() = default;
    unsigned char bytes[120] = {};
    template <class T>
    void put(std::size_t offset, T value) {
        std::memcpy(reinterpret_cast<unsigned char*>(this) + offset, &value, sizeof(T));
    }
};

}  // namespace fake_godot

// ObjectDB's slots and SceneTree::singleton: statics in the EXE, like the real engine's.
struct FakeObjectSlot {
    std::uint64_t validator;  // (and next_free / is_ref_counted in the real bitfield)
    void* object;
};
FakeObjectSlot* g_fake_godot_slots = nullptr;
void* g_fake_godot_tree = nullptr;

namespace {

using namespace fake_godot;

constexpr std::size_t kInstanceId = 88, kScriptInstance = 104, kParent = 368, kChildCount = 440, kChildren = 448,
                      kName = 536, kTree = 544, kRoot = 848, kInstanceScript = 24, kInstanceMembers = 40,
                      kMemberIndices = 704;

std::size_t g_next_slot = 1;  // slot 0 stays empty, as in Godot
FakeGodot g_fake;

void registerObject(void* object) {
    const std::size_t slot = g_next_slot++;
    const std::uint64_t validator = 1000 + slot;
    g_fake_godot_slots[slot] = {validator, object};
    std::uint64_t id = slot | (validator << 24);
    std::memcpy(static_cast<unsigned char*>(object) + kInstanceId, &id, sizeof(id));
}

// A Godot String: char32_t characters with {u32 refcount, u32 size (with the final 0)} before them.
void* godotString(const std::string& text) {
    auto* block = static_cast<unsigned char*>(std::calloc(1, 8 + (text.size() + 1) * 4));
    const std::uint32_t refcount = 1, size = static_cast<std::uint32_t>(text.size() + 1);
    std::memcpy(block, &refcount, 4);
    std::memcpy(block + 4, &size, 4);
    auto* chars = reinterpret_cast<char32_t*>(block + 8);
    for (std::size_t i = 0; i < text.size(); ++i) chars[i] = static_cast<unsigned char>(text[i]);
    return chars;
}

// StringName::_Data: {refcount, static_count, const char* cname, String name, ...}. Names made at
// run time have no cname (like "root"); the others point at a C string.
void* stringName(const char* text, bool runtime = false) {
    auto* data = static_cast<unsigned char*>(std::calloc(1, 48));
    if (runtime) {
        void* chars = godotString(text);
        std::memcpy(data + 16, &chars, 8);
    } else {
        std::memcpy(data + 8, &text, 8);
    }
    return data;
}

template <class T>
T* node(const char* name, Node* parent, bool runtimeName = false) {
    auto* n = new T;
    registerObject(n);
    n->put(kName, stringName(name, runtimeName));
    n->put(kTree, g_fake_godot_tree);
    n->put<void*>(kParent, parent);
    if (parent) {
        // children_cache: {u32 count, u32 capacity, Node** data}
        std::uint32_t count = 0;
        std::memcpy(&count, reinterpret_cast<unsigned char*>(parent) + kChildCount, 4);
        void** list = nullptr;
        std::memcpy(&list, reinterpret_cast<unsigned char*>(parent) + kChildren, 8);
        if (!list) list = static_cast<void**>(std::calloc(16, sizeof(void*)));
        list[count++] = n;
        parent->put(kChildCount, count);
        parent->put(kChildCount + 4, std::uint32_t{16});
        parent->put(kChildren, list);
    }
    return n;
}

struct Var {
    const char* name;
    std::uint32_t type;  // Variant::Type
    std::uint64_t bits;  // the value's first 8 bytes
};

// A GDScript instance with these variables: members (Vector<Variant>, 24 bytes each, the count
// before them) and the script's member_indices (a HashMap walked from its head element).
unsigned char* attachScript(Node* owner, const std::vector<Var>& vars) {
    auto* script = new GDScript;
    registerObject(script);
    auto* instance = new GDScriptInstance;
    auto* block = static_cast<unsigned char*>(std::calloc(1, 8 + vars.size() * 24));
    const std::uint32_t refcount = 1, size = static_cast<std::uint32_t>(vars.size());
    std::memcpy(block, &refcount, 4);
    std::memcpy(block + 4, &size, 4);
    unsigned char* members = block + 8;
    unsigned char* previous = nullptr;
    unsigned char* head = nullptr;
    // Inserted in a different order than the indices, like a real HashMap can be.
    for (std::size_t k = vars.size(); k-- > 0;) {
        std::memcpy(members + k * 24, &vars[k].type, 4);
        std::memcpy(members + k * 24 + 8, &vars[k].bits, 8);
        auto* element = static_cast<unsigned char*>(std::calloc(1, 64));  // {next, prev, StringName key, MemberInfo {int index, ...}}
        void* key = stringName(vars[k].name);
        const std::int32_t index = static_cast<std::int32_t>(k);
        std::memcpy(element + 16, &key, 8);
        std::memcpy(element + 24, &index, 4);
        std::memcpy(element + 8, &previous, 8);
        if (previous) std::memcpy(previous, &element, 8);
        if (!head) head = element;
        previous = element;
    }
    script->put(kMemberIndices + 24, head);
    script->put(kMemberIndices + 32, previous);
    script->put(kMemberIndices + 44, size);
    instance->put(kInstanceScript, script);
    instance->put(kInstanceMembers, members);
    owner->put(kScriptInstance, instance);
    return members;
}

std::uint64_t asBits(double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, 8);
    return bits;
}

}  // namespace

const FakeGodot& build_fake_godot() {
    if (g_fake.player) return g_fake;
    g_fake_godot_slots = static_cast<FakeObjectSlot*>(std::calloc(4096, sizeof(FakeObjectSlot)));
    auto* tree = new SceneTree;
    g_fake_godot_tree = tree;
    registerObject(tree);
    auto* root = node<Window>("root", nullptr, true);
    tree->put(kRoot, root);
    auto* globals = node<Node>("Globals", root);
    attachScript(globals, {{"version", 4, reinterpret_cast<std::uint64_t>(godotString("1.0"))}, {"debug", 1, 0}});
    auto* main = node<Node3D>("main", root);
    auto* player = node<Node3D>("Player", main);
    node<Node3D>("Enemy", main);
    node<Node>("game manager", main);  // a name with a space
    unsigned char* members = attachScript(player, {{"health", 2, 100}, {"speed", 3, asBits(2.5)}, {"alive", 1, 1},
                                                    {"title", 4, reinterpret_cast<std::uint64_t>(godotString("Hero"))}});
    g_fake.player = player;
    g_fake.health = reinterpret_cast<std::int64_t*>(members + 0 * 24 + 8);
    g_fake.speed = reinterpret_cast<double*>(members + 1 * 24 + 8);
    // In two pieces, so the whole text is never in the EXE's read-only data.
    std::strcpy(g_fake_godot_version, "Godot ");
    std::strcat(g_fake_godot_version, "Engine v4.1.1.stable.fake");
    return g_fake;
}
