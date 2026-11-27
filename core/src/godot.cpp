#include "mmod/core/godot.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>

namespace mmod::godot {
namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const ModuleInfo* mainModule(const Process& process, const ModuleMap& modules) {
    for (const auto& m : modules.modules()) {
        if (_wcsicmp(m.name.c_str(), process.name().c_str()) == 0) return &m;
    }
    return modules.modules().empty() ? nullptr : &modules.modules().front();
}

std::vector<MemoryRegion> moduleRegions(const Process& process, const ModuleInfo& module, bool writable) {
    std::vector<MemoryRegion> out;
    for (const auto& r : process.regions()) {
        if (r.base < module.base || r.base >= module.base + module.size || !r.readable()) continue;
        if (r.writable() == writable && !r.executable()) out.push_back(r);
    }
    return out;
}

bool userPointer(Address p) {
    return p >= 0x10000 && p < 0x7FFF'FFFF'FFFFull && (p & 7) == 0;
}

}  // namespace

bool is_godot(const Process& process, const ModuleMap& modules, std::string* version) {
    const ModuleInfo* main = mainModule(process, modules);
    if (!main) return false;
    static constexpr char kMarker[] = "Godot Engine v";
    auto regions = moduleRegions(process, *main, false);
    const auto writable = moduleRegions(process, *main, true);
    regions.insert(regions.end(), writable.begin(), writable.end());
    for (const auto& region : regions) {
        std::string data(region.size, '\0');
        const std::size_t got = process.read(region.base, data.data(), data.size());
        data.resize(got);
        const auto at = data.find(kMarker);
        if (at == std::string::npos) continue;
        if (version) {
            version->clear();
            for (std::size_t i = at + sizeof(kMarker) - 1; i < data.size() && version->size() < 12; ++i) {
                const char c = data[i];
                if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') break;
                *version += c;
            }
            while (!version->empty() && version->back() == '.') version->pop_back();
        }
        return true;
    }
    return false;
}

std::string variant_type_name(std::uint32_t type) {
    static const char* const kNames[] = {
        "Nil", "bool", "int", "float", "String", "Vector2", "Vector2i", "Rect2", "Rect2i", "Vector3",
        "Vector3i", "Transform2D", "Vector4", "Vector4i", "Plane", "Quaternion", "AABB", "Basis",
        "Transform3D", "Projection", "Color", "StringName", "NodePath", "RID", "Object", "Callable",
        "Signal", "Dictionary", "Array", "PackedByteArray", "PackedInt32Array", "PackedInt64Array",
        "PackedFloat32Array", "PackedFloat64Array", "PackedStringArray", "PackedVector2Array",
        "PackedVector3Array", "PackedColorArray"};
    return type < std::size(kNames) ? kNames[type] : "type " + std::to_string(type);
}

// ---- Attaching ----------------------------------------------------------------------------------

std::unique_ptr<Reader> Reader::attach(const Process& process, const ModuleMap& modules, std::string* error) {
    std::string scratch;
    if (!error) error = &scratch;
    std::string version;
    if (!is_godot(process, modules, &version)) {
        *error = "Not a Godot game.";
        return nullptr;
    }
    const ModuleInfo* main = mainModule(process, modules);
    std::unique_ptr<Reader> reader(new Reader(process, *main));
    reader->version_ = version;
    if (!reader->version_.starts_with("4")) {
        *error = "This is Godot " + version + "; MMOD reads Godot 4 games.";
        return nullptr;
    }
    if (!reader->find_object_db(error) || !reader->find_tree(error)) return nullptr;
    return reader;
}

bool Reader::find_object_db(std::string* error) {
    // A static pointer to the slots: {u64 validator bits, Object*} each, where an object's
    // ObjectID (at +88) has its slot index in the low 24 bits and the slot's validator above.
    std::size_t best = 0;
    for (const auto& region : moduleRegions(*process_, main_, true)) {
        std::vector<Address> words(region.size / 8);
        const std::size_t got = process_->read(region.base, words.data(), words.size() * 8) / 8;
        for (std::size_t k = 0; k < got; ++k) {
            const Address slots = words[k];
            if (!userPointer(slots) || (slots >= main_.base && slots < main_.base + main_.size)) continue;
            Address first[2] = {};
            if (process_->read(slots + 16, first, sizeof(first)) != sizeof(first) || !userPointer(first[1])) continue;
            if ((read<std::uint64_t>(first[1] + layout_.instance_id) & 0xFFFFFF) != 1) continue;
            std::vector<Address> pairs(64);
            if (process_->read(slots, pairs.data(), pairs.size() * 8) != pairs.size() * 8) continue;
            std::size_t good = 0;
            for (std::size_t i = 0; i < 32; ++i) {
                const Address object = pairs[i * 2 + 1];
                if (!userPointer(object)) continue;
                const auto id = read<std::uint64_t>(object + layout_.instance_id);
                if ((id & 0xFFFFFF) == i && ((id >> 24) & ((1ull << 39) - 1)) == (pairs[i * 2] & ((1ull << 39) - 1))) ++good;
            }
            if (good >= 6 && good > best) {
                best = good;
                slots_at_ = region.base + k * 8;
            }
        }
    }
    if (slots_at_) return true;
    *error = "A Godot game, but MMOD couldn't find its object list (a Godot version it doesn't know?).";
    return false;
}

Address Reader::slot_object(std::size_t index) const {
    const Address slots = read<Address>(slots_at_);
    if (!slots) return 0;
    const Address object = read<Address>(slots + index * 16 + 8);
    if (!object || (read<std::uint64_t>(object + layout_.instance_id) & 0xFFFFFF) != index) return 0;
    return object;
}

std::vector<Address> Reader::objects() const {
    // Freed slots are reused, so live objects can be anywhere; stop after a long empty stretch.
    std::vector<Address> out;
    const Address slots = read<Address>(slots_at_);
    std::vector<Address> pairs(2 * 4096);
    std::size_t empty = 0;
    for (std::size_t first = 0; slots && first < (1u << 24) && empty < 8192; first += 4096) {
        if (process_->read(slots + first * 16, pairs.data(), pairs.size() * 8) != pairs.size() * 8) break;
        for (std::size_t i = 0; i < 4096; ++i) {
            const Address object = pairs[i * 2 + 1];
            if (!object) {
                ++empty;
                continue;
            }
            empty = 0;
            if ((read<std::uint64_t>(object + layout_.instance_id) & 0xFFFFFF) == first + i) out.push_back(object);
        }
    }
    return out;
}

std::size_t Reader::object_count() const {
    return objects().size();
}

bool Reader::find_tree(std::string* error) {
    // The SceneTree object (by class), a static pointer to it, and its root window.
    for (const Address object : objects()) {
        if (class_name(object) == "SceneTree") {
            tree_ = object;
            break;
        }
    }
    if (!tree_) {
        *error = "A Godot game, but MMOD couldn't find its scene tree.";
        return false;
    }
    for (const auto& region : moduleRegions(*process_, main_, true)) {
        std::vector<Address> words(region.size / 8);
        const std::size_t got = process_->read(region.base, words.data(), words.size() * 8) / 8;
        for (std::size_t k = 0; k < got && !tree_slot_; ++k) {
            if (words[k] == tree_) tree_slot_ = region.base + k * 8;
        }
    }
    // The root: a Window the tree points to, whose own `tree` field points back.
    std::vector<Address> words(0x1000 / 8);
    process_->read(tree_, words.data(), words.size() * 8);
    for (std::size_t k = 0; k < words.size(); ++k) {
        const Address w = words[k];
        if (!userPointer(w) || class_name(w) != "Window") continue;
        std::vector<Address> fields(0x800 / 8);
        process_->read(w, fields.data(), fields.size() * 8);
        for (std::size_t f = 0; f < fields.size(); ++f) {
            if (fields[f] != tree_) continue;
            // Node::data: parent at tree-176, children_cache at tree-104 / tree-96, name at tree-8.
            Layout trial = layout_;
            trial.tree_root = static_cast<std::uint32_t>(k * 8);
            trial.node_tree = static_cast<std::uint32_t>(f * 8);
            trial.node_parent = trial.node_tree - 176;
            trial.node_children_count = trial.node_tree - 104;
            trial.node_children = trial.node_tree - 96;
            trial.node_name = trial.node_tree - 8;
            const Layout saved = layout_;
            layout_ = trial;
            if (node_name(w) == "root" && parent(w) == 0) {
                if (!tree_slot_) {
                    *error = "Found Godot's scene tree but no static pointer to it.";
                    return false;
                }
                return true;
            }
            layout_ = saved;
        }
    }
    *error = "Found Godot's scene tree but not its root window.";
    return false;
}

Address Reader::tree() const {
    const Address t = read<Address>(tree_slot_);
    return t ? t : tree_;
}

Address Reader::root() const {
    return read<Address>(tree() + layout_.tree_root);
}

// ---- Names ------------------------------------------------------------------------------------

std::string Reader::class_name(Address object) const {
    if (!userPointer(object)) return {};
    const Address vtable = read<Address>(object);
    if (vtable < main_.base || vtable >= main_.base + main_.size) return {};
    const Address info = read<Address>(vtable - 8);
    if (!info) return {};
    std::string name;
    // MSVC: a CompleteObjectLocator {u32 signature (1 on x64), offset, cdOffset, TypeDescriptor RVA, ...};
    // the TypeDescriptor's name ".?AVNode3D@@" is at +16.
    if (read<std::uint32_t>(info) == 1) {
        const std::uint32_t descriptor = read<std::uint32_t>(info + 12);
        char text[128] = {};
        process_->read(main_.base + descriptor + 16, text, sizeof(text) - 1);
        name = text;
        if (name.starts_with(".?AV") || name.starts_with(".?AU")) {
            name = name.substr(4, name.find('@') - 4);
            return name;
        }
    }
    // GCC/Clang: a type_info {vtable, const char* name}, the name mangled: "6Node3D".
    const Address mangled = read<Address>(info + 8);
    if (userPointer(mangled) || (mangled >= main_.base && mangled < main_.base + main_.size)) {
        char text[128] = {};
        process_->read(mangled, text, sizeof(text) - 1);
        std::size_t i = 0;
        std::size_t length = 0;
        while (std::isdigit(static_cast<unsigned char>(text[i]))) length = length * 10 + (text[i++] - '0');
        if (length > 0 && i + length < sizeof(text)) return std::string(text + i, length);
    }
    return {};
}

std::string Reader::string(Address chars) const {
    // Godot's String: a pointer to char32_t characters, the element count (with the final 0)
    // as a u32 just before them.
    if (!userPointer(chars & ~7ull)) return {};
    const auto size = read<std::uint32_t>(chars - 4);
    if (size == 0 || size > 4096) return {};
    std::u32string text(size - 1, U'\0');
    process_->read(chars, text.data(), text.size() * 4);
    std::string out;
    for (const char32_t c : text) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::string Reader::string_name(Address data) const {
    // StringName::_Data: {u32 refcount, u32 static_count, const char* cname, String name, ...}
    if (!userPointer(data)) return {};
    const Address cname = read<Address>(data + 8);
    if (cname) {
        char text[256] = {};
        process_->read(cname, text, sizeof(text) - 1);
        return text;
    }
    return string(read<Address>(data + 16));
}

std::string Reader::node_name(Address node) const {
    return string_name(read<Address>(node + layout_.node_name));
}

Address Reader::parent(Address node) const {
    return read<Address>(node + layout_.node_parent);
}

std::vector<Address> Reader::children(Address node) const {
    std::vector<Address> out;
    const auto count = read<std::uint32_t>(node + layout_.node_children_count);
    const Address list = read<Address>(node + layout_.node_children);
    if (!list || count > 100'000) return out;
    out.resize(count);
    if (process_->read(list, out.data(), out.size() * 8) != out.size() * 8) out.clear();
    std::erase_if(out, [](Address a) { return !userPointer(a); });
    return out;
}

std::string Reader::node_path(Address node) const {
    std::vector<std::string> parts;
    const Address top = root();
    for (int depth = 0; node && node != top && depth < 256; ++depth) {
        parts.push_back(node_name(node));
        node = parent(node);
    }
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) out += (out.empty() ? "" : "/") + *it;
    return out;
}

Address Reader::find_node(std::string_view path) const {
    std::string p(path);
    if (p.starts_with("/root")) p = p.substr(5);
    while (!p.empty() && p.front() == '/') p.erase(0, 1);
    Address node = root();
    std::size_t start = 0;
    while (node && start < p.size()) {
        const auto slash = p.find('/', start);
        const std::string part = p.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        start = slash == std::string::npos ? p.size() : slash + 1;
        if (part.empty()) continue;
        Address next = 0;
        for (const Address child : children(node)) {
            if (node_name(child) == part) {
                next = child;
                break;
            }
        }
        node = next;
    }
    return node;
}

std::vector<Address> Reader::find_nodes(std::string_view text, std::size_t max) const {
    std::vector<Address> out;
    const std::string wanted = lower(text);
    std::function<void(Address, int)> walk = [&](Address node, int depth) {
        if (out.size() >= max || depth > 64) return;
        if (lower(node_name(node)).find(wanted) != std::string::npos) out.push_back(node);
        for (const Address child : children(node)) walk(child, depth + 1);
    };
    walk(root(), 0);
    return out;
}

// ---- Script variables ---------------------------------------------------------------------------

bool Reader::check_script_layout(Address node) const {
    // member_indices has as many entries as the instance has members; look for it if the
    // expected place doesn't hold that (another build of Godot).
    const Address instance = read<Address>(node + layout_.script_instance);
    const Address script = read<Address>(instance + layout_.instance_script);
    const Address members = read<Address>(instance + layout_.instance_members);
    if (!script || !members) return false;
    const auto count = read<std::uint32_t>(members - 4);
    auto fits = [&](std::uint32_t at) {
        // HashMap: {allocator, Element** elements, u32* hashes, Element* head, Element* tail, u32 capacity_index, u32 num}
        if (read<std::uint32_t>(script + at + 44) != count || count == 0) return false;
        Address e = read<Address>(script + at + 24);
        for (std::uint32_t n = 0; n < count; ++n) {
            if (!userPointer(e)) return false;
            const auto index = read<std::int32_t>(e + 24);
            if (index < 0 || static_cast<std::uint32_t>(index) >= count || string_name(read<Address>(e + 16)).empty()) return false;
            e = read<Address>(e);
        }
        return e == 0;
    };
    if (fits(layout_.script_member_indices)) return true;
    for (std::uint32_t at = 400; at < 1600; at += 8) {
        if (fits(at)) {
            const_cast<Layout&>(layout_).script_member_indices = at;
            return true;
        }
    }
    return false;
}

std::vector<Variable> Reader::variables(Address node) const {
    std::vector<Variable> out;
    const Address instance = read<Address>(node + layout_.script_instance);
    if (!userPointer(instance)) return out;
    const Address vtable = read<Address>(instance);
    if (vtable < main_.base || vtable >= main_.base + main_.size) return out;
    if (class_name(instance) != "GDScriptInstance") return out;  // C# and others: not handled
    if (!script_layout_checked_ && check_script_layout(node)) script_layout_checked_ = true;
    const Address script = read<Address>(instance + layout_.instance_script);
    const Address members = read<Address>(instance + layout_.instance_members);
    if (!script || !members) return out;
    const auto count = read<std::uint32_t>(members - 4);
    Address e = read<Address>(script + layout_.script_member_indices + 24);
    for (std::uint32_t n = 0; e && n < 4096; ++n) {
        Variable v;
        v.name = string_name(read<Address>(e + 16));
        v.index = read<std::int32_t>(e + 24);
        if (v.index >= 0 && static_cast<std::uint32_t>(v.index) < count) {
            v.variant = members + static_cast<Address>(v.index) * 24;
            v.type = read<std::uint32_t>(v.variant);
            out.push_back(std::move(v));
        }
        e = read<Address>(e);
    }
    std::sort(out.begin(), out.end(), [](const Variable& a, const Variable& b) { return a.index < b.index; });
    return out;
}

std::string Reader::format_variant(Address at) const {
    const auto type = read<std::uint32_t>(at);
    switch (type) {
        case Nil: return "null";
        case Bool: return read<std::uint8_t>(at + 8) ? "true" : "false";
        case Int: return std::to_string(read<std::int64_t>(at + 8));
        case Float: {
            char text[64];
            std::snprintf(text, sizeof(text), "%.10g", read<double>(at + 8));
            return text;
        }
        case String: return "\"" + string(read<Address>(at + 8)) + "\"";
        case StringName: return "&\"" + string_name(read<Address>(at + 8)) + "\"";
        case Vector2:
        case Vector3:
        case Color: {
            const int n = type == Vector2 ? 2 : type == Vector3 ? 3 : 4;
            std::string out = variant_type_name(type) + "(";
            for (int i = 0; i < n; ++i) {
                char text[32];
                std::snprintf(text, sizeof(text), "%s%.6g", i ? ", " : "", read<float>(at + 8 + i * 4));
                out += text;
            }
            return out + ")";
        }
        case Object: {
            const Address object = read<Address>(at + 16);
            if (!object) return "null";
            const std::string cls = class_name(object);
            if (cls.empty()) return "Object (freed)";
            const std::string name = read<Address>(object + layout_.node_tree) == tree() ? node_name(object) : std::string();
            return name.empty() ? cls : cls + " \"" + name + "\"";
        }
        default: return variant_type_name(type);
    }
}

// ---- Paths ------------------------------------------------------------------------------------

bool is_path(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    return text.size() > 6 && lower(text.substr(0, 6)) == "godot:";
}

std::optional<PathTarget> resolve_path(const Reader& reader, std::string_view text, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<PathTarget> {
        if (error) *error = why;
        return std::nullopt;
    };
    std::string body(text);
    while (!body.empty() && body.front() == ' ') body.erase(0, 1);
    while (!body.empty() && body.back() == ' ') body.pop_back();
    if (is_path(body)) body = body.substr(6);
    // Node names can't contain '.', so a '.' after the last '/' starts a variable.
    std::string nodePath = body, variable;
    const auto slash = body.rfind('/');
    if (const auto dot = body.find('.', slash == std::string::npos ? 0 : slash); dot != std::string::npos) {
        nodePath = body.substr(0, dot);
        variable = body.substr(dot + 1);
    }
    const Address node = reader.find_node(nodePath);
    if (!node) return fail("There's no node " + nodePath + " in the scene tree (paths start below the root, e.g. godot:main/Player).");

    PathTarget target;
    target.node = node;
    target.description = reader.node_path(node) + (variable.empty() ? "" : "." + variable);
    // From SceneTree::singleton: tree -> root -> (children, i) per level.
    target.path = reader.tree_slot();
    const Layout& layout = reader.layout();
    target.path.offsets.push_back(layout.tree_root);
    std::vector<Address> chain;
    for (Address n = node; n && n != reader.root(); n = reader.parent(n)) chain.push_back(n);
    std::reverse(chain.begin(), chain.end());
    Address at = reader.root();
    for (const Address n : chain) {
        const auto kids = reader.children(at);
        const auto it = std::find(kids.begin(), kids.end(), n);
        if (it == kids.end()) return fail("The scene tree changed while it was being read; try again.");
        target.path.offsets.push_back(layout.node_children);
        target.path.offsets.push_back(static_cast<std::int64_t>((it - kids.begin()) * 8));
        at = n;
    }
    if (variable.empty()) {
        target.path.offsets.push_back(0);
        return target;
    }
    const auto vars = reader.variables(node);
    const auto v = std::find_if(vars.begin(), vars.end(), [&](const Variable& x) { return x.name == variable; });
    if (v == vars.end()) {
        if (vars.empty()) return fail(target.description.substr(0, target.description.rfind('.')) + " has no GDScript variables.");
        return fail(reader.node_path(node) + "'s script has no variable " + variable + ".");
    }
    target.variable = *v;
    target.path.offsets.push_back(layout.script_instance);
    target.path.offsets.push_back(layout.instance_members);
    target.path.offsets.push_back(static_cast<std::int64_t>(v->index) * 24 + 8);  // the value, after the type
    if (v->type == Bool) target.value_type = std::make_pair(ValueType::Int8, 1);
    if (v->type == Int) target.value_type = std::make_pair(ValueType::Int64, 8);
    if (v->type == Float) target.value_type = std::make_pair(ValueType::Double, 8);
    return target;
}

}  // namespace mmod::godot
