#include "mmod/core/unreal_call.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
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
Address objectNamed(const Reader& reader, const std::string& name) {
    for (const auto& o : reader.find_objects(name, 20, true)) {
        if (o.name == name) return o.address;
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
std::optional<std::string> call(HelperConnection& helper, const ProcessEventInfo& pe, const Function& f,
                                const std::vector<std::uint8_t>& params, const std::vector<std::string>& extras,
                                std::string* error) {
    std::string request = "ue call\t" + hex(static_cast<std::uint64_t>(pe.slot)) + "\t" + hex(f.self) + "\t" + hex(f.function) +
                          "\t" + toHex(params);
    for (const auto& e : extras) request += "\t" + e;
    const auto reply = helper.request(request, error, std::chrono::seconds(10));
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
    std::string first = lower(command);
    first.erase(0, first.find_first_not_of(" \t"));
    first = first.substr(0, first.find_first_of(" \t"));
    static const char* const online[] = {"open", "travel", "servertravel", "clienttravel", "connect", "reconnect"};
    for (const char* c : online) {
        if (first == c) {
            if (why) {
                *why = "MMOD doesn't run \"" + first + "\": it can take the game to a server, and MMOD is for single-player "
                       "and offline games.";
            }
            return true;
        }
    }
    if (first.empty()) {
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
