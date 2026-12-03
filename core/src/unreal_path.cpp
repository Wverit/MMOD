#include "mmod/core/unreal_path.hpp"

#include <unordered_set>
#include <unordered_map>
#include <functional>
#include <algorithm>

#include <cctype>
#include <charconv>
#include <vector>

namespace mmod::unreal {
namespace {

PointerPath with_offset(PointerPath path, std::int64_t delta) {
    if (path.offsets.empty()) {
        path.base += static_cast<Address>(delta);
    } else {
        path.offsets.back() += delta;
    }
    return path;
}

PointerPath deref(PointerPath path) {
    path.offsets.push_back(0);
    return path;
}

bool equals_ignore_case(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// Splits "A.B[2].C" into segments. Field names can contain spaces, so only '.' separates.
std::vector<std::string> split(std::string_view text) {
    std::vector<std::string> out;
    std::string current;
    for (const char c : text) {
        if (c == '.') {
            out.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    out.push_back(current);
    for (auto& s : out) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    }
    return out;
}

bool fail(std::string* error, std::string message) {
    if (error) *error = std::move(message);
    return false;
}

}  // namespace

std::optional<std::pair<ValueType, int>> value_type_of(const Property& p) {
    const std::string& t = p.type;
    if (t == "BoolProperty") return std::pair{ValueType::Bool, 1};  // its bits: Property::bool_mask
    if (t == "Int8Property" || t == "ByteProperty") return std::pair{ValueType::Int8, 1};
    if (t == "EnumProperty" && p.element_size == 1) return std::pair{ValueType::Int8, 1};
    if (t == "Int16Property" || t == "UInt16Property") return std::pair{ValueType::Int16, 2};
    if (t == "IntProperty" || t == "UInt32Property") return std::pair{ValueType::Int32, 4};
    if (t == "Int64Property" || t == "UInt64Property") return std::pair{ValueType::Int64, 8};
    if (t == "FloatProperty") return std::pair{ValueType::Float, 4};
    if (t == "DoubleProperty") return std::pair{ValueType::Double, 8};
    return std::nullopt;
}

PointerPath value_path(const PathTarget& target) {
    if (!target.is_object && target.property.type == "BoolProperty") {
        return with_offset(target.path, target.property.bool_byte_offset);
    }
    return target.path;
}

std::optional<PathTarget> resolve_path(const Reader& reader, const Process& process, const ModuleMap& modules,
                                       std::string_view text, std::string* error) {
    const auto segments = split(text);
    if (segments.empty() || segments.front().empty()) {
        fail(error, "Empty path. Start with player, world or object:N.");
        return std::nullopt;
    }

    PathTarget t;
    t.is_object = true;
    const std::string& root = segments.front();
    const ModuleInfo& main = reader.main_module();
    if (equals_ignore_case(root, "player")) {
        std::vector<std::int64_t> offsets;
        if (!reader.player_pawn(&offsets)) {
            fail(error, "There's no player character right now (in a menu or loading?).");
            return std::nullopt;
        }
        t.path = {main.name, reader.gworld() - main.base, offsets};
    } else if (equals_ignore_case(root, "world")) {
        if (!reader.gworld()) {
            fail(error, "GWorld wasn't found in this game.");
            return std::nullopt;
        }
        t.path = {main.name, reader.gworld() - main.base, {0}};
    } else if (root.rfind("object:", 0) == 0) {
        std::int32_t index = -1;
        const char* first = root.data() + 7;
        const auto [end, ec] = std::from_chars(first, root.data() + root.size(), index);
        const Address object = ec == std::errc{} && end == root.data() + root.size() ? reader.object_at(index) : 0;
        if (!object) {
            fail(error, "There's no object " + root.substr(7) + ".");
            return std::nullopt;
        }
        t.path = {L"", object, {}};
    } else {
        fail(error, "Paths start with player, world or object:N (not '" + root + "').");
        return std::nullopt;
    }
    t.description = root;

    // `struct_type`: when the current field is a struct we've entered, its UScriptStruct.
    Address struct_type = 0;
    for (std::size_t i = 1; i < segments.size(); ++i) {
        std::string name = segments[i];
        std::optional<std::int64_t> index;
        std::optional<std::string> key;  // "Field[...]": an array index, or a map key
        if (const auto open = name.find('['); open != std::string::npos && name.back() == ']') {
            key = name.substr(open + 1, name.size() - open - 2);
            std::int64_t value = 0;
            const auto [end, ec] = std::from_chars(key->data(), key->data() + key->size(), value);
            if (ec == std::errc{} && end == key->data() + key->size() && value >= 0) index = value;
            name = name.substr(0, open);
            while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.pop_back();
        }

        // Step into what the current target holds.
        Address container_type = 0;
        PointerPath container = t.path;
        if (t.is_object) {
            const auto object = resolve(process, modules, t.path);
            if (!object || !reader.is_object(*object)) {
                fail(error, t.description + " can't be followed right now.");
                return std::nullopt;
            }
            container_type = reader.class_of(*object);
        } else if (t.property.type == "ObjectProperty") {
            container = deref(t.path);
            const auto object = resolve(process, modules, container);
            if (!object || !*object || !reader.is_object(*object)) {
                fail(error, t.description + " is null right now.");
                return std::nullopt;
            }
            container_type = reader.class_of(*object);
        } else if (struct_type) {
            container_type = struct_type;
        } else {
            fail(error, t.description + " is a " + t.property.type + ", which has no fields.");
            return std::nullopt;
        }

        std::optional<Property> found = reader.find_property(container_type, name);
        if (!found) {
            for (const auto& p : reader.properties(container_type)) {
                if (equals_ignore_case(p.name, name)) found = p;
            }
        }
        if (!found) {
            fail(error, "No field '" + name + "' in " + reader.object_name(container_type) + " (at " + t.description + ").");
            return std::nullopt;
        }

        t.is_object = false;
        t.property = *found;
        t.path = with_offset(container, found->offset);
        t.description += "." + found->name;
        struct_type = found->is_struct() ? found->struct_type : 0;

        if (key && (found->is_map() || found->is_set())) {
            // TMap / TSet: find the entry whose key reads as the text in brackets (an enum's
            // display name, a number, a name or a string; case doesn't matter).
            const auto at = resolve(process, modules, t.path);
            const auto entries = at ? reader.map_entries(*at, *found, 4096) : std::vector<MapEntry>{};
            const auto match = std::find_if(entries.begin(), entries.end(), [&](const MapEntry& e) { return equals_ignore_case(e.key, *key); });
            if (match == entries.end()) {
                std::string keys;
                for (std::size_t k = 0; k < entries.size() && k < 12; ++k) keys += (k ? ", " : "") + entries[k].key;
                fail(error, t.description + " has no entry '" + *key + "'." + (keys.empty() ? std::string() : " Keys: " + keys + (entries.size() > 12 ? ", ..." : "") + "."));
                return std::nullopt;
            }
            Property value = reader.read_property(found->is_map() ? found->map_value : found->inner);
            value.offset = 0;
            value.name = found->name + "[" + match->key + "]";
            t.path.offsets.push_back(static_cast<std::int64_t>(match->slot) * found->map_stride +
                                     (found->is_map() ? found->map_value_offset : 0));
            t.property = value;
            struct_type = value.is_struct() ? value.struct_type : 0;
            t.description += "[" + match->key + "]";
        } else if (key && !index) {
            fail(error, "Bad index in '" + segments[i] + "' (" + t.description + " isn't a map).");
            return std::nullopt;
        } else if (index) {
            if (found->is_array() && found->inner) {
                // TArray { T* Data; int32 Num; int32 Max; }: read Data, add index * size.
                const auto at = resolve(process, modules, t.path);
                const std::int32_t count = at ? process.read<std::int32_t>(*at + 8).value_or(0) : 0;
                if (*index >= count) {
                    fail(error, t.description + " has " + std::to_string(count) + " items.");
                    return std::nullopt;
                }
                Property inner = reader.read_property(found->inner);
                inner.offset = 0;
                inner.name = found->name + "[" + std::to_string(*index) + "]";
                t.path.offsets.push_back(*index * inner.element_size);
                t.property = inner;
                struct_type = inner.is_struct() ? inner.struct_type : 0;
            } else if (found->array_dim > 1 && *index < found->array_dim) {
                t.path = with_offset(t.path, *index * found->element_size);
            } else {
                fail(error, t.description + " isn't an array.");
                return std::nullopt;
            }
            t.description += "[" + std::to_string(*index) + "]";
        }
    }

    if (t.is_object) {
        t.object = resolve(process, modules, t.path).value_or(0);
    }
    return t;
}

std::vector<StructField> struct_fields(const Reader& reader, Address strukt) {
    std::vector<StructField> out;
    for (const auto& p : reader.properties(strukt)) {
        StructField f;
        f.offset = p.offset;
        f.name = p.name;
        f.note = p.type;
        f.source = p.field;
        if (p.type == "BoolProperty") {
            f.offset += p.bool_byte_offset;
            f.type = ValueType::Int8;
            f.length = 1;
        } else if (const auto number = value_type_of(p)) {
            f.type = number->first;
            f.length = number->second;
        } else if (p.is_object() || p.type == "StrProperty") {
            f.type = ValueType::Int64;
            f.length = 8;
            f.pointer = true;
        } else {
            f.type = ValueType::Bytes;
            f.length = std::max(1, p.element_size * std::max(1, p.array_dim));
        }
        out.push_back(std::move(f));
    }
    return out;
}

std::optional<float> game_speed(const Reader& reader, const Process& process, const ModuleMap& modules, std::string* error) {
    const auto target = resolve_path(reader, process, modules, kGameSpeedPath, error);
    if (!target) return std::nullopt;
    const auto at = resolve(process, modules, target->path);
    if (!at) {
        if (error) *error = "The world settings can't be followed right now (loading?).";
        return std::nullopt;
    }
    return process.read<float>(*at);
}

bool set_game_speed(const Reader& reader, Process& process, const ModuleMap& modules, float speed, std::string* error) {
    speed = std::clamp(speed, kMinGameSpeed, kMaxGameSpeed);
    const auto target = resolve_path(reader, process, modules, kGameSpeedPath, error);
    if (!target) return false;
    const auto at = resolve(process, modules, target->path);
    if (!at) {
        if (error) *error = "The world settings can't be followed right now (loading?).";
        return false;
    }
    // The engine clamps the result to [MinGlobalTimeDilation, MaxGlobalTimeDilation].
    const Address settings = *at - static_cast<Address>(target->property.offset);
    const Address cls = reader.class_of(settings);
    if (const auto lo = reader.find_property(cls, "MinGlobalTimeDilation")) {
        const Address p = settings + static_cast<Address>(lo->offset);
        if (process.read<float>(p).value_or(0) > speed) process.write<float>(p, speed);
    }
    if (const auto hi = reader.find_property(cls, "MaxGlobalTimeDilation")) {
        const Address p = settings + static_cast<Address>(hi->offset);
        if (process.read<float>(p).value_or(kMaxGameSpeed) < speed) process.write<float>(p, speed);
    }
    if (!process.write<float>(*at, speed)) {
        if (error) *error = "The write failed.";
        return false;
    }
    return true;
}

namespace {

std::optional<Address> characterSpeedAt(const Reader& reader, const Process& process, const ModuleMap& modules,
                                        std::string* error) {
    const auto target = resolve_path(reader, process, modules, kCharacterSpeedPath, error);
    if (!target) return std::nullopt;
    const auto at = resolve(process, modules, target->path);
    if (!at && error) *error = "There's no player character right now (loading, or a menu?).";
    return at;
}

}  // namespace

std::vector<FieldValue> snapshot_fields(const Reader& reader, const Process& process, Address root,
                                        const std::string& root_name, int depth, std::size_t max) {
    std::vector<FieldValue> out;
    std::unordered_set<Address> seen;
    std::function<void(Address, const std::string&, int)> visit = [&](Address object, const std::string& name, int left) {
        if (!object || out.size() >= max || !seen.insert(object).second || !reader.is_object(object)) return;
        for (const auto& p : reader.properties(reader.class_of(object))) {
            if (out.size() >= max) return;
            if (p.array_dim == 1 && value_type_of(p)) {
                out.push_back({name + "." + p.name, p.type, reader.format_value(object, p)});
            } else if (p.is_struct() && p.struct_type) {
                // A struct's own numbers (a Health struct's Current and Max, say).
                for (Property f : reader.properties(p.struct_type)) {
                    if (f.array_dim != 1 || !value_type_of(f)) continue;
                    const std::string field = f.name;
                    f.offset += p.offset;
                    out.push_back({name + "." + p.name + "." + field, f.type, reader.format_value(object, f)});
                }
            } else if (p.is_object() && p.type == "ObjectProperty" && left > 0) {
                const Address o = process.read<Address>(object + static_cast<Address>(p.offset)).value_or(0);
                if (!o || !reader.is_object(o)) continue;
                // Not into what isn't the player's own: classes, packages, the world and its levels.
                const std::string cls = reader.class_name(o);
                if (cls == "Class" || cls == "Package" || cls == "World" || cls == "Level" ||
                    reader.object_name(o).rfind("Default__", 0) == 0) {
                    continue;
                }
                visit(o, name + "." + p.name, left - 1);
            }
        }
    };
    visit(root, root_name, depth);
    return out;
}

std::vector<FieldChange> compare_fields(const std::vector<FieldValue>& before, const std::vector<FieldValue>& after) {
    std::unordered_map<std::string, const FieldValue*> earlier;
    for (const auto& f : before) earlier.emplace(f.path, &f);
    std::vector<FieldChange> out;
    for (const auto& f : after) {
        const auto it = earlier.find(f.path);
        if (it != earlier.end() && it->second->value != f.value) out.push_back({f.path, f.type, it->second->value, f.value});
    }
    std::sort(out.begin(), out.end(), [](const FieldChange& a, const FieldChange& b) { return a.path < b.path; });
    return out;
}

std::optional<float> character_speed(const Reader& reader, const Process& process, const ModuleMap& modules,
                                     std::string* error) {
    const auto at = characterSpeedAt(reader, process, modules, error);
    if (!at) return std::nullopt;
    return process.read<float>(*at);
}

bool set_character_speed(const Reader& reader, Process& process, const ModuleMap& modules, float speed,
                         std::string* error) {
    const auto at = characterSpeedAt(reader, process, modules, error);
    if (!at) return false;
    if (!process.write<float>(*at, std::clamp(speed, kMinGameSpeed, kMaxGameSpeed))) {
        if (error) *error = "The write failed.";
        return false;
    }
    return true;
}

}  // namespace mmod::unreal
