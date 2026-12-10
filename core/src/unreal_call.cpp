#include "mmod/core/unreal_call.hpp"

#include <unordered_map>
#include <cmath>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <regex>
#include <set>

#include "mmod/core/disasm.hpp"

namespace mmod::unreal {
namespace {

constexpr std::uint32_t kFuncNative = 0x400;
constexpr std::uint32_t kFuncStatic = 0x2000;

std::string hex(std::uint64_t v) {
    char t[32];
    std::snprintf(t, sizeof t, "%llX", static_cast<unsigned long long>(v));
    return t;
}

// An object by its exact name (Default__ objects too).
// An object by its exact name. Finding one looks through every object (more than half a second in
// a big game), so what was found is kept, and checked to still be that object before it's used again.
Address objectNamed(const Reader& reader, const std::string& name) {
    static std::mutex lock;
    static std::unordered_map<std::string, Address> found;
    {
        std::lock_guard hold(lock);
        const auto it = found.find(name);
        if (it != found.end() && reader.is_object(it->second) && reader.object_name(it->second) == name) return it->second;
    }
    for (const auto& o : reader.find_objects(name, 20, true)) {
        if (o.name == name) {
            std::lock_guard hold(lock);
            found[name] = o.address;
            return o.address;
        }
    }
    return 0;
}

// A UFunction and what's needed to call it.
struct Function {
    Address function = 0;
    Address self = 0;  // the object to call it on (static functions: the class's default object)
    std::int32_t parms_size = 0;
    std::int32_t return_offset = -1;
    std::vector<Property> params;
};

std::optional<Function> functionNamed(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                      const std::string& owner, const std::string& name, std::string* error) {
    Function f;
    for (const auto& o : reader.find_objects(name, 50)) {
        if (o.name == name && o.class_name == "Function" && reader.object_name(reader.outer_of(o.address)) == owner) {
            f.function = o.address;
        }
    }
    if (!f.function) {
        *error = "This game has no " + owner + "." + name + ".";
        return std::nullopt;
    }
    const auto flags = process.read<std::uint32_t>(f.function + pe.flags_offset).value_or(0);
    if (!(flags & kFuncNative) || !(flags & kFuncStatic)) {
        *error = owner + "." + name + " doesn't look like the engine's function (its flags are 0x" + hex(flags) +
                 "), so MMOD won't call it.";
        return std::nullopt;
    }
    f.parms_size = process.read<std::uint16_t>(f.function + pe.flags_offset + 6).value_or(0);
    const auto ret = process.read<std::uint16_t>(f.function + pe.flags_offset + 8).value_or(0xFFFF);
    f.return_offset = ret == 0xFFFF ? -1 : ret;
    f.params = reader.own_properties(f.function);
    for (const auto& p : f.params) {
        if (p.offset < 0 || p.offset + p.element_size > f.parms_size) {
            *error = owner + "." + name + "'s parameters don't add up, so MMOD won't call it.";
            return std::nullopt;
        }
    }
    f.self = objectNamed(reader, "Default__" + owner);
    if (!f.self) {
        *error = "This game has no Default__" + owner + " to call " + name + " on.";
        return std::nullopt;
    }
    return f;
}

const Property* param(const Function& f, const std::string& name) {
    for (const auto& p : f.params) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

void putPointer(std::vector<std::uint8_t>& bytes, std::int32_t offset, Address value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

std::string toHex(const std::vector<std::uint8_t>& bytes) {
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    for (const auto b : bytes) {
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}

// One call through the helper; the parameters after it (hex) and the reply's tail.
std::string callLine(const ProcessEventInfo& pe, const Function& f, const std::vector<std::uint8_t>& params,
                     const std::vector<std::string>& extras) {
    std::string line = "call\t" + hex(static_cast<std::uint64_t>(pe.slot)) + "\t" + hex(f.self) + "\t" + hex(f.function) + "\t" +
                       toHex(params);
    for (const auto& e : extras) line += "\t" + e;
    return line;
}

std::optional<std::string> call(HelperConnection& helper, const ProcessEventInfo& pe, const Function& f,
                                const std::vector<std::uint8_t>& params, const std::vector<std::string>& extras,
                                std::string* error) {
    const auto reply = helper.request("ue " + callLine(pe, f, params, extras), error, std::chrono::seconds(10));
    if (!reply) return std::nullopt;
    if (reply->rfind("error ", 0) == 0) {
        std::string text = reply->substr(6);
        if (!text.empty()) text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
        *error = text + ".";
        return std::nullopt;
    }
    if (reply->rfind("ok ", 0) != 0 && *reply != "ok") {
        *error = "Unexpected answer from the helper.";
        return std::nullopt;
    }
    return reply->size() > 3 ? reply->substr(3) : std::string();
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

std::optional<ProcessEventInfo> find_process_event(const Reader& reader, const Process& process, std::string* error) {
    if (process.pointer_size() != 8) {
        *error = "Calling Unreal functions works in 64-bit games only.";
        return std::nullopt;
    }
    const Address cdo = objectNamed(reader, "Default__Object");
    const Address vtable = cdo ? process.read<Address>(cdo).value_or(0) : 0;
    if (!vtable) {
        *error = "Can't find the engine's base object (Default__Object).";
        return std::nullopt;
    }
    // ProcessEvent(UObject* this, UFunction* Function, void* Parms) checks Function->FunctionFlags
    // & FUNC_Native through its second argument (rdx) before it does anything else.
    static const std::regex test(R"(^test dword ptr \[rdx\+0x([0-9A-Fa-f]+)\], 0x400$)");
    std::vector<ProcessEventInfo> found;
    std::set<Address> seen;
    for (int slot = 0; slot < 0x100; ++slot) {
        const Address fn = process.read<Address>(vtable + static_cast<Address>(slot) * 8).value_or(0);
        if (!fn) break;
        if (seen.count(fn)) continue;  // later vtables in memory repeat functions
        seen.insert(fn);
        for (const auto& ins : disassemble(process, fn, 200)) {
            if (ins.text.rfind("ret", 0) == 0) break;
            std::smatch m;
            if (std::regex_match(ins.text, m, test)) {
                found.push_back({slot, fn, static_cast<std::uint32_t>(std::stoul(m[1].str(), nullptr, 16))});
                break;
            }
        }
    }
    if (found.size() != 1) {
        *error = found.empty() ? "Can't find the engine's ProcessEvent in this game, so MMOD won't call its functions."
                               : "Found " + std::to_string(found.size()) +
                                     " functions that could be the engine's ProcessEvent, so MMOD won't guess.";
        return std::nullopt;
    }
    return found.front();
}

bool blocked_console_command(std::string_view command, std::string* why) {
    // Unreal runs "a | b" as two commands: every part is checked.
    const std::string line = lower(command);
    bool any = false;
    std::size_t at = 0;
    while (at <= line.size()) {
        const auto bar = line.find('|', at);
        std::string part = line.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
        at = bar == std::string::npos ? line.size() + 1 : bar + 1;
        part.erase(0, part.find_first_not_of(" \t"));
        const std::string first = part.substr(0, part.find_first_of(" \t"));
        if (first.empty()) continue;
        any = true;
        static const char* const online[] = {"open", "travel", "servertravel", "clienttravel", "connect", "reconnect"};
        for (const char* c : online) {
            if (first == c) {
                if (why) {
                    *why = "MMOD doesn't run \"" + first + "\": it can take the game to a server, and MMOD is for "
                           "single-player and offline games.";
                }
                return true;
            }
        }
        if (first == "exec") {  // a file of commands MMOD can't check
            if (why) *why = "MMOD doesn't run \"exec\": the commands in the file can't be checked first.";
            return true;
        }
    }
    if (!any) {
        if (why) *why = "Type a command.";
        return true;
    }
    return false;
}

bool run_console_command(const Reader& reader, const Process& process, HelperConnection& helper,
                         const ProcessEventInfo& pe, std::string_view command, std::string* error) {
    if (blocked_console_command(command, error)) return false;
    if (command.find_first_of("\t\r\n") != std::string_view::npos) {
        *error = "A command is one line.";
        return false;
    }
    const auto f = functionNamed(reader, process, pe, "KismetSystemLibrary", "ExecuteConsoleCommand", error);
    if (!f) return false;
    const Property* context = param(*f, "WorldContextObject");
    const Property* text = param(*f, "Command");
    if (!context || !text || text->type != "StrProperty") {
        *error = "This game's ExecuteConsoleCommand takes something else, so MMOD won't call it.";
        return false;
    }
    const Address world = reader.world();
    if (!world) {
        *error = "The game has no world loaded right now.";
        return false;
    }
    std::vector<std::uint8_t> params(static_cast<std::size_t>(f->parms_size), 0);
    putPointer(params, context->offset, world);  // SpecificPlayer stays null: the first player
    return call(helper, pe, *f, params, {"str:" + hex(static_cast<std::uint64_t>(text->offset)) + "=" + std::string(command)}, error)
        .has_value();
}

ConsoleState console_state(const Reader& reader, const Process& process) {
    ConsoleState s;
    for (const auto& o : reader.find_objects("GameEngine", 20)) {
        if (reader.is_a(o.address, "GameEngine")) s.engine = o.address;
    }
    if (s.engine) {
        if (const auto p = reader.find_property(reader.class_of(s.engine), "GameViewport")) {
            s.viewport = process.read<Address>(s.engine + static_cast<Address>(p->offset)).value_or(0);
        }
    }
    if (s.viewport) {
        if (const auto p = reader.find_property(reader.class_of(s.viewport), "ViewportConsole")) {
            s.console = process.read<Address>(s.viewport + static_cast<Address>(p->offset)).value_or(0);
        }
    }
    if (const Address settings = objectNamed(reader, "Default__InputSettings")) {
        if (const auto p = reader.find_property(reader.class_of(settings), "ConsoleKeys")) {
            const Address data = process.read<Address>(settings + static_cast<Address>(p->offset)).value_or(0);
            const auto count = process.read<std::int32_t>(settings + static_cast<Address>(p->offset) + 8).value_or(0);
            const std::int32_t stride = p->inner ? reader.read_property(p->inner).element_size : 0x18;
            for (std::int32_t i = 0; data && i < count && i < 16 && stride > 0; ++i) {
                const auto index = process.read<std::uint32_t>(data + static_cast<Address>(i * stride)).value_or(0);
                const auto number = process.read<std::uint32_t>(data + static_cast<Address>(i * stride) + 4).value_or(0);
                s.keys.push_back(reader.name(index, number));
            }
        }
    }
    return s;
}

// ---- Calling any function ----------------------------------------------------------------------

namespace {

constexpr std::uint64_t kCpfParm = 0x80, kCpfOutParm = 0x100, kCpfReturnParm = 0x400, kCpfReferenceParm = 0x8000000;

bool numericType(const std::string& t) {
    return t == "IntProperty" || t == "Int8Property" || t == "Int16Property" || t == "Int64Property" ||
           t == "UInt16Property" || t == "UInt32Property" || t == "UInt64Property" || t == "ByteProperty" ||
           t == "EnumProperty" || t == "FloatProperty" || t == "DoubleProperty";
}

bool putNumber(std::uint8_t* at, const std::string& type, std::int32_t size, const std::string& text) {
    if (text.empty()) return false;
    char* end = nullptr;
    if (type == "FloatProperty" || type == "DoubleProperty") {
        const double v = std::strtod(text.c_str(), &end);
        if (*end) return false;
        if (size == 4) {
            const float f = static_cast<float>(v);
            std::memcpy(at, &f, 4);
        } else {
            std::memcpy(at, &v, 8);
        }
        return true;
    }
    const long long v = std::strtoll(text.c_str(), &end, 0);
    if (*end) return false;
    std::memcpy(at, &v, static_cast<std::size_t>(std::clamp(size, 1, 8)));
    return true;
}

std::string number(const std::uint8_t* at, const std::string& type, std::int32_t size) {
    char t[64];
    if (type == "FloatProperty") {
        float f;
        std::memcpy(&f, at, 4);
        std::snprintf(t, sizeof t, "%g", f);
    } else if (type == "DoubleProperty") {
        double d;
        std::memcpy(&d, at, 8);
        std::snprintf(t, sizeof t, "%g", d);
    } else {
        std::int64_t v = 0;
        std::memcpy(&v, at, static_cast<std::size_t>(std::clamp(size, 1, 8)));
        if (size < 8 && type != "UInt32Property" && type != "UInt16Property" && type != "ByteProperty") {
            const int shift = 64 - 8 * size;
            v = (v << shift) >> shift;  // sign-extend
        }
        std::snprintf(t, sizeof t, "%lld", static_cast<long long>(v));
    }
    return t;
}

std::string formatParam(const Reader& reader, const Process& process, const Property& p, const std::uint8_t* at) {
    const std::string& t = p.type;
    if (t == "BoolProperty") return (at[p.bool_byte_offset] & (p.bool_mask ? p.bool_mask : 0xFF)) ? "true" : "false";
    if (numericType(t)) {
        std::string text = number(at, t, p.element_size);
        if (p.enum_type && (t == "ByteProperty" || t == "EnumProperty")) {
            const std::string e = reader.enum_name(p.enum_type, std::strtoll(text.c_str(), nullptr, 10));
            if (!e.empty()) text = e;
        }
        return text;
    }
    if (t == "StrProperty") {
        Address data = 0;
        std::int32_t count = 0;
        std::memcpy(&data, at, 8);
        std::memcpy(&count, at + 8, 4);
        if (!data || count <= 1) return "\"\"";
        std::wstring w(static_cast<std::size_t>(std::min(count - 1, 1024)), L'\0');
        process.read(data, w.data(), w.size() * sizeof(wchar_t));
        std::string out;
        for (const wchar_t c : w) out += c < 128 ? static_cast<char>(c) : '?';
        return "\"" + out + "\"";
    }
    if (t == "NameProperty") {
        std::uint32_t index = 0, num = 0;
        std::memcpy(&index, at, 4);
        std::memcpy(&num, at + 4, 4);
        return reader.name(index, num);
    }
    if (t == "ObjectProperty" || t == "ClassProperty" || t == "WeakObjectProperty" || t == "InterfaceProperty") {
        Address o = 0;
        std::memcpy(&o, at, 8);
        if (!o) return "null";
        if (!reader.is_object(o)) return hex(o);
        return reader.object_name(o) + " (" + reader.class_name(o) + ")";
    }
    if (t == "StructProperty" && p.struct_type) {
        std::string out = "(";
        int n = 0;
        for (const auto& f : reader.properties(p.struct_type)) {
            if (n++ >= 8) {
                out += ", ...";
                break;
            }
            out += (n > 1 ? ", " : "") + f.name + "=" + formatParam(reader, process, f, at + f.offset);
        }
        return out + ")";
    }
    return "(" + t + ")";
}

// The numeric fields of a struct, in order (a Vector's X, Y, Z), or empty if it has others.
std::vector<Property> numberFields(const Reader& reader, Address strukt) {
    std::vector<Property> fields;
    for (const auto& f : reader.properties(strukt)) {
        if (!numericType(f.type)) return {};
        fields.push_back(f);
    }
    return fields;
}

}  // namespace

std::string UFunctionInfo::signature() const {
    std::string in;
    std::string out;
    std::string returns;
    for (const auto& p : params) {
        std::string type = p.type;
        if (type.size() > 8 && type.ends_with("Property")) type.resize(type.size() - 8);
        if (p.returned) {
            returns = type;
        } else if (p.input) {
            in += (in.empty() ? "" : ", ") + type + " " + p.name;
        } else {
            out += (out.empty() ? "" : ", ") + std::string("out ") + type + " " + p.name;
        }
    }
    if (!returns.empty()) out = returns + (out.empty() ? "" : ", " + out);
    return name + "(" + in + ")" + (out.empty() ? "" : " -> " + out);
}

namespace {

// The functions of a class and its parents (or only the one named `only`, lower case: the others'
// parameters aren't read, which matters for libraries with hundreds of functions).
std::vector<UFunctionInfo> collectFunctions(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                            Address object_or_class, const std::string* only) {
    std::vector<UFunctionInfo> out;
    Address cls = reader.is_a(object_or_class, "Class") ? object_or_class : reader.class_of(object_or_class);
    const std::size_t children = reader.layout().struct_properties - 8;  // UStruct::Children
    const std::size_t propertyFlags = reader.layout().property_array_dim + 8;
    std::set<std::string> seen;  // an override hides its parent's
    for (int depth = 0; cls && depth < 32; cls = reader.super_of(cls), ++depth) {
        int guard = 0;
        for (Address f = process.read<Address>(cls + children).value_or(0); f && guard < 4000;
             f = process.read<Address>(f + 0x28).value_or(0), ++guard) {  // UField::Next
            if (reader.class_name(f) != "Function" && reader.class_name(f) != "DelegateFunction") continue;
            UFunctionInfo info;
            info.function = f;
            info.name = reader.object_name(f);
            if (only && lower(info.name) != *only) continue;
            if (seen.count(lower(info.name))) continue;
            seen.insert(lower(info.name));
            info.owner = reader.object_name(cls);
            info.flags = process.read<std::uint32_t>(f + pe.flags_offset).value_or(0);
            info.is_static = (info.flags & kFuncStatic) != 0;
            info.parms_size = process.read<std::uint16_t>(f + pe.flags_offset + 6).value_or(0);
            for (const auto& p : reader.own_properties(f)) {
                const auto flags = process.read<std::uint64_t>(p.field + propertyFlags).value_or(0);
                if (!(flags & kCpfParm)) continue;  // the function's own local variables
                FunctionParam param;
                param.name = p.name;
                param.type = p.type;
                param.offset = p.offset;
                param.size = p.element_size;
                param.returned = (flags & kCpfReturnParm) != 0;
                param.output = param.returned || (flags & kCpfOutParm);
                param.input = !param.returned && (!(flags & kCpfOutParm) || (flags & kCpfReferenceParm));
                param.property = p;
                info.params.push_back(std::move(param));
            }
            out.push_back(std::move(info));
            if (only) return out;  // the nearest one (an override hides its parent's)
        }
    }
    return out;
}

}  // namespace

std::vector<UFunctionInfo> functions_of(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                        Address object_or_class) {
    return collectFunctions(reader, process, pe, object_or_class, nullptr);
}

std::optional<UFunctionInfo> function_named(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                            Address object_or_class, std::string_view name) {
    const std::string wanted = lower(name);
    auto found = collectFunctions(reader, process, pe, object_or_class, &wanted);
    if (found.empty()) return std::nullopt;
    return std::move(found.front());
}

namespace {

// A call made ready: what it's called on and its parameter bytes.
struct PreparedCall {
    Function f;
    std::vector<std::uint8_t> params;
    std::vector<std::string> extras;
};

std::optional<PreparedCall> prepareCall(const Reader& reader, Address object, const UFunctionInfo& function,
                                        const std::vector<std::string>& arguments, std::string* error) {
    if (function.parms_size < 0 || function.parms_size > 4096) {
        *error = "That function's parameters are too big for MMOD to pass.";
        return std::nullopt;
    }
    Function f;
    f.function = function.function;
    f.parms_size = function.parms_size;
    f.self = object;
    if (function.is_static) {
        f.self = objectNamed(reader, "Default__" + function.owner);
        if (!f.self) {
            *error = "Can't find Default__" + function.owner + " to call " + function.name + " on.";
            return std::nullopt;
        }
    } else if (!object || !reader.is_object(object)) {
        *error = function.name + " belongs to an object: say which one.";
        return std::nullopt;
    }
    std::vector<std::uint8_t> params(static_cast<std::size_t>(function.parms_size), 0);
    std::vector<std::string> extras;
    std::size_t next = 0;
    std::size_t inputs = 0;
    for (const auto& p : function.params) inputs += p.input ? 1 : 0;
    if (arguments.size() != inputs) {
        *error = function.name + " takes " + std::to_string(inputs) + " argument(s), not " + std::to_string(arguments.size()) +
                 ": " + function.signature();
        return std::nullopt;
    }
    for (const auto& p : function.params) {
        if (!p.input) continue;
        const std::string& arg = arguments[next++];
        std::uint8_t* at = params.data() + p.offset;
        auto bad = [&](const std::string& why) {
            *error = p.name + " (" + p.type + "): " + why;
            return std::nullopt;
        };
        if (p.type != "StrProperty" && arg.rfind("hex:", 0) == 0) {
            // Any value's bytes as they are in memory (two hex digits each), e.g. a Transform or a
            // soft class reference another call gave back.
            const std::string bytes = arg.substr(4);
            if (bytes.size() != static_cast<std::size_t>(p.size) * 2) return bad("give its " + std::to_string(p.size) + " bytes");
            for (std::size_t i = 0; i < static_cast<std::size_t>(p.size); ++i) {
                at[i] = static_cast<std::uint8_t>(std::strtoul(bytes.substr(i * 2, 2).c_str(), nullptr, 16));
            }
        } else if (p.type == "BoolProperty") {
            const std::string v = lower(arg);
            if (v != "true" && v != "false" && v != "1" && v != "0") return bad("give true or false");
            if (v == "true" || v == "1") at[p.property.bool_byte_offset] |= p.property.bool_mask ? p.property.bool_mask : 1;
        } else if (numericType(p.type)) {
            std::string text = arg;
            if (p.property.enum_type && !text.empty() && !std::isdigit(static_cast<unsigned char>(text[0])) && text[0] != '-') {
                bool found = false;  // an enum value by name
                for (std::int64_t v = 0; v < 256 && !found; ++v) {
                    if (lower(reader.enum_name(p.property.enum_type, v)) == lower(text)) {
                        text = std::to_string(v);
                        found = true;
                    }
                }
                if (!found) return bad("\"" + arg + "\" isn't one of its values");
            }
            if (!putNumber(at, p.type, p.size, text)) return bad("\"" + arg + "\" isn't a number");
        } else if (p.type == "StrProperty") {
            if (arg.find_first_of("\t\r\n") != std::string::npos) return bad("one line of text");
            extras.push_back("str:" + hex(static_cast<std::uint64_t>(p.offset)) + "=" + arg);
        } else if (p.type == "ObjectProperty" || p.type == "ClassProperty") {
            Address o = 0;
            if (lower(arg) != "null") {
                std::string text = arg;
                if (text.rfind("object:", 0) == 0) {
                    o = reader.object_at(static_cast<std::int32_t>(std::strtol(text.c_str() + 7, nullptr, 10)));
                } else {
                    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) text = text.substr(2);
                    char* end = nullptr;
                    o = static_cast<Address>(std::strtoull(text.c_str(), &end, 16));
                    if (*end) o = 0;
                }
                if (!o || !reader.is_object(o)) return bad("\"" + arg + "\" isn't an object (give object:N, its address, or null)");
                if (p.property.object_class && !reader.is_a(o, reader.object_name(p.property.object_class))) {
                    return bad("that object isn't a " + reader.object_name(p.property.object_class));
                }
            }
            putPointer(params, p.offset, o);
        } else if (p.type == "ArrayProperty") {
            if (arg != "" && arg != "[]" && lower(arg) != "empty") return bad("MMOD can only pass an empty list here ([])");
            // An empty TArray: all zeros, as the parameters already are.
        } else if (p.type == "StructProperty" && p.property.struct_type) {
            const auto fields = numberFields(reader, p.property.struct_type);
            if (fields.empty()) return bad("MMOD can only pass structs made of numbers (a Vector, a Rotator)");
            std::size_t at2 = 0;
            for (std::size_t i = 0; i < fields.size(); ++i) {
                const auto comma = arg.find(',', at2);
                const std::string part = arg.substr(at2, comma == std::string::npos ? std::string::npos : comma - at2);
                if (!putNumber(at + fields[i].offset, fields[i].type, fields[i].element_size, part)) {
                    return bad("give its " + std::to_string(fields.size()) + " numbers, e.g. 1,2,3");
                }
                at2 = comma == std::string::npos ? arg.size() + 1 : comma + 1;
                if (i + 1 < fields.size() && comma == std::string::npos) return bad("give its " + std::to_string(fields.size()) + " numbers");
            }
        } else {
            return bad("MMOD can't pass this type yet");
        }
    }
    return PreparedCall{f, std::move(params), std::move(extras)};
}

// The parameters after a call, from the helper's "ok <hex>" (without "ok ").
std::vector<std::uint8_t> afterCall(const std::string& reply, const std::vector<std::uint8_t>& before) {
    std::vector<std::uint8_t> after;
    const std::string bytes = reply.substr(0, reply.find(' '));
    for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
        after.push_back(static_cast<std::uint8_t>(std::strtoul(bytes.substr(i, 2).c_str(), nullptr, 16)));
    }
    if (after.size() != before.size()) after = before;
    return after;
}

}  // namespace

std::optional<std::vector<std::uint8_t>> call_function_raw(const Reader& reader, const Process& process,
                                                           HelperConnection& helper, const ProcessEventInfo& pe,
                                                           Address object, const UFunctionInfo& function,
                                                           const std::vector<std::string>& arguments, std::string* error) {
    (void)process;
    const auto prepared = prepareCall(reader, object, function, arguments, error);
    if (!prepared) return std::nullopt;
    const auto reply = call(helper, pe, prepared->f, prepared->params, prepared->extras, error);
    if (!reply) return std::nullopt;
    return afterCall(*reply, prepared->params);
}

std::optional<std::vector<std::vector<std::uint8_t>>> call_functions_together(
    const Reader& reader, HelperConnection& helper, const ProcessEventInfo& pe, const std::vector<BatchCall>& calls,
    std::string* error) {
    if (calls.empty() || calls.size() > 64) {
        *error = "A batch holds 1 to 64 calls.";
        return std::nullopt;
    }
    std::vector<PreparedCall> prepared;
    std::string request = "ue batch";
    for (const auto& c : calls) {
        auto p = prepareCall(reader, c.object, c.function, c.arguments, error);
        if (!p) return std::nullopt;
        request += "\n" + callLine(pe, p->f, p->params, p->extras);
        prepared.push_back(std::move(*p));
    }
    const auto reply = helper.request(request, error, std::chrono::seconds(10));
    if (!reply) return std::nullopt;
    std::vector<std::vector<std::uint8_t>> out;
    std::size_t at = 0;
    for (std::size_t i = 0; i < prepared.size(); ++i) {
        const auto end = reply->find('\n', at);
        const std::string line = reply->substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? reply->size() : end + 1;
        if (line.rfind("error ", 0) == 0) {
            *error = calls[i].function.name + ": " + line.substr(6) + ".";
            return std::nullopt;
        }
        if (line.rfind("ok", 0) != 0) {
            *error = "Unexpected answer from the helper.";
            return std::nullopt;
        }
        out.push_back(afterCall(line.size() > 3 ? line.substr(3) : std::string(), prepared[i].params));
    }
    return out;
}

std::optional<std::string> call_function(const Reader& reader, const Process& process, HelperConnection& helper,
                                         const ProcessEventInfo& pe, Address object, const UFunctionInfo& function,
                                         const std::vector<std::string>& arguments, std::string* error) {
    const auto after = call_function_raw(reader, process, helper, pe, object, function, arguments, error);
    if (!after) return std::nullopt;
    std::string out;
    for (const auto& p : function.params) {
        if (!p.output) continue;
        out += (out.empty() ? "" : ", ") + p.name + " = " + formatParam(reader, process, p.property, after->data() + p.offset);
    }
    return out;
}

// ---- Positions ----

namespace {

// A Vector's X, Y, Z (doubles in Unreal 5, floats in 4) at `at`, by its struct's own fields.
std::optional<Position> readVector(const Reader& reader, const Property& vector, const std::uint8_t* at) {
    if (!vector.struct_type) return std::nullopt;
    const auto fields = numberFields(reader, vector.struct_type);
    if (fields.size() != 3) return std::nullopt;
    Position out;
    double* xyz[3] = {&out.x, &out.y, &out.z};
    for (int i = 0; i < 3; ++i) {
        const auto& f = fields[static_cast<std::size_t>(i)];
        if (f.type == "DoubleProperty") {
            std::memcpy(xyz[i], at + f.offset, 8);
        } else {
            float v;
            std::memcpy(&v, at + f.offset, 4);
            *xyz[i] = v;
        }
    }
    return out;
}

}  // namespace

std::string Position::text() const {
    char t[96];
    std::snprintf(t, sizeof t, "%.17g,%.17g,%.17g", x, y, z);
    return t;
}

std::optional<Position> actor_location(const Reader& reader, const Process& process, HelperConnection& helper,
                                       const ProcessEventInfo& pe, Address actor, std::string* error) {
    const auto get = function_named(reader, process, pe, actor, "K2_GetActorLocation");
    if (!get || get->params.empty() || !get->params.back().returned) {
        *error = "This actor has no K2_GetActorLocation.";
        return std::nullopt;
    }
    const auto after = call_function_raw(reader, process, helper, pe, actor, *get, {}, error);
    if (!after) return std::nullopt;
    const auto& ret = get->params.back();
    const auto pos = readVector(reader, ret.property, after->data() + ret.offset);
    if (!pos) *error = "The location didn't come back as a Vector.";
    return pos;
}

bool set_actor_location(const Reader& reader, const Process& process, HelperConnection& helper,
                        const ProcessEventInfo& pe, Address actor, const Position& to, std::string* error) {
    const auto set = function_named(reader, process, pe, actor, "K2_SetActorLocation");
    if (!set) {
        *error = "This actor has no K2_SetActorLocation.";
        return false;
    }
    // NewLocation, bSweep = false (go straight there), bTeleport = true (no physics in between).
    std::vector<std::string> args;
    for (const auto& p : set->params) {
        if (!p.input) continue;
        if (p.type == "StructProperty") args.push_back(to.text());
        else if (p.name == "bSweep") args.push_back("false");
        else if (p.name == "bTeleport") args.push_back("true");
        else args.push_back("0");
    }
    const auto after = call_function_raw(reader, process, helper, pe, actor, *set, args, error);
    if (!after) return false;
    for (const auto& p : set->params) {
        if (!p.returned || p.type != "BoolProperty") continue;
        const std::uint8_t mask = p.property.bool_mask ? p.property.bool_mask : 0xFF;
        if (!((*after)[static_cast<std::size_t>(p.offset) + p.property.bool_byte_offset] & mask)) {
            *error = "The game didn't move it (something may be in the way, or the game holds it in place).";
            return false;
        }
    }
    return true;
}

// ---- The overhead map ----

std::vector<MapActor> actor_positions(const Reader& reader, const Process& process, std::size_t max) {
    std::vector<MapActor> out;
    const Address actorClass = reader.find_class("Actor");
    const Address sceneClass = reader.find_class("SceneComponent");
    if (!actorClass || !sceneClass) return out;
    const auto root = reader.find_property(actorClass, "RootComponent");
    const auto relative = reader.find_property(sceneClass, "RelativeLocation");
    if (!root || !relative || !relative->struct_type) return out;
    const auto fields = numberFields(reader, relative->struct_type);
    if (fields.size() != 3) return out;
    const bool doubles = fields[0].type == "DoubleProperty";
    std::unordered_map<Address, bool> isActor;  // by class
    const Address world = reader.world();
    // Whether a level belongs to the loaded world. A streamed-in level (a sublevel, a World Partition
    // cell) lives in its own package, so its outer isn't the world; ULevel::OwningWorld says.
    const Address levelClass = reader.find_class("Level");
    const auto owningWorld = levelClass ? reader.find_property(levelClass, "OwningWorld") : std::nullopt;
    std::unordered_map<Address, bool> inWorld;  // by level
    auto ofWorld = [&](Address level) {
        if (!world) return true;
        auto known = inWorld.find(level);
        if (known != inWorld.end()) return known->second;
        bool yes = reader.outer_of(level) == world;
        if (!yes && owningWorld) {
            yes = process.read<Address>(level + static_cast<Address>(owningWorld->offset)).value_or(0) == world;
        }
        return inWorld.emplace(level, yes).first->second;
    };
    const std::int32_t count = reader.object_count();
    for (std::int32_t i = 0; i < count && out.size() < max; ++i) {
        const Address object = reader.object_at(i);
        if (!object) continue;
        const Address cls = reader.class_of(object);
        auto known = isActor.find(cls);
        if (known == isActor.end()) {
            bool actor = false;
            for (Address c = cls; c && !actor; c = reader.super_of(c)) actor = c == actorClass;
            known = isActor.emplace(cls, actor).first;
        }
        if (!known->second) continue;
        // In a level of the loaded world (not a class default, not another world's).
        const Address level = reader.outer_of(object);
        if (!level || !ofWorld(level)) continue;
        const Address component = process.read<Address>(object + static_cast<Address>(root->offset)).value_or(0);
        if (!component) continue;
        const Address at = component + static_cast<Address>(relative->offset);
        MapActor a;
        if (doubles) {
            double v[3];
            if (process.read(at, v, sizeof v) != sizeof v) continue;
            a.at = {v[0], v[1], v[2]};
        } else {
            float v[3];
            if (process.read(at, v, sizeof v) != sizeof v) continue;
            a.at = {v[0], v[1], v[2]};
        }
        if (!std::isfinite(a.at.x) || !std::isfinite(a.at.y) || !std::isfinite(a.at.z)) continue;
        if (a.at.x == 0 && a.at.y == 0 && a.at.z == 0) continue;  // managers and the like: no place
        a.actor = object;
        a.name = reader.object_name(object);
        a.class_name = reader.object_name(cls);
        out.push_back(std::move(a));
    }
    return out;
}

std::optional<Position> fast_location(const Reader& reader, const Process& process, Address actor) {
    const auto root = reader.find_property(reader.class_of(actor), "RootComponent");
    if (!root) return std::nullopt;
    const Address component = process.read<Address>(actor + static_cast<Address>(root->offset)).value_or(0);
    const auto relative = component ? reader.find_property(reader.class_of(component), "RelativeLocation") : std::nullopt;
    if (!relative) return std::nullopt;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max(relative->element_size, 24)));
    if (process.read(component + static_cast<Address>(relative->offset), bytes.data(), bytes.size()) != bytes.size()) return std::nullopt;
    return readVector(reader, *relative, bytes.data());
}

std::optional<GroundTrace> find_ground_trace(const Reader& reader, const Process& process, const ProcessEventInfo& pe,
                                             std::string* error) {
    const Address kismet = reader.find_class("KismetSystemLibrary");
    auto trace = kismet ? function_named(reader, process, pe, kismet, "LineTraceSingle") : std::nullopt;
    if (!trace) {
        *error = "This game has no KismetSystemLibrary.LineTraceSingle to find the ground with.";
        return std::nullopt;
    }
    // A static function: it's called on the library's default object (found now, kept for the calls).
    if (trace->is_static && !objectNamed(reader, "Default__" + trace->owner)) {
        *error = "Can't find Default__" + trace->owner + " to trace with.";
        return std::nullopt;
    }
    return GroundTrace{kismet, std::move(*trace)};
}

std::optional<double> ground_height(const Reader& reader, const Process& process, HelperConnection& helper,
                                    const ProcessEventInfo& pe, double x, double y, double from_z, double to_z,
                                    std::string* error) {
    const auto found = find_ground_trace(reader, process, pe, error);
    if (!found) return std::nullopt;
    return ground_height(reader, process, helper, pe, *found, x, y, from_z, to_z, error);
}

std::optional<double> ground_height(const Reader& reader, const Process& process, HelperConnection& helper,
                                    const ProcessEventInfo& pe, const GroundTrace& found, double x, double y,
                                    double from_z, double to_z, std::string* error) {
    const auto hit = trace_line(reader, process, helper, pe, found, {x, y, from_z}, {x, y, to_z}, error);
    if (!hit) return std::nullopt;
    return hit->z;
}

std::optional<Position> trace_line(const Reader& reader, const Process& process, HelperConnection& helper,
                                   const ProcessEventInfo& pe, const GroundTrace& found, const Position& from,
                                   const Position& to, std::string* error) {
    const Address kismet = found.library;
    const UFunctionInfo* trace = &found.function;
    const double x = from.x, y = from.y, from_z = from.z;
    std::vector<std::string> args;
    const FunctionParam* hit = nullptr;
    const FunctionParam* ok = nullptr;
    char start[96], end[96];
    std::snprintf(start, sizeof start, "%.17g,%.17g,%.17g", x, y, from_z);
    std::snprintf(end, sizeof end, "%.17g,%.17g,%.17g", to.x, to.y, to.z);
    for (const auto& p : trace->params) {
        if (p.name == "OutHit") hit = &p;
        if (p.returned) ok = &p;
        if (!p.input) continue;
        if (p.name == "WorldContextObject") args.push_back(hex(reader.world()));
        else if (p.name == "Start") args.push_back(start);
        else if (p.name == "End") args.push_back(end);
        else if (p.name == "bIgnoreSelf") args.push_back("true");
        else if (p.type == "BoolProperty") args.push_back("false");
        else if (p.type == "ArrayProperty") args.push_back("[]");
        else if (p.type == "StructProperty") args.push_back("0,0,0,0");  // the debug colours (not drawn)
        else args.push_back("0");  // the Visibility channel, no debug drawing, no draw time
    }
    if (!hit || !ok || !hit->property.struct_type) {
        *error = "This game's LineTraceSingle takes something else.";
        return std::nullopt;
    }
    const auto after = call_function_raw(reader, process, helper, pe, kismet, *trace, args, error);
    if (!after) return std::nullopt;
    const std::uint8_t mask = ok->property.bool_mask ? ok->property.bool_mask : 0xFF;
    if (!((*after)[static_cast<std::size_t>(ok->offset) + ok->property.bool_byte_offset] & mask)) {
        *error = "Nothing solid there.";
        return std::nullopt;
    }
    const auto impact = reader.find_property(hit->property.struct_type, "ImpactPoint");
    if (!impact) {
        *error = "The hit result has no ImpactPoint.";
        return std::nullopt;
    }
    const auto at = readVector(reader, *impact, after->data() + hit->offset + impact->offset);
    if (!at) {
        *error = "The hit point can't be read.";
        return std::nullopt;
    }
    return at;
}

// ---- The overhead camera ----

namespace {

// A Vector (or Quat) struct's numbers, written at `at` with the struct's own number type.
void putNumbers(const Reader& reader, const Property& field, std::uint8_t* at, std::initializer_list<double> values) {
    if (!field.struct_type) return;
    const auto fields = numberFields(reader, field.struct_type);
    std::size_t i = 0;
    for (const double v : values) {
        if (i >= fields.size()) break;
        const auto& f = fields[i++];
        if (f.type == "DoubleProperty") {
            std::memcpy(at + f.offset, &v, 8);
        } else {
            const float x = static_cast<float>(v);
            std::memcpy(at + f.offset, &x, 4);
        }
    }
}

std::string hexBytes(const std::vector<std::uint8_t>& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out = "hex:";
    for (const auto b : bytes) {
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}

Address returnedObject(const UFunctionInfo& f, const std::vector<std::uint8_t>& after) {
    for (const auto& p : f.params) {
        if (p.returned && static_cast<std::size_t>(p.offset) + 8 <= after.size()) {
            Address a = 0;
            std::memcpy(&a, after.data() + p.offset, 8);
            return a;
        }
    }
    return 0;
}

// Calls a function with its inputs given by name (the rest: zero, false, null, empty).
// A function's arguments with its inputs given by name (the rest: zero, false, null, empty).
std::vector<std::string> namedArgs(const UFunctionInfo& f, const std::map<std::string, std::string>& given) {
    std::vector<std::string> args;
    for (const auto& p : f.params) {
        if (!p.input) continue;
        const auto it = given.find(p.name);
        if (it != given.end()) args.push_back(it->second);
        else if (p.type == "BoolProperty") args.push_back("false");
        else if (p.type == "ObjectProperty" || p.type == "ClassProperty") args.push_back("null");
        else if (p.type == "ArrayProperty") args.push_back("[]");
        else if (p.type == "StructProperty") args.push_back(hexBytes(std::vector<std::uint8_t>(static_cast<std::size_t>(p.size), 0)));
        else args.push_back("0");
    }
    return args;
}

std::optional<std::vector<std::uint8_t>> callNamed(const Reader& reader, const Process& process, HelperConnection& helper,
                                                   const ProcessEventInfo& pe, Address object, const UFunctionInfo& f,
                                                   const std::map<std::string, std::string>& given, std::string* error) {
    return call_function_raw(reader, process, helper, pe, object, f, namedArgs(f, given), error);
}

std::string rotatorDown() {
    return "-90,-90,0";  // Pitch, Yaw, Roll: straight down, with +X to the right and +Y down the picture
}

}  // namespace

namespace {

// A property of an object written in memory: a pointer, a byte, a float, or a bool (by its bit).
bool writeField(const Reader& reader, Process& process, Address object, std::string_view name, const void* value,
                std::size_t size) {
    const auto p = reader.find_property(reader.class_of(object), name);
    if (!p) return false;
    return process.write(object + static_cast<Address>(p->offset), value, size);
}

bool writeBool(const Reader& reader, Process& process, Address object, std::string_view name, bool on) {
    const auto p = reader.find_property(reader.class_of(object), name);
    if (!p) return false;
    const Address at = object + static_cast<Address>(p->offset) + p->bool_byte_offset;
    const std::uint8_t mask = p->bool_mask ? p->bool_mask : 0xFF;
    std::uint8_t byte = process.read<std::uint8_t>(at).value_or(0);
    byte = on ? static_cast<std::uint8_t>(byte | mask) : static_cast<std::uint8_t>(byte & ~mask);
    return process.write(at, byte);
}

}  // namespace

std::optional<OverheadCamera> start_overhead(const Reader& reader, Process& process, HelperConnection& helper,
                                             const ProcessEventInfo& pe, const Position& at, int width, int height,
                                             std::string* error) {
    OverheadCamera cam;
    const Address captureClass = reader.find_class("SceneCapture2D");
    const Address statics = reader.find_class("GameplayStatics");
    const Address rendering = reader.find_class("KismetRenderingLibrary");
    const auto begin = statics ? function_named(reader, process, pe, statics, "BeginDeferredActorSpawnFromClass") : std::nullopt;
    const auto finish = statics ? function_named(reader, process, pe, statics, "FinishSpawningActor") : std::nullopt;
    const auto create = rendering ? function_named(reader, process, pe, rendering, "CreateRenderTarget2D") : std::nullopt;
    const FunctionParam* transformParam = nullptr;
    if (begin) {
        for (const auto& p : begin->params) {
            if (p.name == "SpawnTransform") transformParam = &p;
        }
    }
    if (!captureClass || !begin || !finish || !create || !transformParam || !transformParam->property.struct_type) {
        *error = "This game can't have a camera put in it this way (no SceneCapture2D, spawning or render targets).";
        return std::nullopt;
    }
    // The spawn transform: no turn (Quat 0,0,0,1), at the spot, scale 1.
    std::vector<std::uint8_t> transform(static_cast<std::size_t>(transformParam->size), 0);
    const Address ts = transformParam->property.struct_type;
    const auto rotation = reader.find_property(ts, "Rotation");
    const auto translation = reader.find_property(ts, "Translation");
    const auto scale = reader.find_property(ts, "Scale3D");
    if (!rotation || !translation || !scale) {
        *error = "This game's Transform isn't one MMOD knows.";
        return std::nullopt;
    }
    putNumbers(reader, *rotation, transform.data() + rotation->offset, {0, 0, 0, 1});
    putNumbers(reader, *translation, transform.data() + translation->offset, {at.x, at.y, at.z});
    putNumbers(reader, *scale, transform.data() + scale->offset, {1, 1, 1});
    const std::string transformArg = hexBytes(transform);
    // Where its pictures go, made first: a render target of the window's size (RTF_RGBA8: 8-bit
    // colour, as the picture is already tone-mapped).
    const auto target = callNamed(reader, process, helper, pe, rendering, *create,
                                  {{"WorldContextObject", hex(reader.world())}, {"Width", std::to_string(width)},
                                   {"Height", std::to_string(height)}, {"Format", "2"}, {"ClearColor", "0,0,0,1"}},
                                  error);
    if (!target) return std::nullopt;
    cam.target = returnedObject(*create, *target);
    if (!cam.target) {
        *error = "The game didn't make a picture for the camera.";
        return std::nullopt;
    }
    const auto spawned = callNamed(reader, process, helper, pe, statics, *begin,
                                   {{"WorldContextObject", hex(reader.world())}, {"ActorClass", hex(captureClass)},
                                    {"SpawnTransform", transformArg}, {"CollisionHandlingOverride", "1"}},  // always spawn
                                   error);
    if (!spawned) return std::nullopt;
    cam.camera = returnedObject(*begin, *spawned);
    if (!cam.camera) {
        *error = "The game didn't make the camera.";
        return std::nullopt;
    }
    auto fail = [&](const std::string& why) -> std::optional<OverheadCamera> {
        std::string ignored;
        stop_overhead(reader, process, helper, pe, cam, &ignored);
        if (!why.empty()) *error = why;
        return std::nullopt;
    };
    const auto componentField = reader.find_property(reader.class_of(cam.camera), "CaptureComponent2D");
    cam.component = componentField ? process.read<Address>(cam.camera + static_cast<Address>(componentField->offset)).value_or(0) : 0;
    if (!cam.component) return fail("The camera has no CaptureComponent2D.");
    // The capture set up while the camera isn't in the world yet (its spawning is still open), so the
    // engine never sees it half done: into that target, as the player sees colours (FinalColorLDR),
    // 90° across, only when asked (not every frame: the game would draw the world twice).
    const std::uint8_t finalColor = 2;  // ESceneCaptureSource::SCS_FinalColorLDR
    const float fov = 90.0f;
    if (!writeBool(reader, process, cam.component, "bCaptureEveryFrame", false) ||
        !writeBool(reader, process, cam.component, "bCaptureOnMovement", false) ||
        !writeField(reader, process, cam.component, "TextureTarget", &cam.target, sizeof(cam.target)) ||
        !writeField(reader, process, cam.component, "CaptureSource", &finalColor, 1)) {
        return fail("The camera's capture can't be set up.");
    }
    writeField(reader, process, cam.component, "FOVAngle", &fov, sizeof(fov));
    // Keep what the engine learns between pictures (how bright the scene is: eye adaptation),
    // or each picture starts out dark.
    writeBool(reader, process, cam.component, "bAlwaysPersistRenderingState", true);
    if (!callNamed(reader, process, helper, pe, statics, *finish, {{"Actor", hex(cam.camera)}, {"SpawnTransform", transformArg}}, error)) {
        return fail("");
    }
    cam.width = width;
    cam.height = height;
    // The functions each picture needs, found once (looking them up again each time is slow).
    cam.rendering = rendering;
    cam.capture = function_named(reader, process, pe, cam.component, "CaptureScene");
    cam.save = function_named(reader, process, pe, rendering, "ExportRenderTarget");
    if (!move_overhead(reader, process, helper, pe, cam, at, error)) return fail("");
    return cam;
}

bool set_overhead_raw(const Reader& reader, Process& process, const OverheadCamera& cam, bool raw) {
    // ESceneCaptureSource: SCS_BaseColor (7), the surfaces' own colours, or SCS_FinalColorLDR (2).
    const std::uint8_t source = raw ? 7 : 2;
    return writeField(reader, process, cam.component, "CaptureSource", &source, 1);
}

bool set_overhead_exposure(const Reader& reader, Process& process, const OverheadCamera& cam, double bias) {
    // PostProcessSettings.bOverride_AutoExposureBias and AutoExposureBias, on the capture component.
    const auto settings = reader.find_property(reader.class_of(cam.component), "PostProcessSettings");
    if (!settings || !settings->struct_type) return false;
    const auto flag = reader.find_property(settings->struct_type, "bOverride_AutoExposureBias");
    const auto value = reader.find_property(settings->struct_type, "AutoExposureBias");
    if (!flag || !value) return false;
    const Address base = cam.component + static_cast<Address>(settings->offset);
    const Address flagAt = base + static_cast<Address>(flag->offset) + flag->bool_byte_offset;
    const std::uint8_t mask = flag->bool_mask ? flag->bool_mask : 0xFF;
    const std::uint8_t byte = static_cast<std::uint8_t>(process.read<std::uint8_t>(flagAt).value_or(0) | mask);
    const float v = static_cast<float>(bias);
    return process.write(flagAt, byte) && process.write(base + static_cast<Address>(value->offset), v);
}

bool overhead_draw(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   const OverheadCamera& cam, std::string* error) {
    if (!cam.capture) {
        *error = "The camera's picture can't be taken (no CaptureScene).";
        return false;
    }
    return callNamed(reader, process, helper, pe, cam.component, *cam.capture, {}, error).has_value();
}

bool overhead_save(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   const OverheadCamera& cam, const std::string& folder, const std::string& file, std::string* error) {
    if (!cam.save) {
        *error = "The camera's picture can't be saved (no ExportRenderTarget).";
        return false;
    }
    return callNamed(reader, process, helper, pe, cam.rendering, *cam.save,
                     {{"WorldContextObject", hex(reader.world())}, {"TextureRenderTarget", hex(cam.target)},
                      {"FilePath", folder}, {"Filename", file}},
                     error)
        .has_value();
}

bool capture_overhead(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      const OverheadCamera& cam, const std::string& folder, const std::string& file, std::string* error) {
    return overhead_draw(reader, process, helper, pe, cam, error) &&
           overhead_save(reader, process, helper, pe, cam, folder, file, error);
}

bool move_overhead(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   OverheadCamera& cam, const Position& at, std::string* error) {
    const auto set = function_named(reader, process, pe, cam.camera, "K2_SetActorLocationAndRotation");
    if (!set) {
        *error = "The camera can't be moved.";
        return false;
    }
    if (!callNamed(reader, process, helper, pe, cam.camera, *set,
                   {{"NewLocation", at.text()}, {"NewRotation", rotatorDown()}, {"bTeleport", "true"}}, error)) {
        return false;
    }
    cam.at = at;
    return true;
}

bool stop_overhead(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                   const OverheadCamera& cam, std::string* error) {
    bool ok = true;
    if (cam.camera && reader.is_object(cam.camera)) {
        if (const auto destroy = function_named(reader, process, pe, cam.camera, "K2_DestroyActor")) {
            ok = callNamed(reader, process, helper, pe, cam.camera, *destroy, {}, error).has_value();
        }
    }
    // The render target is left to the engine: once nothing uses it, it's collected with the rest
    // (releasing it here could pull it from under a picture still being drawn).
    return ok;
}

std::optional<Position> pick_overhead(const Reader& reader, const Process& process, HelperConnection& helper,
                                      const ProcessEventInfo& pe, const GroundTrace& trace, const OverheadCamera& cam,
                                      double u, double v, double aspect, std::string* error) {
    // The ray through that point of the picture: 90° across (tan 45° = 1), +X right, +Y down.
    const double across = (2 * u - 1);
    const double down = (2 * v - 1) / std::max(aspect, 0.1);
    const double reach = 1000000;  // 10 km
    const Position to{cam.at.x + across * reach, cam.at.y + down * reach, cam.at.z - reach};
    return trace_line(reader, process, helper, pe, trace, cam.at, to, error);
}

// ---- Fly and through walls ----

namespace {

constexpr int kMoveWalking = 1;
constexpr int kMoveFlying = 5;

// The player's CharacterMovementComponent: ACharacter's CharacterMovement, or (for a pawn that
// isn't a Character but moves like one) any of its fields holding one, a game's own kind included.
Address movementOf(const Reader& reader, const Process& process, Address pawn) {
    if (const auto p = reader.find_property(reader.class_of(pawn), "CharacterMovement")) {
        if (const Address m = process.read<Address>(pawn + static_cast<Address>(p->offset)).value_or(0)) return m;
    }
    for (const auto& p : reader.properties(reader.class_of(pawn))) {
        if (p.type != "ObjectProperty") continue;
        const Address o = process.read<Address>(pawn + static_cast<Address>(p.offset)).value_or(0);
        if (o && reader.is_object(o) && reader.is_a(o, "CharacterMovementComponent")) return o;
    }
    return 0;
}

}  // namespace

bool push_vertical(const Reader& reader, Process& process, Address pawn, double direction, std::string* error) {
    const Address movement = movementOf(reader, process, pawn);
    const Address cls = movement ? reader.class_of(movement) : 0;
    const auto velocity = cls ? reader.find_property(cls, "Velocity") : std::nullopt;
    if (!velocity || !velocity->struct_type) {
        *error = "The player isn't a Character with CharacterMovement.Velocity.";
        return false;
    }
    const auto fields = numberFields(reader, velocity->struct_type);
    if (fields.size() != 3) {
        *error = "The player's Velocity isn't a vector MMOD knows.";
        return false;
    }
    double speed = 600;  // the engine's default MaxFlySpeed
    if (const auto max = reader.find_property(cls, "MaxFlySpeed")) {
        const float v = process.read<float>(movement + static_cast<Address>(max->offset)).value_or(0);
        if (v > 1 && v < 100000) speed = v;
    }
    const double z = std::clamp(direction, -1.0, 1.0) * speed;
    const Address at = movement + static_cast<Address>(velocity->offset + fields[2].offset);
    const bool ok = fields[2].type == "DoubleProperty" ? process.write(at, z) : process.write(at, static_cast<float>(z));
    if (!ok) *error = "The player's velocity couldn't be written.";
    return ok;
}

std::optional<MoveState> move_state(const Reader& reader, const Process& process, HelperConnection& helper,
                                    const ProcessEventInfo& pe, Address pawn, std::string* error) {
    const Address movement = movementOf(reader, process, pawn);
    const auto mode = movement ? reader.find_property(reader.class_of(movement), "MovementMode") : std::nullopt;
    if (!movement || !mode) {
        *error = "The player isn't a Character with CharacterMovement (it can't fly this way).";
        return std::nullopt;
    }
    MoveState s;
    s.flying = process.read<std::uint8_t>(movement + static_cast<Address>(mode->offset)).value_or(0) == kMoveFlying;
    if (const auto get = function_named(reader, process, pe, pawn, "GetActorEnableCollision")) {
        const auto after = call_function_raw(reader, process, helper, pe, pawn, *get, {}, error);
        if (!after) return std::nullopt;
        for (const auto& p : get->params) {
            if (p.returned) {
                const std::uint8_t mask = p.property.bool_mask ? p.property.bool_mask : 0xFF;
                s.collision = ((*after)[static_cast<std::size_t>(p.offset) + p.property.bool_byte_offset] & mask) != 0;
            }
        }
    }
    return s;
}

bool set_move_state(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                    Address pawn, const MoveState& state, std::string* error) {
    const Address movement = movementOf(reader, process, pawn);
    const auto setMode = movement ? function_named(reader, process, pe, movement, "SetMovementMode") : std::nullopt;
    const auto setCollision = function_named(reader, process, pe, pawn, "SetActorEnableCollision");
    if (!setMode || !setCollision) {
        *error = "The player can't fly this way: it has no Unreal CharacterMovementComponent (the game moves it its own way).";
        return false;
    }
    // Without collision, walking would drop the player through the floor: through walls flies too.
    const bool fly = state.flying || !state.collision;
    const auto mode = reader.find_property(reader.class_of(movement), "MovementMode");
    const bool flyingNow = mode && process.read<std::uint8_t>(movement + static_cast<Address>(mode->offset)).value_or(0) == kMoveFlying;
    if (fly != flyingNow) {
        std::vector<std::string> modeArgs;
        for (const auto& p : setMode->params) {
            if (p.input) modeArgs.push_back(modeArgs.empty() ? std::to_string(fly ? kMoveFlying : kMoveWalking) : "0");
        }
        if (!call_function_raw(reader, process, helper, pe, movement, *setMode, modeArgs, error)) return false;
    }
    return call_function_raw(reader, process, helper, pe, pawn, *setCollision, {state.collision ? "true" : "false"}, error)
        .has_value();
}

std::optional<FreeCamera> start_free_camera(const Reader& reader, const Process& process, HelperConnection& helper,
                                            const ProcessEventInfo& pe, std::string* error) {
    FreeCamera cam;
    cam.pawn = reader.player_pawn();
    const auto controllerField = cam.pawn ? reader.find_property(reader.class_of(cam.pawn), "Controller") : std::nullopt;
    cam.controller = controllerField ? process.read<Address>(cam.pawn + static_cast<Address>(controllerField->offset)).value_or(0) : 0;
    if (!cam.pawn || !cam.controller) {
        *error = "There's no player right now (is a level loaded?).";
        return std::nullopt;
    }
    const auto here = actor_location(reader, process, helper, pe, cam.pawn, error);
    if (!here) return std::nullopt;
    const Address cameraClass = reader.find_class("CameraActor");
    const Address statics = reader.find_class("GameplayStatics");
    const auto begin = statics ? function_named(reader, process, pe, statics, "BeginDeferredActorSpawnFromClass") : std::nullopt;
    const auto finish = statics ? function_named(reader, process, pe, statics, "FinishSpawningActor") : std::nullopt;
    const auto view = function_named(reader, process, pe, cam.controller, "SetViewTargetWithBlend");
    const FunctionParam* transformParam = nullptr;
    if (begin) {
        for (const auto& p : begin->params) {
            if (p.name == "SpawnTransform") transformParam = &p;
        }
    }
    if (!cameraClass || !begin || !finish || !view || !transformParam || !transformParam->property.struct_type) {
        *error = "This game can't have a camera put in it this way (no CameraActor, spawning or SetViewTargetWithBlend).";
        return std::nullopt;
    }
    std::vector<std::uint8_t> transform(static_cast<std::size_t>(transformParam->size), 0);
    const Address ts = transformParam->property.struct_type;
    const auto rotation = reader.find_property(ts, "Rotation");
    const auto translation = reader.find_property(ts, "Translation");
    const auto scale = reader.find_property(ts, "Scale3D");
    if (!rotation || !translation || !scale) {
        *error = "This game's Transform isn't one MMOD knows.";
        return std::nullopt;
    }
    cam.at = {here->x, here->y, here->z + 60};  // about eye height
    putNumbers(reader, *rotation, transform.data() + rotation->offset, {0, 0, 0, 1});
    putNumbers(reader, *translation, transform.data() + translation->offset, {cam.at.x, cam.at.y, cam.at.z});
    putNumbers(reader, *scale, transform.data() + scale->offset, {1, 1, 1});
    const std::string transformArg = hexBytes(transform);
    const auto spawned = callNamed(reader, process, helper, pe, statics, *begin,
                                   {{"WorldContextObject", hex(reader.world())}, {"ActorClass", hex(cameraClass)},
                                    {"SpawnTransform", transformArg}, {"CollisionHandlingOverride", "1"}},
                                   error);
    if (!spawned) return std::nullopt;
    cam.camera = returnedObject(*begin, *spawned);
    if (!cam.camera) {
        *error = "The game didn't make the camera.";
        return std::nullopt;
    }
    auto fail = [&](const std::string& why) -> std::optional<FreeCamera> {
        std::string ignored;
        stop_free_camera(reader, process, helper, pe, cam, &ignored);
        if (!why.empty()) *error = why;
        return std::nullopt;
    };
    if (!callNamed(reader, process, helper, pe, statics, *finish, {{"Actor", hex(cam.camera)}, {"SpawnTransform", transformArg}}, error)) {
        return fail("");
    }
    // The player holds still meanwhile (its movement set to None), if it moves the standard way.
    cam.movement = movementOf(reader, process, cam.pawn);
    if (cam.movement) {
        const auto mode = reader.find_property(reader.class_of(cam.movement), "MovementMode");
        const auto setMode = function_named(reader, process, pe, cam.movement, "SetMovementMode");
        if (mode && setMode) {
            cam.movement_mode = process.read<std::uint8_t>(cam.movement + static_cast<Address>(mode->offset)).value_or(kMoveWalking);
            callNamed(reader, process, helper, pe, cam.movement, *setMode, {{"NewMovementMode", "0"}}, error);  // MOVE_None
        }
    }
    const auto rot = view_rotation(reader, process, cam).value_or(Position{0, 0, 0});
    if (!move_free_camera(reader, process, helper, pe, cam, cam.at, rot, error) ||
        !callNamed(reader, process, helper, pe, cam.controller, *view, {{"NewViewTarget", hex(cam.camera)}}, error)) {
        return fail("");
    }
    return cam;
}

std::optional<Position> view_rotation(const Reader& reader, const Process& process, const FreeCamera& cam) {
    const auto field = reader.find_property(reader.class_of(cam.controller), "ControlRotation");
    if (!field || !field->struct_type) return std::nullopt;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max(field->element_size, 24)));
    if (process.read(cam.controller + static_cast<Address>(field->offset), bytes.data(), bytes.size()) != bytes.size()) {
        return std::nullopt;
    }
    return readVector(reader, *field, bytes.data());  // Pitch, Yaw, Roll
}

bool move_free_camera(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      FreeCamera& cam, const Position& at, const Position& rotation, std::string* error) {
    const auto set = function_named(reader, process, pe, cam.camera, "K2_SetActorLocationAndRotation");
    if (!set) {
        *error = "The camera can't be moved.";
        return false;
    }
    if (!callNamed(reader, process, helper, pe, cam.camera, *set,
                   {{"NewLocation", at.text()}, {"NewRotation", rotation.text()}, {"bTeleport", "true"}}, error)) {
        return false;
    }
    cam.at = at;
    return true;
}

std::vector<std::string> spawnable_classes(const Reader& reader, std::string_view text, std::size_t max) {
    std::vector<std::string> out;
    std::string wanted(text);
    std::transform(wanted.begin(), wanted.end(), wanted.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const Address actor = reader.find_class("Actor");
    if (!actor) return out;
    const std::int32_t count = reader.object_count();
    for (std::int32_t i = 0; i < count && out.size() < max; ++i) {
        const Address object = reader.object_at(i);
        if (!object) continue;
        const std::string c = reader.class_name(object);
        if (c != "Class" && !c.ends_with("GeneratedClass")) continue;
        std::string name = reader.object_name(object);
        if (name.starts_with("SKEL_") || name.starts_with("REINST_") || name.starts_with("Default__")) continue;
        std::string lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (!wanted.empty() && lower.find(wanted) == std::string::npos) continue;
        bool isActor = false;
        for (Address s = object; s && !isActor; s = reader.super_of(s)) isActor = s == actor;
        if (!isActor || object == actor) continue;
        out.push_back(std::move(name));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::optional<Address> spawn_actor(const Reader& reader, const Process& process, HelperConnection& helper,
                                   const ProcessEventInfo& pe, std::string_view class_name, const Position& at, double yaw,
                                   std::string* error) {
    // A path ("/Game/Items/BP_Torch.BP_Torch_C") is loaded first if it isn't loaded yet.
    if (class_name.starts_with("/")) {
        const auto loaded = load_class(reader, process, helper, pe, class_name, error);
        if (!loaded) return std::nullopt;
        return spawn_actor_class(reader, process, helper, pe, *loaded, at, yaw, error);
    }
    const Address actorClass = reader.find_class(class_name);
    if (!actorClass) {
        *error = "There's no loaded class called " + std::string(class_name) +
                 " (give its path, e.g. /Game/Items/BP_Torch.BP_Torch_C, to load it first).";
        return std::nullopt;
    }
    return spawn_actor_class(reader, process, helper, pe, actorClass, at, yaw, error);
}

std::optional<Address> spawn_actor_class(const Reader& reader, const Process& process, HelperConnection& helper,
                                         const ProcessEventInfo& pe, Address actorClass, const Position& at, double yaw,
                                         std::string* error) {
    const Address actor = reader.find_class("Actor");
    bool isActor = false;
    for (Address s = actorClass; s && !isActor; s = reader.super_of(s)) isActor = s == actor;
    if (!isActor) {
        *error = reader.object_name(actorClass) + " isn't something that can be placed in the world (not an Actor).";
        return std::nullopt;
    }
    const Address statics = reader.find_class("GameplayStatics");
    const auto begin = statics ? function_named(reader, process, pe, statics, "BeginDeferredActorSpawnFromClass") : std::nullopt;
    const auto finish = statics ? function_named(reader, process, pe, statics, "FinishSpawningActor") : std::nullopt;
    const FunctionParam* transformParam = nullptr;
    if (begin) {
        for (const auto& p : begin->params) {
            if (p.name == "SpawnTransform") transformParam = &p;
        }
    }
    if (!begin || !finish || !transformParam || !transformParam->property.struct_type) {
        *error = "This game can't have things put in it this way (no BeginDeferredActorSpawnFromClass).";
        return std::nullopt;
    }
    const Address ts = transformParam->property.struct_type;
    const auto rotation = reader.find_property(ts, "Rotation");
    const auto translation = reader.find_property(ts, "Translation");
    const auto scale = reader.find_property(ts, "Scale3D");
    if (!rotation || !translation || !scale) {
        *error = "This game's Transform isn't one MMOD knows.";
        return std::nullopt;
    }
    // The yaw as a quaternion: turned about Z (up).
    const double half = yaw * 3.14159265358979323846 / 360.0;
    std::vector<std::uint8_t> transform(static_cast<std::size_t>(transformParam->size), 0);
    putNumbers(reader, *rotation, transform.data() + rotation->offset, {0, 0, std::sin(half), std::cos(half)});
    putNumbers(reader, *translation, transform.data() + translation->offset, {at.x, at.y, at.z});
    putNumbers(reader, *scale, transform.data() + scale->offset, {1, 1, 1});
    const std::string transformArg = hexBytes(transform);
    // CollisionHandlingOverride 2: moved out of the way of what's there, but always placed.
    const auto spawned = callNamed(reader, process, helper, pe, statics, *begin,
                                   {{"WorldContextObject", hex(reader.world())}, {"ActorClass", hex(actorClass)},
                                    {"SpawnTransform", transformArg}, {"CollisionHandlingOverride", "2"}},
                                   error);
    if (!spawned) return std::nullopt;
    const Address made = returnedObject(*begin, *spawned);
    if (!made) {
        *error = "The game didn't make it (the class may be abstract, or one that can't be placed on its own).";
        return std::nullopt;
    }
    if (!callNamed(reader, process, helper, pe, statics, *finish, {{"Actor", hex(made)}, {"SpawnTransform", transformArg}}, error)) {
        std::string ignored;
        remove_actor(reader, process, helper, pe, made, &ignored);
        return std::nullopt;
    }
    if (!reader.is_object(made)) {
        *error = "The game made it and took it out again straight away (its own setup removed it).";
        return std::nullopt;
    }
    return made;
}

std::vector<std::string> registry_classes(const Reader& reader, const Process& process, HelperConnection& helper,
                                          const ProcessEventInfo& pe, std::string* error) {
    std::vector<std::string> out;
    // The engine's asset registry (UAssetRegistryImpl) knows every asset of the game, loaded or not.
    // AssetRegistryHelpers.GetAssetRegistry() gives it (in Unreal 5 it's the class's default object).
    Address registry = 0;
    if (const Address helpers = reader.find_class("AssetRegistryHelpers")) {
        if (const auto get = function_named(reader, process, pe, helpers, "GetAssetRegistry")) {
            if (const auto got = call_function_raw(reader, process, helper, pe, helpers, *get, {}, error)) registry = returnedObject(*get, *got);
        }
    }
    if (!registry) {
        const auto registries = reader.instances_of("AssetRegistryImpl", 1);
        if (!registries.empty()) registry = registries.front().address;
    }
    const Address iface = reader.find_class("AssetRegistry");
    const auto all = iface ? function_named(reader, process, pe, iface, "GetAllAssets") : std::nullopt;
    if (!registry || !reader.is_object(registry) || !all) {
        *error = "This game's asset list can't be read (no AssetRegistry).";
        return out;
    }
    const FunctionParam* list = nullptr;
    for (const auto& p : all->params) {
        if (p.type == "ArrayProperty" && p.output) list = &p;
    }
    if (!list) {
        *error = "This game's GetAllAssets isn't one MMOD knows.";
        return out;
    }
    const auto after = callNamed(reader, process, helper, pe, registry, *all, {{"bIncludeOnlyOnDiskAssets", "false"}}, error);
    if (!after) return out;
    // TArray<FAssetData>: its data, count; each entry's names by FAssetData's own fields.
    Address data = 0;
    std::int32_t count = 0;
    std::memcpy(&data, after->data() + list->offset, 8);
    std::memcpy(&count, after->data() + list->offset + 8, 4);
    const Property inner = list->property.inner && reader.looks_like_property(list->property.inner) ? reader.read_property(list->property.inner)
                                                                                                     : Property{};
    const Address assetData = inner.struct_type;
    const std::int32_t stride = assetData ? reader.struct_size(assetData) : 0;
    const auto packageName = assetData ? reader.find_property(assetData, "PackageName") : std::nullopt;
    const auto assetName = assetData ? reader.find_property(assetData, "AssetName") : std::nullopt;
    auto classPath = assetData ? reader.find_property(assetData, "AssetClassPath") : std::nullopt;  // Unreal 5.1 on
    const auto className = assetData ? reader.find_property(assetData, "AssetClass") : std::nullopt;  // before
    if (!data || count <= 0 || count > 5'000'000 || stride <= 0 || !packageName || !assetName || (!classPath && !className)) {
        *error = "The game's asset list didn't come back in a form MMOD knows.";
        return out;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(count) * static_cast<std::size_t>(stride));
    if (process.read(data, bytes.data(), bytes.size()) != bytes.size()) {
        *error = "The game's asset list couldn't be read.";
        return out;
    }
    auto nameAt = [&](const std::uint8_t* at) {
        std::uint32_t index = 0, number = 0;
        std::memcpy(&index, at, 4);
        std::memcpy(&number, at + 4, 4);
        return reader.name(index, number);
    };
    // FTopLevelAssetPath {PackageName, AssetName}: the class's own name is the second.
    const std::int32_t classAt = classPath ? classPath->offset + 8 : className->offset;
    for (std::int32_t i = 0; i < count; ++i) {
        const std::uint8_t* e = bytes.data() + static_cast<std::size_t>(i) * static_cast<std::size_t>(stride);
        const std::string c = nameAt(e + classAt);
        if (c != "BlueprintGeneratedClass" && c != "Blueprint") continue;
        const std::string package = nameAt(e + packageName->offset);
        std::string asset = nameAt(e + assetName->offset);
        if (package.empty() || asset.empty()) continue;
        if (!asset.ends_with("_C")) asset += "_C";
        out.push_back(package + "." + asset);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    if (out.empty()) *error = "The game's asset list has no Blueprint classes.";
    return out;
}

std::optional<Address> load_class(const Reader& reader, const Process& process, HelperConnection& helper,
                                  const ProcessEventInfo& pe, std::string_view path, std::string* error) {
    // "/Game/Items/BP_Torch.BP_Torch_C": loaded already?
    const auto dot = path.rfind('.');
    if (dot != std::string_view::npos) {
        if (const Address loaded = reader.find_class(path.substr(dot + 1))) return loaded;
    }
    // KismetSystemLibrary: MakeSoftClassPath(path) -> a soft class reference -> LoadClassAsset_Blocking.
    const Address kismet = reader.find_class("KismetSystemLibrary");
    const auto make = kismet ? function_named(reader, process, pe, kismet, "MakeSoftClassPath") : std::nullopt;
    const auto load = kismet ? function_named(reader, process, pe, kismet, "LoadClassAsset_Blocking") : std::nullopt;
    if (!make || !load || make->params.empty() || load->params.empty()) {
        *error = "This game can't load classes this way (no LoadClassAsset_Blocking).";
        return std::nullopt;
    }
    const auto made = call_function_raw(reader, process, helper, pe, kismet, *make, {std::string(path)}, error);
    if (!made) return std::nullopt;
    const FunctionParam* madeValue = nullptr;
    for (const auto& p : make->params) {
        if (p.returned) madeValue = &p;
    }
    const FunctionParam* asked = nullptr;
    for (const auto& p : load->params) {
        if (p.input) asked = &p;
    }
    if (!madeValue || !asked || asked->size < madeValue->size) {
        *error = "This game's class loading isn't one MMOD knows.";
        return std::nullopt;
    }
    std::vector<std::uint8_t> soft;
    if (const auto conv = function_named(reader, process, pe, kismet, "Conv_SoftClassPathToSoftClassRef")) {
        const auto converted = call_function_raw(reader, process, helper, pe, kismet, *conv,
                                                 {hexBytes(std::vector<std::uint8_t>(made->begin() + madeValue->offset,
                                                                                     made->begin() + madeValue->offset + madeValue->size))},
                                                 error);
        if (!converted) return std::nullopt;
        for (const auto& p : conv->params) {
            if (p.returned && p.size == asked->size) soft.assign(converted->begin() + p.offset, converted->begin() + p.offset + p.size);
        }
    }
    if (soft.empty()) {
        // A soft reference is {weak pointer (none yet), ..., the path}: the path last.
        soft.assign(static_cast<std::size_t>(asked->size), 0);
        std::memcpy(soft.data() + asked->size - madeValue->size, made->data() + madeValue->offset, static_cast<std::size_t>(madeValue->size));
    }
    std::vector<std::string> args;
    for (const auto& p : load->params) {
        if (p.input) args.push_back(&p == asked ? hexBytes(soft) : "0");
    }
    const auto loaded = call_function_raw(reader, process, helper, pe, kismet, *load, args, error);
    if (!loaded) return std::nullopt;
    const Address cls = returnedObject(*load, *loaded);
    if (!cls || !reader.is_object(cls)) {
        *error = "The game couldn't load " + std::string(path) + ".";
        return std::nullopt;
    }
    return cls;
}

std::optional<Address> spawn_actor_class(const Reader& reader, const Process& process, HelperConnection& helper,
                                         const ProcessEventInfo& pe, Address actorClass, const Position& at, double yaw,
                                         std::string* error);

bool remove_actor(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                  Address actor, std::string* error) {
    if (!actor || !reader.is_object(actor)) return true;  // gone already
    const auto destroy = function_named(reader, process, pe, actor, "K2_DestroyActor");
    if (!destroy) {
        *error = "It can't be taken out (no K2_DestroyActor).";
        return false;
    }
    return callNamed(reader, process, helper, pe, actor, *destroy, {}, error).has_value();
}

std::optional<std::pair<Position, double>> in_front_of_player(const Reader& reader, const Process& process,
                                                              HelperConnection& helper, const ProcessEventInfo& pe,
                                                              double distance, std::string* error) {
    const Address pawn = reader.player_pawn();
    if (!pawn) {
        *error = "There's no player right now (is a level loaded?).";
        return std::nullopt;
    }
    const auto here = actor_location(reader, process, helper, pe, pawn, error);
    if (!here) return std::nullopt;
    double yaw = 0, pitch = 0;
    const auto controllerField = reader.find_property(reader.class_of(pawn), "Controller");
    const Address controller = controllerField ? process.read<Address>(pawn + static_cast<Address>(controllerField->offset)).value_or(0) : 0;
    if (controller) {
        FreeCamera probe;
        probe.controller = controller;
        if (const auto look = view_rotation(reader, process, probe)) {
            pitch = look->x;
            yaw = look->y;
        }
    }
    constexpr double kDegrees = 3.14159265358979323846 / 180.0;
    const double r = yaw * kDegrees;
    const double flatX = std::cos(r), flatY = std::sin(r);
    Position at{here->x + flatX * distance, here->y + flatY * distance, here->z};
    // Where the player looks, as a crosshair would: along the view (pitch included) from eye height,
    // up to `distance` away, stopping just short of anything solid; then down onto the floor there.
    // Straight ahead along the floor instead would put close things below the bottom of the screen.
    // (Without the engine's line trace: straight ahead at the player's height.)
    std::string ignored;
    if (const auto trace = find_ground_trace(reader, process, pe, &ignored)) {
        double eyeHeight = 60;
        if (const auto eyeField = reader.find_property(reader.class_of(pawn), "BaseEyeHeight");
            eyeField && eyeField->type == "FloatProperty") {
            if (const auto h = process.read<float>(pawn + static_cast<Address>(eyeField->offset)); h && *h > 0 && *h < 1000) eyeHeight = *h;
        }
        const Position eye{here->x, here->y, here->z + eyeHeight};
        const double p = pitch * kDegrees;
        const Position end{eye.x + std::cos(p) * flatX * distance, eye.y + std::cos(p) * flatY * distance, eye.z + std::sin(p) * distance};
        Position aim = end;
        double back = 0;
        if (const auto hit = trace_line(reader, process, helper, pe, *trace, eye, end, &ignored)) {
            aim = *hit;
            // A wall or a thing (not the floor looked at): 60 cm back towards the player, so it
            // isn't inside it.
            if (hit->z > here->z - 50) back = 60;
        }
        // At least 1 m out in front.
        const double reach = std::max(100.0, (aim.x - eye.x) * flatX + (aim.y - eye.y) * flatY - back);
        at = {here->x + flatX * reach, here->y + flatY * reach, here->z};
        // Down from no higher than the player's middle (looking at a ceiling mustn't put it on the roof).
        const double top = std::min(here->z, aim.z) + 50;
        if (const auto floor = ground_height(reader, process, helper, pe, *trace, at.x, at.y, top, here->z - 2000, &ignored)) {
            at.z = *floor;
        }
    }
    return std::make_pair(at, yaw);
}

namespace {

// The free camera's CameraComponent (CameraActor.CameraComponent).
Address cameraComponent(const Reader& reader, const Process& process, const FreeCamera& cam) {
    if (!cam.camera || !reader.is_object(cam.camera)) return 0;
    const auto field = reader.find_property(reader.class_of(cam.camera), "CameraComponent");
    if (!field) return 0;
    const Address component = process.read<Address>(cam.camera + static_cast<Address>(field->offset)).value_or(0);
    return reader.is_object(component) ? component : 0;
}

// Sets (or clears) a PostProcessSettings bOverride_ flag and, when set, writes its float value.
bool writeOverride(const Reader& reader, Process& process, Address settings, Address settingsType, const char* name,
                   bool on, double value) {
    const auto flag = reader.find_property(settingsType, std::string("bOverride_") + name);
    const auto field = reader.find_property(settingsType, name);
    if (!flag || !field) return false;
    const Address flagAt = settings + static_cast<Address>(flag->offset) + flag->bool_byte_offset;
    const std::uint8_t mask = flag->bool_mask ? flag->bool_mask : 0xFF;
    const std::uint8_t old = process.read<std::uint8_t>(flagAt).value_or(0);
    const std::uint8_t byte = static_cast<std::uint8_t>(on ? (old | mask) : (old & ~mask));
    if (!process.write(flagAt, byte)) return false;
    if (!on) return true;
    const Address at = settings + static_cast<Address>(field->offset);
    if (field->type == "DoubleProperty") return process.write(at, value);
    return process.write(at, static_cast<float>(value));
}

}  // namespace

std::optional<double> free_camera_fov(const Reader& reader, const Process& process, const FreeCamera& cam) {
    const Address component = cameraComponent(reader, process, cam);
    const auto fov = component ? reader.find_property(reader.class_of(component), "FieldOfView") : std::nullopt;
    if (!fov) return std::nullopt;
    const Address at = component + static_cast<Address>(fov->offset);
    if (fov->type == "DoubleProperty") return process.read<double>(at);
    if (const auto v = process.read<float>(at)) return *v;
    return std::nullopt;
}

bool set_free_camera_lens(const Reader& reader, Process& process, const FreeCamera& cam, double fov, double focus,
                          double fstop, std::string* error) {
    const Address component = cameraComponent(reader, process, cam);
    if (!component) {
        *error = "The free camera isn't there any more.";
        return false;
    }
    const Address type = reader.class_of(component);
    const auto fovField = reader.find_property(type, "FieldOfView");
    if (!fovField) {
        *error = "This game's camera has no field of view MMOD can change.";
        return false;
    }
    const Address fovAt = component + static_cast<Address>(fovField->offset);
    const double clamped = std::clamp(fov, 5.0, 170.0);
    const bool fovOk = fovField->type == "DoubleProperty" ? process.write(fovAt, clamped)
                                                          : process.write(fovAt, static_cast<float>(clamped));
    if (!fovOk) {
        *error = "MMOD couldn't change the camera's field of view.";
        return false;
    }
    const auto settings = reader.find_property(type, "PostProcessSettings");
    if (!settings || !settings->struct_type) {
        if (focus > 0) {
            *error = "This game's camera has no depth of field settings.";
            return false;
        }
        return true;
    }
    const Address base = component + static_cast<Address>(settings->offset);
    const bool on = focus > 0;
    const bool dof = writeOverride(reader, process, base, settings->struct_type, "DepthOfFieldFocalDistance", on, focus) &&
                     writeOverride(reader, process, base, settings->struct_type, "DepthOfFieldFstop", on, std::clamp(fstop, 0.7, 32.0));
    if (on) {
        // The camera's own settings count fully (its PostProcessBlendWeight, normally 1 already).
        if (const auto weight = reader.find_property(type, "PostProcessBlendWeight")) {
            process.write(component + static_cast<Address>(weight->offset), 1.0f);
        }
    }
    if (!dof && on) {
        *error = "This game's camera has no depth of field settings MMOD knows.";
        return false;
    }
    return true;
}

namespace {

std::optional<Position> actorRotation(const Reader& reader, const Process& process, HelperConnection& helper,
                                      const ProcessEventInfo& pe, Address actor, std::string* error) {
    const auto get = function_named(reader, process, pe, actor, "K2_GetActorRotation");
    if (!get || get->params.empty() || !get->params.back().returned) {
        *error = "This actor has no K2_GetActorRotation.";
        return std::nullopt;
    }
    const auto after = call_function_raw(reader, process, helper, pe, actor, *get, {}, error);
    if (!after) return std::nullopt;
    const auto& ret = get->params.back();
    return readVector(reader, ret.property, after->data() + ret.offset);  // Pitch, Yaw, Roll
}

bool setActorRotation(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      Address actor, const Position& rotation, std::string* error) {
    const auto set = function_named(reader, process, pe, actor, "K2_SetActorRotation");
    if (!set) {
        *error = "This light can't be turned (no K2_SetActorRotation).";
        return false;
    }
    std::vector<std::string> args;
    for (const auto& p : set->params) {
        if (!p.input) continue;
        if (p.type == "StructProperty") args.push_back(rotation.text());
        else if (p.name == "bTeleportPhysics") args.push_back("true");
        else args.push_back("0");
    }
    return call_function(reader, process, helper, pe, actor, *set, args, error).has_value();
}

}  // namespace

std::vector<SunLight> find_suns(const Reader& reader, const Process& process, HelperConnection& helper,
                                const ProcessEventInfo& pe, std::string* error) {
    std::vector<SunLight> suns;
    for (const auto& light : reader.instances_of("DirectionalLight", 16)) {
        // Only lights that can move (the light component's Mobility: 2 = Movable); static ones
        // are baked into the level's lighting.
        const auto componentField = reader.find_property(reader.class_of(light.address), "LightComponent");
        Address component = 0;
        if (componentField) component = process.read<Address>(light.address + static_cast<Address>(componentField->offset)).value_or(0);
        if (component && reader.is_object(component)) {
            if (const auto mobility = reader.find_property(reader.class_of(component), "Mobility")) {
                if (process.read<std::uint8_t>(component + static_cast<Address>(mobility->offset)).value_or(0) != 2) continue;
            }
        }
        std::string why;
        const auto rotation = actorRotation(reader, process, helper, pe, light.address, &why);
        if (!rotation) continue;
        suns.push_back({light.address, *rotation});
    }
    if (suns.empty()) *error = "This level has no sun MMOD can move (no directional light that can move).";
    return suns;
}

bool set_suns(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
              const std::vector<SunLight>& suns, double height, double direction, std::string* error) {
    bool ok = !suns.empty();
    for (const auto& sun : suns) {
        if (!reader.is_object(sun.actor)) continue;
        // A light shines along its forward direction: pitched down by the sun's height.
        const Position rotation{-std::clamp(height, -90.0, 90.0), std::fmod(direction, 360.0), sun.rotation.z};
        ok = setActorRotation(reader, process, helper, pe, sun.actor, rotation, error) && ok;
    }
    return ok;
}

int suns_held(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
              const std::vector<SunLight>& suns, double height, double direction) {
    int held = 0;
    for (const auto& sun : suns) {
        if (!reader.is_object(sun.actor)) continue;
        std::string why;
        const auto now = actorRotation(reader, process, helper, pe, sun.actor, &why);
        if (!now) continue;
        const double pitch = -std::clamp(height, -90.0, 90.0);
        const double yawOff = std::abs(std::remainder(now->y - direction, 360.0));
        if (std::abs(now->x - pitch) < 3 && (yawOff < 3 || std::abs(pitch) > 87)) ++held;
    }
    return held;
}

bool restore_suns(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                  const std::vector<SunLight>& suns, std::string* error) {
    bool ok = true;
    for (const auto& sun : suns) {
        if (reader.is_object(sun.actor)) ok = setActorRotation(reader, process, helper, pe, sun.actor, sun.rotation, error) && ok;
    }
    return ok;
}

bool stop_free_camera(const Reader& reader, const Process& process, HelperConnection& helper, const ProcessEventInfo& pe,
                      const FreeCamera& cam, std::string* error) {
    bool ok = true;
    if (cam.controller && reader.is_object(cam.controller)) {
        if (const auto view = function_named(reader, process, pe, cam.controller, "SetViewTargetWithBlend")) {
            const Address pawn = reader.player_pawn() ? reader.player_pawn() : cam.pawn;
            ok = callNamed(reader, process, helper, pe, cam.controller, *view, {{"NewViewTarget", hex(pawn)}}, error).has_value();
        }
    }
    if (cam.movement && cam.movement_mode >= 0 && reader.is_object(cam.movement)) {
        if (const auto setMode = function_named(reader, process, pe, cam.movement, "SetMovementMode")) {
            std::string ignored;
            callNamed(reader, process, helper, pe, cam.movement, *setMode, {{"NewMovementMode", std::to_string(cam.movement_mode)}}, &ignored);
        }
    }
    if (cam.camera && reader.is_object(cam.camera)) {
        if (const auto destroy = function_named(reader, process, pe, cam.camera, "K2_DestroyActor")) {
            std::string ignored;
            callNamed(reader, process, helper, pe, cam.camera, *destroy, {}, &ignored);
        }
    }
    return ok;
}

std::optional<std::string> unlock_console(const Reader& reader, const Process& process, HelperConnection& helper,
                                          const ProcessEventInfo& pe, std::string* error) {
    const ConsoleState before = console_state(reader, process);
    auto keysText = [](const ConsoleState& s) {
        if (s.keys.empty()) return std::string(" No key is set to open it, so use MMOD's Console box to run commands.");
        std::string t;
        for (std::size_t i = 0; i < s.keys.size(); ++i) t += (i ? " or " : "") + s.keys[i];
        return " Press " + t + " in the game to open it.";
    };
    if (!before.engine || !before.viewport) {
        *error = "Can't find the game's engine and viewport (is a level loaded?).";
        return std::nullopt;
    }
    if (before.console) return "The game already has its console." + keysText(before);

    Address consoleClass = 0;
    if (const auto p = reader.find_property(reader.class_of(before.engine), "ConsoleClass")) {
        consoleClass = process.read<Address>(before.engine + static_cast<Address>(p->offset)).value_or(0);
    }
    if (!consoleClass) consoleClass = reader.find_class("Console");
    if (!consoleClass || !reader.is_a(consoleClass, "Class")) {
        *error = "Can't find the engine's Console class.";
        return std::nullopt;
    }
    const auto f = functionNamed(reader, process, pe, "GameplayStatics", "SpawnObject", error);
    if (!f) return std::nullopt;
    const Property* objectClass = param(*f, "ObjectClass");
    const Property* outer = param(*f, "Outer");
    if (!objectClass || !outer || f->return_offset < 0) {
        *error = "This game's SpawnObject takes something else, so MMOD won't call it.";
        return std::nullopt;
    }
    const auto slot = reader.find_property(reader.class_of(before.viewport), "ViewportConsole");
    if (!slot) {
        *error = "The game's viewport has no console slot.";
        return std::nullopt;
    }
    std::vector<std::uint8_t> params(static_cast<std::size_t>(f->parms_size), 0);
    putPointer(params, objectClass->offset, consoleClass);
    putPointer(params, outer->offset, before.viewport);
    // Stored on the game thread right after it's made, and only if the slot is still empty.
    const auto reply = call(helper, pe, *f, params,
                            {"assign:" + hex(before.viewport + static_cast<Address>(slot->offset)) + "=" +
                             hex(static_cast<std::uint64_t>(f->return_offset))},
                            error);
    if (!reply) return std::nullopt;
    const ConsoleState after = console_state(reader, process);
    if (!after.console || !reader.is_a(after.console, "Console")) {
        *error = "The game didn't make a console.";
        return std::nullopt;
    }
    return "Made the game's console." + keysText(after);
}

}  // namespace mmod::unreal
