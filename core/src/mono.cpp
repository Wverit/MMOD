#include "mmod/core/mono.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>

namespace mmod::mono {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::wstring lowerWide(std::wstring text) {
    for (wchar_t& c : text) c = static_cast<wchar_t>(std::towlower(c));
    return text;
}

std::vector<std::string> splitOn(std::string_view text, char separator) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto next = text.find(separator, at);
        parts.emplace_back(text.substr(at, next == std::string_view::npos ? std::string_view::npos : next - at));
        if (next == std::string_view::npos) break;
        at = next + 1;
    }
    return parts;
}

// IL2CPP names assemblies by their file ("Assembly-CSharp.dll"), Mono without the ".dll".
std::string assemblyName(std::string name) {
    if (name.size() > 4 && lower(name.substr(name.size() - 4)) == ".dll") name.resize(name.size() - 4);
    return name;
}

std::uint64_t hexNumber(const std::string& text) {
    return std::strtoull(text.c_str(), nullptr, 16);
}

std::string hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(value));
    return text;
}

// The element type of an array or List type name: "System.Single[]" / "...List<System.Single>"
// -> "System.Single".
std::string elementTypeName(const std::string& type) {
    if (type.size() > 2 && type.ends_with("[]")) return type.substr(0, type.size() - 2);
    const auto open = type.find('<');
    if (open != std::string::npos && type.back() == '>') return type.substr(open + 1, type.size() - open - 2);
    return {};
}

// Built-in C# types by name: their type code and size.
std::optional<std::pair<int, int>> primitive(const std::string& name) {
    static const std::map<std::string, std::pair<int, int>> known = {
        {"System.Boolean", {type_code::Boolean, 1}}, {"System.Byte", {type_code::U1, 1}},
        {"System.SByte", {type_code::I1, 1}},        {"System.Char", {type_code::Char, 2}},
        {"System.Int16", {type_code::I2, 2}},        {"System.UInt16", {type_code::U2, 2}},
        {"System.Int32", {type_code::I4, 4}},        {"System.UInt32", {type_code::U4, 4}},
        {"System.Int64", {type_code::I8, 8}},        {"System.UInt64", {type_code::U8, 8}},
        {"System.Single", {type_code::R4, 4}},       {"System.Double", {type_code::R8, 8}},
        {"System.IntPtr", {type_code::IntPtr, 8}},   {"System.UIntPtr", {type_code::UIntPtr, 8}},
        {"bool", {type_code::Boolean, 1}},           {"byte", {type_code::U1, 1}},
        {"sbyte", {type_code::I1, 1}},               {"char", {type_code::Char, 2}},
        {"short", {type_code::I2, 2}},               {"ushort", {type_code::U2, 2}},
        {"int", {type_code::I4, 4}},                 {"uint", {type_code::U4, 4}},
        {"long", {type_code::I8, 8}},                {"ulong", {type_code::U8, 8}},
        {"single", {type_code::R4, 4}},              {"float", {type_code::R4, 4}},
        {"double", {type_code::R8, 8}},
    };
    const auto it = known.find(name);
    if (it == known.end()) return std::nullopt;
    return it->second;
}

}  // namespace

bool present(const ModuleMap& modules) {
    for (const auto& m : modules.modules()) {
        const std::wstring name = lowerWide(m.name);
        if (name == L"mono-2.0-bdwgc.dll" || name == L"mono-2.0-sgen.dll" || name == L"mono-2.0.dll" || name == L"mono.dll") {
            return true;
        }
    }
    return false;
}

bool is_il2cpp(const ModuleMap& modules) {
    for (const auto& m : modules.modules()) {
        if (lowerWide(m.name) == L"gameassembly.dll") return true;
    }
    return false;
}

bool supported(const ModuleMap& modules) {
    return present(modules) || is_il2cpp(modules);
}

bool Field::is_reference() const noexcept {
    switch (type_code) {
        case type_code::String:
        case type_code::Class:
        case type_code::Object:
        case type_code::SzArray:
        case type_code::Array:
        case type_code::GenericInstance:  // mostly classes (List<T>, Dictionary<K,V>); see resolve_path
            return true;
        default:
            return false;
    }
}

// ---- Client ---------------------------------------------------------------------------------------

std::unique_ptr<Client> Client::attach(const Process& process, const ModuleMap& modules,
                                       const std::filesystem::path& helper_dll, std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    if (!supported(modules)) {
        problem = "This isn't a Unity game (neither a Mono runtime nor GameAssembly.dll is loaded).";
        return nullptr;
    }
    auto helper = HelperConnection::load(process, modules, helper_dll, &problem);
    if (!helper) return nullptr;
    auto client = std::make_unique<Client>(std::move(helper));
    const auto info = client->ask("info", &problem);
    if (!info) return nullptr;
    client->runtime_ = info->substr(0, info->find(' '));
    client->il2cpp_ = info->ends_with(" il2cpp");
    return client;
}

std::optional<std::string> Client::ask(const std::string& request, std::string* error) {
    std::string problem;
    const auto reply = helper_->request("mono " + request, &problem, std::chrono::seconds(30));
    if (!reply) {
        if (error) *error = problem;
        return std::nullopt;
    }
    if (reply->starts_with("error ")) {
        if (error) {
            std::string text = reply->substr(6);
            if (!text.empty()) text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
            *error = text + ".";
        }
        return std::nullopt;
    }
    if (reply->starts_with("ok\n")) return reply->substr(3);
    if (reply->starts_with("ok ")) return reply->substr(3);
    if (*reply == "ok") return std::string();
    if (error) *error = "Unexpected answer from the helper: " + reply->substr(0, 80);
    return std::nullopt;
}

std::optional<std::vector<Assembly>> Client::assemblies(std::string* error) {
    if (assemblies_) return assemblies_;
    const auto reply = ask("assemblies", error);
    if (!reply) return std::nullopt;
    std::vector<Assembly> list;
    for (const auto& line : splitOn(*reply, '\n')) {
        const auto cols = splitOn(line, '\t');
        if (cols.size() < 3) continue;
        list.push_back({hexNumber(cols[0]), assemblyName(cols[1]), cols[2]});
    }
    // The game's own code first, then the rest by name.
    std::stable_sort(list.begin(), list.end(), [](const Assembly& a, const Assembly& b) {
        const bool ga = a.name.starts_with("Assembly-CSharp");
        const bool gb = b.name.starts_with("Assembly-CSharp");
        if (ga != gb) return ga;
        return lower(a.name) < lower(b.name);
    });
    assemblies_ = std::move(list);
    return assemblies_;
}

std::optional<Assembly> Client::assembly(std::string_view name, std::string* error) {
    const auto all = assemblies(error);
    if (!all) return std::nullopt;
    const std::string wanted = lower(name);
    for (const auto& a : *all) {
        if (lower(a.name) == wanted) return a;
    }
    if (error) *error = "There's no assembly called " + std::string(name) + " in the game.";
    return std::nullopt;
}

std::optional<std::vector<TypeEntry>> Client::types(Address image, std::string* error) {
    if (const auto it = types_.find(image); it != types_.end()) return it->second;
    const auto reply = ask("types " + hex(image), error);
    if (!reply) return std::nullopt;
    std::vector<TypeEntry> list;
    std::map<std::uint32_t, std::size_t> byToken;
    for (const auto& line : splitOn(*reply, '\n')) {
        const auto cols = splitOn(line, '\t');
        if (cols.size() < 5) continue;
        TypeEntry t;
        t.token = static_cast<std::uint32_t>(hexNumber(cols[0]));
        t.ns = cols[1];
        t.name = cols[2];
        t.enclosing = static_cast<std::uint32_t>(hexNumber(cols[3]));
        t.flags = static_cast<std::uint32_t>(hexNumber(cols[4]));
        byToken[t.token] = list.size();
        list.push_back(std::move(t));
    }
    // Full names: nested classes as Outer+Inner, in the outer class's namespace.
    for (auto& t : list) {
        std::string name = t.name;
        std::string ns = t.ns;
        std::uint32_t outer = t.enclosing;
        for (int depth = 0; outer && depth < 16; ++depth) {
            const auto it = byToken.find(outer);
            if (it == byToken.end()) break;
            name = list[it->second].name + "+" + name;
            ns = list[it->second].ns;
            outer = list[it->second].enclosing;
        }
        t.full_name = ns.empty() ? name : ns + "." + name;
    }
    types_[image] = list;
    return list;
}

std::optional<ClassInfo> Client::parseClass(const std::string& reply, std::string* error) {
    ClassInfo c;
    bool header = false;
    for (const auto& line : splitOn(reply, '\n')) {
        const auto cols = splitOn(line, '\t');
        if (cols.empty()) continue;
        if (cols[0] == "C" && cols.size() >= 13) {
            header = true;
            c.handle = hexNumber(cols[1]);
            c.image = hexNumber(cols[2]);
            c.token = static_cast<std::uint32_t>(hexNumber(cols[3]));
            c.ns = cols[4];
            c.name = cols[5];
            c.outer = hexNumber(cols[6]);
            c.parent = hexNumber(cols[7]);
            c.instance_size = static_cast<std::uint32_t>(hexNumber(cols[8]));
            c.value_type = cols[9] == "1";
            c.vtable = hexNumber(cols[10]);
            c.static_data = hexNumber(cols[11]);
            c.assembly = assemblyName(cols[12]);
        } else if (cols[0] == "F" && cols.size() >= 7) {
            Field f;
            f.name = cols[1];
            f.type_name = cols[2];
            f.type_code = static_cast<int>(hexNumber(cols[3]));
            f.offset = static_cast<std::uint32_t>(hexNumber(cols[4]));
            f.flags = static_cast<std::uint32_t>(hexNumber(cols[5]));
            f.type_class = hexNumber(cols[6]);
            c.fields.push_back(std::move(f));
        } else if (cols[0] == "M" && cols.size() >= 7) {
            Method m;
            m.handle = hexNumber(cols[1]);
            m.name = cols[2];
            m.signature = cols[3];
            m.flags = static_cast<std::uint32_t>(hexNumber(cols[4]));
            m.params = static_cast<std::uint32_t>(hexNumber(cols[5]));
            m.return_type = cols[6];
            if (cols.size() >= 8 && !cols[7].empty()) m.param_names = splitOn(cols[7], ',');
            c.methods.push_back(std::move(m));
        }
    }
    if (!header) {
        if (error) *error = "Unexpected answer from the helper about a class.";
        return std::nullopt;
    }
    std::string name = c.name;
    std::string ns = c.ns;
    if (c.outer && c.outer != c.handle) {
        if (const auto outer = describe(c.outer)) {
            classes_[c.handle] = c;  // (in case of a loop)
            name = outer->full_name + "+" + c.name;
            ns.clear();
        }
    }
    c.full_name = ns.empty() ? name : ns + "." + name;
    classes_[c.handle] = c;
    return c;
}

std::optional<ClassInfo> Client::class_at(Address image, std::uint32_t token, std::string* error) {
    const auto reply = ask("class " + hex(image) + "\t" + hex(token), error);
    if (!reply) return std::nullopt;
    return parseClass(*reply, error);
}

std::optional<ClassInfo> Client::describe(Address klass, std::string* error) {
    // A class the game hadn't set up yet (no vtable, or static fields without their memory) is
    // asked about again; everything else comes from the cache.
    if (const auto it = classes_.find(klass); it != classes_.end()) {
        const ClassInfo& c = it->second;
        const bool open = c.name.find('`') != std::string::npos;
        const bool statics = std::any_of(c.fields.begin(), c.fields.end(), [](const Field& f) {
            return f.is_static() && !f.is_const() && !f.is_thread_static();
        });
        if ((c.vtable || open) && (c.static_data || !statics)) return c;
    }
    const auto reply = ask("describe " + hex(klass), error);
    if (!reply) return std::nullopt;
    return parseClass(*reply, error);
}

std::optional<ClassInfo> Client::object_class(Address object, std::string* error) {
    const auto reply = ask("object-class " + hex(object), error);
    if (!reply) return std::nullopt;
    return parseClass(*reply, error);
}

std::optional<ClassInfo> Client::find(std::string_view full_name, std::string* error, std::string_view assembly_name) {
    std::string name(full_name);
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(0, 1);
    if (name.empty()) {
        if (error) *error = "No class name given.";
        return std::nullopt;
    }
    const std::string key = std::string(assembly_name) + "|" + name;
    if (const auto it = found_.find(key); it != found_.end()) return describe(it->second, error);

    Address image = 0;
    if (!assembly_name.empty()) {
        const auto a = assembly(assembly_name, error);
        if (!a) return std::nullopt;
        image = a->image;
    }
    // Namespace.Name (nested: Namespace.Outer+Inner, which Mono calls Outer/Inner).
    const auto plus = name.find('+');
    const std::string outerPart = name.substr(0, plus);
    const auto dot = outerPart.rfind('.');
    if (dot != std::string::npos) {
        std::string ns = name.substr(0, dot);
        std::string simple = name.substr(dot + 1);
        std::replace(simple.begin(), simple.end(), '+', '/');
        std::string request = "find " + ns + "\t" + simple;
        if (image) request += "\t" + hex(image);
        if (const auto reply = ask(request, nullptr)) {
            auto c = parseClass(*reply, error);
            if (c) found_[key] = c->handle;
            return c;
        }
    }
    // Otherwise by its full name in the assemblies' lists (a class without a namespace, or a
    // name without its namespace if only one class has it).
    std::vector<std::pair<Assembly, TypeEntry>> exact;
    std::vector<std::pair<Assembly, TypeEntry>> bySimpleName;
    const auto all = assemblies(error);
    if (!all) return std::nullopt;
    for (const auto& a : *all) {
        if (image && a.image != image) continue;
        const auto list = types(a.image, nullptr);
        if (!list) continue;
        for (const auto& t : *list) {
            if (t.full_name == name) exact.emplace_back(a, t);
            const auto lastDot = t.full_name.rfind('.');
            const std::string simple = lastDot == std::string::npos ? t.full_name : t.full_name.substr(lastDot + 1);
            if (simple == name) bySimpleName.emplace_back(a, t);
        }
        // Stop at the game's own code if the class is there.
        if (!exact.empty() && a.name.starts_with("Assembly-CSharp")) break;
    }
    const auto& pick = !exact.empty() ? exact : bySimpleName;
    if (pick.empty()) {
        if (error) *error = "There's no class called " + name + " in the game.";
        return std::nullopt;
    }
    if (pick.size() > 1 && exact.empty()) {
        std::string names;
        for (std::size_t i = 0; i < pick.size() && i < 5; ++i) names += (i ? ", " : "") + pick[i].second.full_name;
        if (error) *error = "More than one class is called " + name + " (" + names + "); give the full name.";
        return std::nullopt;
    }
    auto c = class_at(pick[0].first.image, pick[0].second.token, error);
    if (c) found_[key] = c->handle;
    return c;
}

std::vector<std::pair<Assembly, TypeEntry>> Client::search(std::string_view text, std::size_t max,
                                                           std::string_view assembly_name) {
    std::vector<std::pair<Assembly, TypeEntry>> out;
    const std::string wanted = lower(text);
    const auto all = assemblies(nullptr);
    if (!all) return out;
    for (const auto& a : *all) {
        if (!assembly_name.empty() && lower(a.name) != lower(assembly_name)) continue;
        const auto list = types(a.image, nullptr);
        if (!list) continue;
        for (const auto& t : *list) {
            if (t.name.starts_with('<')) continue;  // compiler-made (closures, iterators)
            if (lower(t.full_name).find(wanted) == std::string::npos) continue;
            out.emplace_back(a, t);
            if (out.size() >= max) return out;
        }
    }
    return out;
}

bool Client::holds_reference(const Field& field) {
    if (field.type_code == type_code::GenericInstance && field.type_class) {
        if (const auto c = describe(field.type_class)) return !c->value_type;
    }
    return field.is_reference();
}

std::vector<Field> Client::all_fields(const ClassInfo& klass) {
    std::vector<const ClassInfo*> chain;
    std::vector<ClassInfo> parents;
    parents.reserve(32);
    Address parent = klass.parent;
    for (int depth = 0; parent && depth < 32; ++depth) {
        const auto p = describe(parent);
        if (!p) break;
        parents.push_back(*p);
        parent = p->parent;
    }
    std::vector<Field> out;
    for (auto it = parents.rbegin(); it != parents.rend(); ++it) out.insert(out.end(), it->fields.begin(), it->fields.end());
    out.insert(out.end(), klass.fields.begin(), klass.fields.end());
    return out;
}

std::optional<Field> Client::field(const ClassInfo& klass, std::string_view name, ClassInfo* owner) {
    ClassInfo current = klass;
    for (int depth = 0; depth < 32; ++depth) {
        for (const auto& f : current.fields) {
            if (f.name == name) {
                if (owner) *owner = current;
                return f;
            }
        }
        // C# properties keep their value in "<Name>k__BackingField".
        const std::string backing = "<" + std::string(name) + ">k__BackingField";
        for (const auto& f : current.fields) {
            if (f.name == backing) {
                if (owner) *owner = current;
                return f;
            }
        }
        if (!current.parent) break;
        const auto p = describe(current.parent);
        if (!p) break;
        current = *p;
    }
    return std::nullopt;
}

std::optional<Method> Client::method(const ClassInfo& klass, std::string_view name, ClassInfo* owner) {
    ClassInfo current = klass;
    for (int depth = 0; depth < 32; ++depth) {
        for (const auto& m : current.methods) {
            if (m.name == name) {
                if (owner) *owner = current;
                return m;
            }
        }
        if (!current.parent) break;
        const auto p = describe(current.parent);
        if (!p) break;
        current = *p;
    }
    return std::nullopt;
}

std::optional<Address> Client::compile(Address method, std::string* error) {
    const auto reply = ask("jit " + hex(method), error);
    if (!reply) return std::nullopt;
    const Address at = hexNumber(*reply);
    if (!at) {
        if (error) *error = "Mono didn't give an address for that method.";
        return std::nullopt;
    }
    return at;
}

std::optional<Address> Client::method_address(std::string_view text, std::string* error) {
    const auto m = method_named(text, error);
    if (!m) return std::nullopt;
    return m->code;
}

std::optional<MethodAt> Client::method_named(std::string_view text, std::string* error) {
    std::string t = is_path(text) ? path_body(text) : std::string(text);
    auto split = t.rfind(':');
    if (split == std::string::npos) split = t.rfind('.');
    if (split == std::string::npos || split == 0 || split + 1 >= t.size()) {
        if (error) *error = "Write a method as Namespace.Class:Method.";
        return std::nullopt;
    }
    const auto klass = find(t.substr(0, split), error);
    if (!klass) return std::nullopt;
    const std::string name = t.substr(split + 1);
    ClassInfo owner;
    const auto m = method(*klass, name, &owner);
    if (!m) {
        if (error) *error = klass->full_name + " has no method " + name + ".";
        return std::nullopt;
    }
    const auto code = compile(m->handle, error);
    if (!code) return std::nullopt;
    MethodAt at;
    at.method = m->handle;
    at.klass = owner.handle ? owner.handle : klass->handle;
    at.name = (owner.handle ? owner.full_name : klass->full_name) + "." + m->name;
    at.code = *code;
    at.others = std::nullopt;
    return at;
}

std::string MethodAt::label() const {
    if (!shared()) return name;
    return name + " (code shared with " + std::to_string(*others) + "+ other method" + (*others == 1 ? "" : "s") + ")";
}

std::optional<MethodAt> Client::method_at(Address code, std::string* error) {
    const auto reply = ask("method-at " + hex(code), error);
    if (!reply) return std::nullopt;
    const auto cols = splitOn(*reply, '\t');
    if (cols.size() < 6) {
        if (error) *error = "Unexpected answer from the helper about a method.";
        return std::nullopt;
    }
    MethodAt m;
    m.method = hexNumber(cols[0]);
    m.klass = hexNumber(cols[1]);
    m.name = cols[2].empty() ? cols[3] : cols[2] + "." + cols[3];
    m.code = hexNumber(cols[4]);
    m.size = static_cast<std::uint32_t>(hexNumber(cols[5]));
    if (cols.size() >= 8) {  // IL2CPP: other methods with the same code, and whether that count is final
        const auto others = static_cast<std::uint32_t>(hexNumber(cols[6]));
        m.others = others > 0 || cols[7] == "1" ? std::optional<std::uint32_t>(others) : std::nullopt;
    }
    if (m.klass) {
        if (const auto c = describe(m.klass)) {
            const auto dot = cols[3].rfind('.');
            m.name = c->full_name + "." + (dot == std::string::npos ? cols[3] : cols[3].substr(dot + 1));
        }
    }
    return m;
}

// ---- Paths ----------------------------------------------------------------------------------------

bool is_path(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    return (text.size() > 5 && lower(text.substr(0, 5)) == "mono:") || (text.size() > 7 && lower(text.substr(0, 7)) == "il2cpp:");
}

std::string path_body(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.size() >= 5 && lower(text.substr(0, 5)) == "mono:") return std::string(text.substr(5));
    if (text.size() >= 7 && lower(text.substr(0, 7)) == "il2cpp:") return std::string(text.substr(7));
    return std::string(text);
}

bool is_object_path(std::string_view text) {
    return is_path(text) && lower(path_body(text)).starts_with("object:");
}

bool is_method_path(std::string_view text) {
    return is_path(text) && !is_object_path(text) && path_body(text).find(':') != std::string::npos;
}

namespace {

// One step of a path: a field name and the indexes after it ("items[2][0]" -> items, {2, 0}).
struct Step {
    std::string name;
    std::vector<std::int64_t> indexes;
};

std::optional<Step> parseStep(const std::string& text, std::string* error) {
    Step s;
    const auto bracket = text.find('[');
    s.name = text.substr(0, bracket);
    std::size_t at = bracket;
    while (at != std::string::npos && at < text.size()) {
        const auto close = text.find(']', at);
        if (text[at] != '[' || close == std::string::npos) {
            if (error) *error = "'" + text + "' has an unfinished [index].";
            return std::nullopt;
        }
        const std::string number = text.substr(at + 1, close - at - 1);
        char* end = nullptr;
        const long long value = std::strtoll(number.c_str(), &end, 0);
        if (number.empty() || *end != '\0' || value < 0) {
            if (error) *error = "'" + number + "' isn't an index (use a number, like [0]).";
            return std::nullopt;
        }
        s.indexes.push_back(value);
        at = close + 1;
    }
    return s;
}

// Adds `offset` to where the path leads (no pointer followed).
void addOffset(PointerPath& path, std::int64_t offset) {
    if (path.offsets.empty()) {
        path.base = static_cast<Address>(static_cast<std::int64_t>(path.base) + offset);
    } else {
        path.offsets.back() += offset;
    }
}

}  // namespace

std::optional<PathTarget> resolve_path(Client& client, const Process& process, std::string_view text,
                                       std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    std::string body(text);
    while (!body.empty() && body.front() == ' ') body.erase(0, 1);
    while (!body.empty() && body.back() == ' ') body.pop_back();
    if (!is_path(body)) {
        problem = "A Mono path starts with mono: (or il2cpp:), e.g. mono:Game.GameManager.instance.player.health.";
        return std::nullopt;
    }
    body = path_body(body);
    const auto parts = splitOn(body, '.');
    const ModuleMap noModules;
    PathTarget target;

    // [i] after a field holding an array (T[]) or a List<T>: into the element.
    auto enterElements = [&](const std::vector<std::int64_t>& indexes) -> bool {
        for (const auto index : indexes) {
            const Field& from = target.field;
            const std::string element = elementTypeName(from.type_name);
            if (element.empty() || !from.is_reference()) {
                problem = target.description + " isn't an array or List.";
                return false;
            }
            if (!from.type_name.ends_with("[]")) {  // a List<T>: its elements are in _items
                const auto list = from.type_class ? client.describe(from.type_class, nullptr) : std::nullopt;
                const auto items = list ? client.field(*list, "_items") : std::nullopt;
                if (!items) {
                    problem = target.description + " (" + from.type_name + ") isn't an array or List.";
                    return false;
                }
                target.path.offsets.push_back(items->offset);
            }
            Field e;
            e.name = from.name;
            e.type_name = element;
            e.type_code = type_code::Class;
            int size = 8;
            if (const auto p = primitive(element)) {
                e.type_code = p->first;
                size = p->second;
            } else if (element == "System.String") {
                e.type_code = type_code::String;
            } else if (element != "System.Object") {
                if (const auto c = client.find(element, nullptr)) {
                    e.type_class = c->handle;
                    if (c->value_type) {
                        e.type_code = type_code::ValueType;
                        size = static_cast<int>(c->instance_size - kObjectHeader);
                        // An enum: its number (the value__ field's type).
                        if (const auto value = client.field(*c, "value__")) {
                            if (const auto vt = value_type_of(*value)) {
                                e.type_code = value->type_code;
                                size = vt->second;
                            }
                        }
                    }
                }
            }
            // A MonoArray: {vtable, sync, bounds, length, elements...}.
            target.path.offsets.push_back(0x20 + index * size);
            target.field = e;
            target.description += "[" + std::to_string(index) + "]";
        }
        return true;
    };

    std::size_t next = 0;
    if (lower(parts[0]).starts_with("object:")) {
        // An object at a fixed address (one found with find instances).
        const Address object = std::strtoull(parts[0].c_str() + 7, nullptr, 16);
        const auto c = client.object_class(object, &problem);
        if (!c) return std::nullopt;
        target.description = "object:" + hex(object);
        if (parts.size() < 2) {
            problem = "Name a field of the " + c->full_name + " after it, e.g. object:" + hex(object) + ".health.";
            return std::nullopt;
        }
        const auto step = parseStep(parts[1], &problem);
        if (!step) return std::nullopt;
        ClassInfo owner;
        const auto f = client.field(*c, step->name, &owner);
        if (!f || f->is_static()) {
            problem = c->full_name + " has no field " + step->name + ".";
            return std::nullopt;
        }
        target.path.base = object + f->offset;
        target.field = *f;
        target.owner = owner.full_name;
        target.description += "." + step->name;
        if (!enterElements(step->indexes)) return std::nullopt;
        next = 2;
    } else {
        // A class (the longest run of names that is one) and one of its static fields.
        std::optional<ClassInfo> root;
        std::string why;
        for (std::size_t k = parts.size(); k >= 1; --k) {
            std::string name;
            for (std::size_t i = 0; i < k; ++i) name += (i ? "." : "") + parts[i];
            if (name.find('[') != std::string::npos) continue;
            root = client.find(name, k == 1 ? &why : nullptr);
            if (root) {
                next = k;
                break;
            }
        }
        if (!root) {
            problem = "No class at the start of " + body + ": " + why;
            return std::nullopt;
        }
        target.description = root->full_name;
        if (next >= parts.size()) {
            problem = root->full_name + " is a class; name one of its static fields after it.";
            return std::nullopt;
        }
        const auto step = parseStep(parts[next], &problem);
        if (!step) return std::nullopt;
        ClassInfo owner;
        const auto f = client.field(*root, step->name, &owner);
        const std::string name = root->full_name + "." + step->name;
        if (!f) {
            problem = root->full_name + " has no field " + step->name + ".";
            return std::nullopt;
        }
        if (!f->is_static()) {
            problem = name + " isn't static: a path starts at a static field, or at object:<address> for an object found "
                             "with find instances.";
            return std::nullopt;
        }
        if (f->is_const()) {
            problem = name + " is a constant: it isn't stored in memory.";
            return std::nullopt;
        }
        if (f->is_thread_static()) {
            problem = name + " is [ThreadStatic]; MMOD can't follow those.";
            return std::nullopt;
        }
        if (!owner.static_data) {
            problem = owner.full_name + " has no static data yet (the game hasn't used the class).";
            return std::nullopt;
        }
        target.path.base = owner.static_data + f->offset;
        target.field = *f;
        target.owner = owner.full_name;
        target.description = name;
        if (!enterElements(step->indexes)) return std::nullopt;
        ++next;
    }

    // Each further step moves from the current field into one of its fields.
    for (; next < parts.size(); ++next) {
        const auto step = parseStep(parts[next], &problem);
        if (!step) return std::nullopt;
        const Field from = target.field;
        std::optional<ClassInfo> declared;
        if (from.type_class) declared = client.describe(from.type_class, nullptr);
        bool reference = from.is_reference();
        if (from.type_code == type_code::GenericInstance && declared) reference = !declared->value_type;
        if (!reference && from.type_code != type_code::ValueType && from.type_code != type_code::GenericInstance) {
            problem = target.description + " is a " + from.type_name + "; it has no fields.";
            return std::nullopt;
        }
        ClassInfo owner;
        std::optional<Field> f = declared ? client.field(*declared, step->name, &owner) : std::nullopt;
        if (!f && reference) {
            // Not in the declared class: look at the object's real class (a subclass).
            const auto at = resolve(process, noModules, target.path);
            const auto object = at ? process.read<Address>(*at) : std::nullopt;
            if (object && *object) {
                if (const auto actual = client.object_class(*object, nullptr)) f = client.field(*actual, step->name, &owner);
            }
        }
        if (!f || f->is_static()) {
            problem = target.description + " (" + from.type_name + ") has no field " + step->name + ".";
            return std::nullopt;
        }
        if (reference) {
            target.path.offsets.push_back(f->offset);
        } else {
            addOffset(target.path, static_cast<std::int64_t>(f->offset) - kObjectHeader);  // a struct has no header
        }
        target.field = *f;
        target.owner = owner.full_name;
        target.description += "." + step->name;
        if (!enterElements(step->indexes)) return std::nullopt;
    }
    problem.clear();
    return target;
}

std::optional<std::pair<ValueType, int>> value_type_of(const Field& field) {
    switch (field.type_code) {
        case type_code::Boolean:
        case type_code::I1:
        case type_code::U1:
            return std::pair{ValueType::Int8, 1};
        case type_code::Char:
        case type_code::I2:
        case type_code::U2:
            return std::pair{ValueType::Int16, 2};
        case type_code::I4:
        case type_code::U4:
            return std::pair{ValueType::Int32, 4};
        case type_code::I8:
        case type_code::U8:
        case type_code::IntPtr:
        case type_code::UIntPtr:
            return std::pair{ValueType::Int64, 8};
        case type_code::R4:
            return std::pair{ValueType::Float, 4};
        case type_code::R8:
            return std::pair{ValueType::Double, 8};
        default:
            return std::nullopt;
    }
}

std::optional<std::string> read_string(const Process& process, Address object, std::size_t max) {
    if (!object) return std::nullopt;
    const auto length = process.read<std::int32_t>(object + 0x10);
    if (!length || *length < 0 || static_cast<std::size_t>(*length) > 1'000'000) return std::nullopt;
    const std::size_t count = std::min<std::size_t>(static_cast<std::size_t>(*length), max);
    std::wstring chars(count, L'\0');
    if (count && process.read(object + 0x14, chars.data(), count * 2) != count * 2) return std::nullopt;
    if (chars.empty()) return std::string();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, chars.data(), static_cast<int>(chars.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, chars.data(), static_cast<int>(chars.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

namespace {

// Whether `value` (a reference field's contents) is null or leads to something shaped like an
// object: {vtable -> {class, ...}, ...} in Mono, {class -> {image, ...}, ...} in IL2CPP.
bool plausibleReference(const Process& process, Address value) {
    if (value == 0) return true;
    if ((value & 7) != 0 || value < 0x10000 || value >= 0x800000000000) return false;
    const auto vtable = process.read<Address>(value);
    if (!vtable || (*vtable & 7) != 0 || *vtable < 0x10000 || *vtable >= 0x800000000000) return false;
    // Mono: vtable -> class; IL2CPP: class -> its first field (the image). Either way a pointer.
    const auto next = process.read<Address>(*vtable);
    return next && *next >= 0x10000 && *next < 0x800000000000;
}

bool plausibleObject(const Process& process, Address object, const ClassInfo& klass, const std::vector<Field>& fields) {
    const std::size_t size = std::clamp<std::size_t>(klass.instance_size, kObjectHeader, 0x10000);
    std::vector<std::uint8_t> bytes(size);
    if (process.read(object, bytes.data(), size) != size) return false;
    // IL2CPP: objects start with their class, which IL2CPP's own data points at all over the
    // place. An object's monitor (lock) is almost always empty; in that data the next field isn't.
    if (klass.vtable == klass.handle) {
        Address monitor = 0;
        std::memcpy(&monitor, bytes.data() + 8, 8);
        if (monitor != 0) return false;
    }
    for (const auto& f : fields) {
        if (f.is_static() || f.offset + 8 > size) continue;
        if (f.type_code == type_code::Boolean && bytes[f.offset] > 1) return false;
        // Certain references only (a generic field may be a struct, e.g. Nullable<int>).
        const bool reference = f.type_code == type_code::Class || f.type_code == type_code::String ||
                               f.type_code == type_code::SzArray || f.type_code == type_code::Object ||
                               f.type_code == type_code::Array;
        if (reference) {
            Address value = 0;
            std::memcpy(&value, bytes.data() + f.offset, 8);
            if (!plausibleReference(process, value)) return false;
        }
    }
    return true;
}

}  // namespace

std::vector<Address> find_instances(const Process& process, const ClassInfo& klass, std::size_t max,
                                    const std::vector<Field>* fields) {
    std::vector<Address> found;
    if (!klass.vtable) return found;
    constexpr std::size_t kChunk = 1 << 20;
    std::vector<std::uint64_t> buffer(kChunk / 8);
    for (const auto& region : process.regions()) {
        if (!region.readable() || !region.writable() || region.type != MEM_PRIVATE) continue;
        for (std::size_t at = 0; at < region.size; at += kChunk) {
            const std::size_t size = std::min(kChunk, region.size - at);
            const std::size_t got = process.read(region.base + at, buffer.data(), size);
            for (std::size_t i = 0; i < got / 8; ++i) {
                if (buffer[i] != klass.vtable) continue;
                const Address object = region.base + at + i * 8;
                if (fields && !plausibleObject(process, object, klass, *fields)) continue;
                found.push_back(object);
                if (found.size() >= max) return found;
            }
        }
    }
    return found;
}

std::string describe_field(const Field& field) {
    std::string where;
    if (field.is_const()) {
        where = "constant";
    } else if (field.is_thread_static()) {
        where = "thread-static";
    } else if (field.is_static()) {
        where = "static +0x" + hex(field.offset);
    } else {
        where = "+0x" + hex(field.offset);
    }
    return field.name + ": " + field.type_name + " (" + where + ")";
}

}  // namespace mmod::mono
