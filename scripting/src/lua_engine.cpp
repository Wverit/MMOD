#include "mmod/scripting/lua_engine.hpp"
#include "mmod/scripting/gamepad.hpp"

#include <cstdio>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <thread>
#include <type_traits>

// Lua is compiled as C++ (see scripting/CMakeLists.txt), so its headers are included as they are,
// without extern "C", and lua_error() throws a C++ exception.
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <mmod/core/assembler.hpp>
#include <mmod/core/disasm.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/core/pe.hpp>
#include <mmod/core/xref.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/unreal_path.hpp>
#include <mmod/core/value.hpp>

namespace mmod::scripting {

// ---- LuaHost defaults ---------------------------------------------------------------------

void LuaHost::print(const std::string&, const std::string&) {}

std::optional<Address> LuaHost::resolve(const std::string& text, std::string* error) {
    if (error) *error = "'" + text + "' isn't an address.";
    return std::nullopt;
}

bool LuaHost::addAddress(const std::string&, const std::string&, const std::string&, std::string* error) {
    if (error) *error = "The address list isn't available here.";
    return false;
}

bool LuaHost::setAddressValue(int, const std::string&, std::string* error) {
    if (error) *error = "The address list isn't available here.";
    return false;
}

bool LuaHost::setClockSpeed(double, std::string* error) {
    if (error) *error = "The speedhack isn't available here.";
    return false;
}

std::optional<std::string> LuaHost::csharpSource(const std::string&, const std::string&, std::string* error) {
    if (error) *error = "C# source isn't available here.";
    return std::nullopt;
}

std::optional<std::string> LuaHost::renameCSharp(const std::string&, const std::string&, std::string* error) {
    if (error) *error = "Renaming isn't available here.";
    return std::nullopt;
}

std::optional<std::string> LuaHost::decompile(Address, std::string* error) {
    if (error) *error = "The decompiler isn't available here.";
    return std::nullopt;
}

std::filesystem::path LuaHost::helperDll() {
    return default_helper_path();
}

mono::Client* LuaHost::monoClient(std::string* error) {
    if (error) *error = "Unity (Mono) games can't be reached from here.";
    return nullptr;
}

bool LuaHost::setAddressFrozen(int, bool, std::string* error) {
    if (error) *error = "The address list isn't available here.";
    return false;
}

namespace {

constexpr const char* kEnvironments = "mmod.environments";
constexpr const char* kTimerType = "mmod.Timer";
constexpr const char* kHotkeyType = "mmod.Hotkey";
constexpr const char* kUnrealType = "mmod.UnrealObject";
constexpr std::size_t kMaxJournal = 4096;      // remembered writes per owner
constexpr std::size_t kMaxOutputLines = 1000;  // printed lines kept per run
constexpr std::size_t kMaxReadBytes = 1 << 20;
constexpr std::size_t kMaxAobResults = 1000;

// Lua's allocator, keeping the state within its budget (returning null makes Lua raise a
// "not enough memory" error, which stops the script).
void* limitedAlloc(void* budget, void* block, std::size_t oldSize, std::size_t newSize) {
    auto* b = static_cast<std::size_t*>(budget);  // {used, limit}
    const std::size_t old = block ? oldSize : 0;  // for a new block, oldSize is a type tag
    if (newSize == 0) {
        std::free(block);
        b[0] -= old;
        return nullptr;
    }
    if (newSize > old && b[0] + (newSize - old) > b[1]) return nullptr;
    void* grown = std::realloc(block, newSize);
    if (!grown) return nullptr;
    b[0] = b[0] - old + newSize;
    return grown;
}

LuaEngine& engine(lua_State* L) {
    return **static_cast<LuaEngine**>(lua_getextraspace(L));
}

// Stops the running script (raises the error) if it's past its time limit. The hook checks every
// 10,000 instructions; functions that block (sleep, scans) check when they return, since a loop
// around them runs few instructions.
void enforceTimeLimit(lua_State* L);
void timeLimitHook(lua_State* L, lua_Debug*);

// Every MMOD function runs inside this: a C++ exception (a bad scan value, say) becomes a Lua error
// with the script's line, instead of escaping through Lua.
template <lua_CFunction F>
int safe(lua_State* L) {
    std::string message;
    try {
        return F(L);
    } catch (const std::exception& e) {
        message = e.what();
    }
    return luaL_error(L, "%s", message.c_str());
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim(std::string_view text) {
    std::size_t a = 0;
    std::size_t b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return std::string(text.substr(a, b - a));
}

std::string hex(Address a) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(a));
    return buffer;
}

std::wstring widen(std::string_view text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool isUnrealPath(std::string_view text) {
    const std::string t = lower(trim(text));
    return t == "player" || t == "world" || t.starts_with("player.") || t.starts_with("world.") ||
           t.starts_with("player[") || t.starts_with("object:");
}

bool parseHex(std::string_view text, std::uint64_t* out) {
    std::string t = trim(text);
    if (t.starts_with("0x") || t.starts_with("0X")) t = t.substr(2);
    if (t.empty() || t.size() > 16) return false;
    std::uint64_t v = 0;
    for (char c : t) {
        const int d = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                      : (c >= 'a' && c <= 'f')                    ? c - 'a' + 10
                      : (c >= 'A' && c <= 'F')                    ? c - 'A' + 10
                                                                  : -1;
        if (d < 0) return false;
        v = v * 16 + static_cast<std::uint64_t>(d);
    }
    *out = v;
    return true;
}

// "Game.exe+1A2B0", "\"Game.exe\"+1A2B0", "1F2A3B4C5D0", optionally "-> 30 -> 8" (or "â†’").
std::optional<PointerPath> parseAddressText(std::string_view text) {
    std::string t = trim(text);
    // Split off a pointer chain.
    std::vector<std::string> parts;
    for (std::size_t start = 0;;) {
        std::size_t arrow = t.find("->", start);
        std::size_t len = 2;
        const std::size_t unicode = t.find("\xE2\x86\x92", start);  // â†’
        if (unicode != std::string::npos && (arrow == std::string::npos || unicode < arrow)) {
            arrow = unicode;
            len = 3;
        }
        parts.push_back(trim(t.substr(start, arrow == std::string::npos ? std::string::npos : arrow - start)));
        if (arrow == std::string::npos) break;
        start = arrow + len;
    }
    PointerPath path;
    std::string base = parts.front();
    const std::size_t plus = base.rfind('+');
    if (plus != std::string::npos) {
        std::string module = trim(base.substr(0, plus));
        if (module.size() >= 2 && module.front() == '"' && module.back() == '"') module = module.substr(1, module.size() - 2);
        std::uint64_t offset = 0;
        if (module.empty() || !parseHex(base.substr(plus + 1), &offset)) return std::nullopt;
        path.module = widen(module);
        path.base = offset;
    } else {
        std::uint64_t value = 0;
        if (!parseHex(base, &value)) return std::nullopt;
        path.base = value;
    }
    for (std::size_t i = 1; i < parts.size(); ++i) {
        std::string p = parts[i];
        const bool negative = !p.empty() && p.front() == '-';
        if (negative) p = p.substr(1);
        std::uint64_t value = 0;
        if (!parseHex(p, &value)) return std::nullopt;
        path.offsets.push_back(negative ? -static_cast<std::int64_t>(value) : static_cast<std::int64_t>(value));
    }
    return path;
}

Process& needProcess(lua_State* L) {
    Process* p = engine(L).process();
    if (!p) luaL_error(L, "Not attached to a game.");
    return *p;
}

unreal::Reader& needReader(lua_State* L) {
    needProcess(L);
    unreal::Reader* r = engine(L).reader();
    if (!r) luaL_error(L, "This isn't an Unreal Engine game (or MMOD hasn't recognised it yet).");
    return *r;
}

// Where an Unreal path, address text or number leads; nullopt with *error otherwise.
std::optional<Address> resolveText(LuaEngine& e, const std::string& text, std::string* error) {
    if (!e.process()) {
        *error = "Not attached to a game.";
        return std::nullopt;
    }
    if (isUnrealPath(text)) {
        if (!e.reader()) {
            *error = "This isn't an Unreal Engine game (or MMOD hasn't recognised it yet).";
            return std::nullopt;
        }
        const auto found = unreal::resolve_path(*e.reader(), *e.process(), e.modules(), trim(text), error);
        if (!found) return std::nullopt;
        if (found->is_object) return found->object;
        const auto at = resolve(*e.process(), e.modules(), found->path);
        if (!at) *error = text + " can't be followed right now.";
        return at;
    }
    if (const auto path = parseAddressText(text)) {
        const auto at = resolve(*e.process(), e.modules(), *path);
        if (!at) *error = text + " can't be followed right now (module not loaded, or a null pointer on the way).";
        return at;
    }
    // A symbol registered by an Auto Assembler script (registersymbol).
    if (e.assembler()) {
        if (const auto symbol = e.assembler()->symbol(trim(text))) return symbol;
    }
    return e.host().resolve(text, error);
}

// The Unreal path stored in an object returned by unreal.object(), or nullptr.
const char* proxyPath(lua_State* L, int index) {
    if (lua_type(L, index) != LUA_TTABLE) return nullptr;
    lua_getfield(L, index, "__path");
    const char* path = lua_tostring(L, -1);
    lua_pop(L, 1);
    return path;  // the table keeps the string alive
}

Address addressArg(lua_State* L, int index) {
    LuaEngine& e = engine(L);
    needProcess(L);
    if (lua_isinteger(L, index)) return static_cast<Address>(lua_tointeger(L, index));
    if (lua_type(L, index) == LUA_TNUMBER) return static_cast<Address>(static_cast<lua_Integer>(lua_tonumber(L, index)));
    std::string text;
    if (lua_type(L, index) == LUA_TSTRING) {
        text = lua_tostring(L, index);
    } else if (const char* path = proxyPath(L, index)) {
        text = path;
    } else if (lua_type(L, index) == LUA_TTABLE) {
        lua_getfield(L, index, "address");  // a memory() view
        if (lua_isinteger(L, -1)) {
            const auto a = static_cast<Address>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            return a;
        }
        lua_pop(L, 1);
    }
    if (text.empty()) {
        luaL_argerror(L, index, "expected an address (a number, or text such as \"Game.exe+1A2B0\")");
    }
    std::string error;
    const auto at = resolveText(e, text, &error);
    if (!at) luaL_error(L, "%s", error.c_str());
    return *at;
}

template <class T>
void pushNumber(lua_State* L, T value) {
    if constexpr (std::is_floating_point_v<T>) {
        lua_pushnumber(L, static_cast<lua_Number>(value));
    } else {
        lua_pushinteger(L, static_cast<lua_Integer>(value));
    }
}

template <class T>
T numberArg(lua_State* L, int index) {
    if constexpr (std::is_floating_point_v<T>) {
        return static_cast<T>(luaL_checknumber(L, index));
    } else {
        if (lua_isboolean(L, index)) return static_cast<T>(lua_toboolean(L, index) ? 1 : 0);
        if (lua_isinteger(L, index)) return static_cast<T>(lua_tointeger(L, index));
        return static_cast<T>(static_cast<lua_Integer>(luaL_checknumber(L, index)));
    }
}

template <class T>
int readT(lua_State* L) {
    const Address at = addressArg(L, 1);
    const auto value = needProcess(L).read<T>(at);
    if (!value) {
        lua_pushnil(L);
    } else {
        pushNumber(L, *value);
    }
    return 1;
}

template <class T>
int writeT(lua_State* L) {
    const Address at = addressArg(L, 1);
    const T value = numberArg<T>(L, 2);
    lua_pushboolean(L, engine(L).write(at, &value, sizeof(T)));
    return 1;
}

ValueType numberTypeArg(lua_State* L, int index) {
    const char* name = luaL_checkstring(L, index);
    const auto type = value_type_from_string(lower(name));
    if (!type || !is_numeric(*type)) {
        luaL_argerror(L, index, "expected a number type: int8, int16, int32, int64, float, double or bool");
    }
    return *type;
}

void pushTyped(lua_State* L, Address at, ValueType type) {
    const Process& p = needProcess(L);
    switch (type) {
        case ValueType::Int8: if (auto v = p.read<std::int8_t>(at)) return pushNumber(L, *v); break;
        case ValueType::Int16: if (auto v = p.read<std::int16_t>(at)) return pushNumber(L, *v); break;
        case ValueType::Int32: if (auto v = p.read<std::int32_t>(at)) return pushNumber(L, *v); break;
        case ValueType::Int64: if (auto v = p.read<std::int64_t>(at)) return pushNumber(L, *v); break;
        case ValueType::Float: if (auto v = p.read<float>(at)) return pushNumber(L, *v); break;
        case ValueType::Double: if (auto v = p.read<double>(at)) return pushNumber(L, *v); break;
        case ValueType::Bool:
            if (auto v = p.read<std::uint8_t>(at)) {
                lua_pushboolean(L, *v != 0);
                return;
            }
            break;
        default: break;
    }
    lua_pushnil(L);
}

bool writeTyped(lua_State* L, Address at, ValueType type, int valueIndex) {
    LuaEngine& e = engine(L);
    switch (type) {
        case ValueType::Int8: { const auto v = numberArg<std::int8_t>(L, valueIndex); return e.write(at, &v, sizeof v); }
        case ValueType::Int16: { const auto v = numberArg<std::int16_t>(L, valueIndex); return e.write(at, &v, sizeof v); }
        case ValueType::Int32: { const auto v = numberArg<std::int32_t>(L, valueIndex); return e.write(at, &v, sizeof v); }
        case ValueType::Int64: { const auto v = numberArg<std::int64_t>(L, valueIndex); return e.write(at, &v, sizeof v); }
        case ValueType::Float: { const auto v = numberArg<float>(L, valueIndex); return e.write(at, &v, sizeof v); }
        case ValueType::Double: { const auto v = numberArg<double>(L, valueIndex); return e.write(at, &v, sizeof v); }
        case ValueType::Bool: {  // true/false (or a number: 0 is false)
            const std::uint8_t v = lua_isboolean(L, valueIndex) ? (lua_toboolean(L, valueIndex) ? 1 : 0)
                                                                 : (luaL_checknumber(L, valueIndex) != 0 ? 1 : 0);
            return e.write(at, &v, sizeof v);
        }
        default: return false;
    }
}

int l_readValue(lua_State* L) {
    const Address at = addressArg(L, 1);
    pushTyped(L, at, numberTypeArg(L, 2));
    return 1;
}

int l_writeValue(lua_State* L) {
    const Address at = addressArg(L, 1);
    const ValueType type = numberTypeArg(L, 2);
    lua_pushboolean(L, writeTyped(L, at, type, 3));
    return 1;
}

int l_readBytes(lua_State* L) {
    const Address at = addressArg(L, 1);
    const auto count = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_checkinteger(L, 2), 0, static_cast<lua_Integer>(kMaxReadBytes)));
    std::vector<std::uint8_t> bytes(count);
    const std::size_t got = needProcess(L).read(at, bytes.data(), count);
    if (got != count) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(count), 0);
    for (std::size_t i = 0; i < count; ++i) {
        lua_pushinteger(L, bytes[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_writeBytes(lua_State* L) {
    const Address at = addressArg(L, 1);
    std::vector<std::uint8_t> bytes;
    if (lua_istable(L, 2)) {
        const lua_Integer n = luaL_len(L, 2);
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, 2, i);
            bytes.push_back(static_cast<std::uint8_t>(luaL_checkinteger(L, -1)));
            lua_pop(L, 1);
        }
    } else {
        for (int i = 2; i <= lua_gettop(L); ++i) bytes.push_back(static_cast<std::uint8_t>(luaL_checkinteger(L, i)));
    }
    lua_pushboolean(L, !bytes.empty() && engine(L).write(at, bytes.data(), bytes.size()));
    return 1;
}

int l_readString(lua_State* L) {
    const Address at = addressArg(L, 1);
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 256), 1, 65536));
    const bool wide = lua_toboolean(L, 3);
    const Process& p = needProcess(L);
    if (wide) {
        std::vector<wchar_t> buffer(max);
        const std::size_t got = p.read(at, buffer.data(), max * 2) / 2;
        if (got == 0) {
            lua_pushnil(L);
            return 1;
        }
        std::size_t n = 0;
        while (n < got && buffer[n] != 0) ++n;
        const std::string text = narrow(std::wstring_view(buffer.data(), n));
        lua_pushlstring(L, text.data(), text.size());
        return 1;
    }
    std::vector<char> buffer(max);
    const std::size_t got = p.read(at, buffer.data(), max);
    if (got == 0) {
        lua_pushnil(L);
        return 1;
    }
    std::size_t n = 0;
    while (n < got && buffer[n] != 0) ++n;
    lua_pushlstring(L, buffer.data(), n);
    return 1;
}

int l_writeString(lua_State* L) {
    const Address at = addressArg(L, 1);
    std::size_t len = 0;
    const char* text = luaL_checklstring(L, 2, &len);
    const bool wide = lua_toboolean(L, 3);
    LuaEngine& e = engine(L);
    if (wide) {
        const std::wstring w = widen(std::string_view(text, len));
        lua_pushboolean(L, e.write(at, w.data(), w.size() * sizeof(wchar_t)));
    } else {
        lua_pushboolean(L, e.write(at, text, len));
    }
    return 1;
}

// ---- process ----

int l_isAttached(lua_State* L) {
    lua_pushboolean(L, engine(L).process() != nullptr && engine(L).process()->is_running());
    return 1;
}

int l_getProcessName(lua_State* L) {
    if (Process* p = engine(L).process()) {
        const std::string name = narrow(p->name());
        lua_pushlstring(L, name.data(), name.size());
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int l_getProcessId(lua_State* L) {
    if (Process* p = engine(L).process()) {
        lua_pushinteger(L, p->pid());
    } else {
        lua_pushnil(L);
    }
    return 1;
}

void pushModule(lua_State* L, const ModuleInfo& m) {
    lua_createtable(L, 0, 4);
    const std::string name = narrow(m.name);
    const std::string path = narrow(m.path);
    lua_pushlstring(L, name.data(), name.size());
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, path.data(), path.size());
    lua_setfield(L, -2, "path");
    lua_pushinteger(L, static_cast<lua_Integer>(m.base));
    lua_setfield(L, -2, "base");
    lua_pushinteger(L, static_cast<lua_Integer>(m.size));
    lua_setfield(L, -2, "size");
}

int l_getModule(lua_State* L) {
    const std::string name = lower(luaL_checkstring(L, 1));
    for (const auto& m : engine(L).modules().modules()) {
        if (lower(narrow(m.name)) == name) {
            pushModule(L, m);
            return 1;
        }
    }
    lua_pushnil(L);
    return 1;
}

int l_getModules(lua_State* L) {
    const auto& modules = engine(L).modules().modules();
    lua_createtable(L, static_cast<int>(modules.size()), 0);
    lua_Integer i = 1;
    for (const auto& m : modules) {
        pushModule(L, m);
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

// getAddress(text) -> address, or nil and the reason (never an error).
int l_getAddress(lua_State* L) {
    LuaEngine& e = engine(L);
    if (lua_isinteger(L, 1)) {
        lua_pushvalue(L, 1);
        return 1;
    }
    std::string text;
    if (const char* path = proxyPath(L, 1)) {
        text = path;
    } else {
        text = luaL_checkstring(L, 1);
    }
    std::string error;
    const auto at = resolveText(e, text, &error);
    if (!at) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    return 1;
}

int l_allocateMemory(lua_State* L) {
    Process& p = needProcess(L);
    const auto size = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_checkinteger(L, 1), 1, 64 << 20));
    const Address nearby = lua_isnoneornil(L, 2) ? 0 : addressArg(L, 2);
    const auto at = p.allocate(size, nearby);
    if (!at) {
        lua_pushnil(L);
        return 1;
    }
    engine(L).noteAllocation(*at, size);
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    return 1;
}

int l_freeMemory(lua_State* L) {
    const Address at = addressArg(L, 1);
    const bool freed = needProcess(L).free(at);
    if (freed) engine(L).forgetAllocation(at);  // so undo doesn't free it again
    lua_pushboolean(L, freed);
    return 1;
}

// ---- code ----

int l_aobScan(lua_State* L) {
    Process& p = needProcess(L);
    const char* pattern = luaL_checkstring(L, 1);
    Address start = 0;
    Address end = ~Address{0};
    if (!lua_isnoneornil(L, 2)) {
        const std::string name = lower(luaL_checkstring(L, 2));
        bool found = false;
        for (const auto& m : engine(L).modules().modules()) {
            if (lower(narrow(m.name)) == name) {
                start = m.base;
                end = m.base + m.size;
                found = true;
            }
        }
        if (!found) luaL_error(L, "The module %s isn't loaded.", lua_tostring(L, 2));
    }
    const auto began = std::chrono::steady_clock::now();
    std::string error;
    const auto hits = find_pattern(p, start, end, pattern, kMaxAobResults, &error);
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    enforceTimeLimit(L);
    if (!error.empty()) luaL_error(L, "%s", error.c_str());
    lua_createtable(L, static_cast<int>(hits.size()), 0);
    lua_Integer i = 1;
    for (const Address a : hits) {
        lua_pushinteger(L, static_cast<lua_Integer>(a));
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

// aobScanModule(module, pattern): the Cheat Engine argument order.
int l_aobScanModule(lua_State* L) {
    lua_settop(L, 2);
    lua_insert(L, 1);  // pattern, module
    return l_aobScan(L);
}

int l_autoAssemble(lua_State* L) {
    LuaEngine& e = engine(L);
    needProcess(L);
    std::size_t len = 0;
    const char* text = luaL_checklstring(L, 1, &len);
    const bool disable = lua_toboolean(L, 2);
    const std::string name = luaL_optstring(L, 3, e.currentOwner().c_str());
    if (!e.assembler()) luaL_error(L, "Auto Assembler isn't available.");
    const auto r = e.assembler()->run(std::string_view(text, len), disable ? ScriptSection::Disable : ScriptSection::Enable, name);
    if (!r.ok) {
        lua_pushboolean(L, false);
        const std::string message = r.line > 0 ? "line " + std::to_string(r.line) + ": " + r.error : r.error;
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    e.noteScript(name, std::string(text, len), !disable);
    lua_pushboolean(L, true);
    return 1;
}

int l_assemble(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    const Address at = lua_isnoneornil(L, 2) ? 0 : addressArg(L, 2);
    std::string error;
    // 32-bit code when a 32-bit game is attached.
    const bool x86 = engine(L).process() && engine(L).process()->pointer_size() == 4;
    const auto bytes = assemble(text, at, &error, x86);
    if (!bytes) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_createtable(L, static_cast<int>(bytes->size()), 0);
    for (std::size_t i = 0; i < bytes->size(); ++i) {
        lua_pushinteger(L, (*bytes)[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// disassemble(address) -> text, length; disassemble(address, count) -> {{address, text, length}, ...}
int l_disassemble(lua_State* L) {
    const Address at = addressArg(L, 1);
    const bool list = !lua_isnoneornil(L, 2);
    const auto count = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 1), 1, 500));
    const auto code = disassemble(needProcess(L), at, count);
    if (!list) {
        if (code.empty()) {
            lua_pushnil(L);
            return 1;
        }
        lua_pushlstring(L, code[0].text.data(), code[0].text.size());
        lua_pushinteger(L, code[0].length);
        return 2;
    }
    lua_createtable(L, static_cast<int>(code.size()), 0);
    lua_Integer i = 1;
    for (const auto& ins : code) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, static_cast<lua_Integer>(ins.address));
        lua_setfield(L, -2, "address");
        lua_pushlstring(L, ins.text.data(), ins.text.size());
        lua_setfield(L, -2, "text");
        lua_pushinteger(L, ins.length);
        lua_setfield(L, -2, "length");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

// ---- scanning ----

Scanner& needScanner(lua_State* L) {
    needProcess(L);
    Scanner* s = engine(L).scanner();
    if (!s) luaL_error(L, "The scanner isn't available.");
    return *s;
}

ScanType scanTypeArg(lua_State* L, int index, const char* fallback) {
    const std::string name = lower(luaL_optstring(L, index, fallback));
    for (int i = 0; i <= static_cast<int>(ScanType::Unchanged); ++i) {
        const auto t = static_cast<ScanType>(i);
        std::string id(to_string(t));
        std::string compact = id;
        std::erase(compact, '_');
        if (name == id || name == compact) return t;
    }
    luaL_argerror(L, index, "unknown scan type (exact, bigger, smaller, between, unknown, increased, increased_by, "
                            "decreased, decreased_by, changed, unchanged)");
    return ScanType::Exact;
}

std::string valueArg(lua_State* L, int index) {
    if (lua_isnoneornil(L, index)) return {};
    if (lua_isboolean(L, index)) return lua_toboolean(L, index) ? "true" : "false";
    if (lua_isinteger(L, index)) return std::to_string(lua_tointeger(L, index));
    if (lua_type(L, index) == LUA_TNUMBER) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.17g", lua_tonumber(L, index));
        return buffer;
    }
    return luaL_checkstring(L, index);
}

// scan.first(type, scanType, value[, value2]) -> number of results
int l_scanFirst(lua_State* L) {
    Scanner& s = needScanner(L);
    const auto type = value_type_from_string(lower(luaL_checkstring(L, 1)));
    if (!type) luaL_argerror(L, 1, "unknown value type (int8, int16, int32, int64, float, double, text, text16, bytes, bool)");
    const ScanRequest request{scanTypeArg(L, 2, "exact"), valueArg(L, 3), valueArg(L, 4)};
    const auto began = std::chrono::steady_clock::now();
    const auto stats = s.first_scan(*type, request);
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    enforceTimeLimit(L);
    lua_pushinteger(L, static_cast<lua_Integer>(stats.matches));
    return 1;
}

int l_scanNext(lua_State* L) {
    Scanner& s = needScanner(L);
    if (!s.has_results()) luaL_error(L, "Do a first scan (scan.first) before scan.next.");
    const ScanRequest request{scanTypeArg(L, 1, "exact"), valueArg(L, 2), valueArg(L, 3)};
    const auto began = std::chrono::steady_clock::now();
    const auto stats = s.next_scan(request);
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    enforceTimeLimit(L);
    lua_pushinteger(L, static_cast<lua_Integer>(stats.matches));
    return 1;
}

int l_scanResults(lua_State* L) {
    Scanner& s = needScanner(L);
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 1, 100), 1, 100000));
    const auto hits = s.results(max);
    lua_createtable(L, static_cast<int>(hits.size()), 0);
    lua_Integer i = 1;
    for (const auto& h : hits) {
        lua_pushinteger(L, static_cast<lua_Integer>(h.address));
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_scanCount(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(needScanner(L).count()));
    return 1;
}

int l_scanReset(lua_State* L) {
    needScanner(L).reset();
    return 0;
}

// ---- Unreal ----

std::string pathArg(lua_State* L, int index) {
    if (const char* path = proxyPath(L, index)) return path;
    return trim(luaL_checkstring(L, index));
}

void pushProxy(lua_State* L, const std::string& path, const char* kind) {
    lua_createtable(L, 0, 2);
    lua_pushlstring(L, path.data(), path.size());
    lua_setfield(L, -2, "__path");
    lua_pushstring(L, kind);
    lua_setfield(L, -2, "__kind");
    luaL_setmetatable(L, kUnrealType);
}

unreal::PathTarget needTarget(lua_State* L, const std::string& path) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    std::string error;
    auto found = unreal::resolve_path(reader, *e.process(), e.modules(), path, &error);
    if (!found) luaL_error(L, "%s", error.c_str());
    return std::move(*found);
}

bool isUnsigned(const unreal::Property& p) {
    return p.type == "ByteProperty" || p.type == "EnumProperty" || p.type.starts_with("UInt");
}

// Pushes what an Unreal path holds: numbers, booleans and text as Lua values; objects, structs,
// arrays and maps as objects to index further; nil when it's empty or unreadable.
void pushUnrealValue(lua_State* L, const std::string& path) {
    LuaEngine& e = engine(L);
    const unreal::PathTarget t = needTarget(L, path);
    unreal::Reader& reader = *e.reader();
    Process& p = *e.process();
    if (t.is_object) {
        if (t.object == 0) {
            lua_pushnil(L);
        } else {
            pushProxy(L, path, "object");
        }
        return;
    }
    const unreal::Property& prop = t.property;
    const auto field = resolve(p, e.modules(), t.path);
    if (!field) {
        lua_pushnil(L);
        return;
    }
    if (prop.is_object()) {
        const auto object = p.read<Address>(*field);
        if (!object || *object == 0) {
            lua_pushnil(L);
        } else {
            pushProxy(L, path, "object");
        }
        return;
    }
    if (prop.is_struct()) return pushProxy(L, path, "struct");
    if (prop.is_array()) return pushProxy(L, path, "array");
    if (prop.is_map()) return pushProxy(L, path, "map");
    if (prop.is_set()) return pushProxy(L, path, "set");
    if (prop.type == "StrProperty") {
        if (const auto s = reader.string_value(*field)) return static_cast<void>(lua_pushlstring(L, s->data(), s->size()));
        lua_pushnil(L);
        return;
    }
    if (prop.type == "TextProperty") {
        if (const auto s = reader.text_value(*field)) return static_cast<void>(lua_pushlstring(L, s->data(), s->size()));
        lua_pushnil(L);
        return;
    }
    if (const auto type = unreal::value_type_of(prop)) {
        const auto at = resolve(p, e.modules(), unreal::value_path(t));
        if (!at) {
            lua_pushnil(L);
            return;
        }
        if (prop.type == "BoolProperty") {
            const auto byte = p.read<std::uint8_t>(*at);
            const std::uint8_t mask = prop.bool_mask ? prop.bool_mask : 0xFF;
            if (!byte) {
                lua_pushnil(L);
            } else {
                lua_pushboolean(L, (*byte & mask) != 0);
            }
            return;
        }
        if (isUnsigned(prop) && type->first == ValueType::Int8) {
            if (const auto v = p.read<std::uint8_t>(*at)) return pushNumber(L, *v);
        } else if (isUnsigned(prop) && type->first == ValueType::Int16) {
            if (const auto v = p.read<std::uint16_t>(*at)) return pushNumber(L, *v);
        } else if (isUnsigned(prop) && type->first == ValueType::Int32) {
            if (const auto v = p.read<std::uint32_t>(*at)) return pushNumber(L, *v);
        } else {
            return pushTyped(L, *at, type->first);
        }
        lua_pushnil(L);
        return;
    }
    // Names, enums without a number type, and the rest: as the Unreal tab shows them.
    const std::string text = reader.format_value(*field - static_cast<Address>(prop.offset), prop);
    lua_pushlstring(L, text.data(), text.size());
}

void writeUnrealValue(lua_State* L, const std::string& path, int valueIndex) {
    LuaEngine& e = engine(L);
    const unreal::PathTarget t = needTarget(L, path);
    if (t.is_object) luaL_error(L, "%s is an object; set one of its fields instead.", path.c_str());
    const auto type = unreal::value_type_of(t.property);
    if (!type) {
        luaL_error(L, "%s is a %s; only numbers and booleans can be changed.", path.c_str(), t.property.type.c_str());
    }
    const auto at = resolve(*e.process(), e.modules(), unreal::value_path(t));
    if (!at) luaL_error(L, "%s can't be followed right now.", path.c_str());
    bool ok = false;
    if (t.property.type == "BoolProperty") {
        auto byte = e.process()->read<std::uint8_t>(*at);
        if (!byte) luaL_error(L, "%s can't be read.", path.c_str());
        const std::uint8_t mask = t.property.bool_mask ? t.property.bool_mask : 0xFF;
        const bool on = lua_isboolean(L, valueIndex) ? lua_toboolean(L, valueIndex) != 0 : luaL_checknumber(L, valueIndex) != 0;
        std::uint8_t value = on ? static_cast<std::uint8_t>(*byte | (mask == 0xFF ? 1 : mask))
                                : static_cast<std::uint8_t>(*byte & ~mask);
        ok = e.write(*at, &value, 1);
    } else {
        ok = writeTyped(L, *at, type->first, valueIndex);
    }
    if (!ok) luaL_error(L, "Couldn't write %s.", path.c_str());
}

std::string childPath(lua_State* L, int self, int key) {
    const std::string base = pathArg(L, self);
    lua_getfield(L, self, "__kind");
    const std::string kind = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
    lua_pop(L, 1);
    if (lua_isinteger(L, key)) return base + "[" + std::to_string(lua_tointeger(L, key)) + "]";
    const std::string name = luaL_checkstring(L, key);
    if (kind == "map" || kind == "set") return base + "[" + name + "]";
    return base + "." + name;
}

int l_proxyIndex(lua_State* L) {
    pushUnrealValue(L, childPath(L, 1, 2));
    return 1;
}

int l_proxyNewIndex(lua_State* L) {
    writeUnrealValue(L, childPath(L, 1, 2), 3);
    return 0;
}

int l_proxyLen(lua_State* L) {
    const std::string path = pathArg(L, 1);
    const unreal::PathTarget t = needTarget(L, path);
    LuaEngine& e = engine(L);
    if (t.is_object || !(t.property.is_array() || t.property.is_map() || t.property.is_set())) {
        luaL_error(L, "%s isn't an array, map or set.", path.c_str());
    }
    const auto at = resolve(*e.process(), e.modules(), t.path);
    lua_pushinteger(L, at ? e.reader()->container_count(*at) : 0);
    return 1;
}

int l_proxyToString(lua_State* L) {
    const std::string path = pathArg(L, 1);
    lua_getfield(L, 1, "__kind");
    std::string text = std::string("Unreal ") + (lua_tostring(L, -1) ? lua_tostring(L, -1) : "value") + " " + path;
    lua_pop(L, 1);
    LuaEngine& e = engine(L);
    if (e.reader() && e.process()) {
        std::string error;
        if (const auto at = resolveText(e, path, &error); at && e.reader()->is_object(*at)) {
            text += " (" + e.reader()->object_name(*at) + ", " + e.reader()->class_name(*at) + ")";
        }
    }
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// ---- Unity (Mono) ------------------------------------------------------------------------------

mono::Client& needMono(lua_State* L) {
    LuaEngine& e = engine(L);
    needProcess(L);
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    mono::Client* client = e.host().monoClient(&error);
    e.extendDeadline(std::chrono::steady_clock::now() - began);  // connecting can take a moment
    if (!client) luaL_error(L, "%s", error.c_str());
    return *client;
}

mono::PathTarget needMonoTarget(lua_State* L, const std::string& path) {
    mono::Client& client = needMono(L);
    std::string error;
    auto t = mono::resolve_path(client, *engine(L).process(), mono::is_path(path) ? path : "mono:" + path, &error);
    if (!t) luaL_error(L, "%s", error.c_str());
    return *t;
}

void pushMonoClass(lua_State* L, mono::Client& client, const mono::ClassInfo& c) {
    lua_createtable(L, 0, 8);
    lua_pushlstring(L, c.full_name.data(), c.full_name.size());
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, c.assembly.data(), c.assembly.size());
    lua_setfield(L, -2, "assembly");
    lua_pushboolean(L, c.value_type);
    lua_setfield(L, -2, "isStruct");
    lua_pushinteger(L, static_cast<lua_Integer>(c.vtable));
    lua_setfield(L, -2, "vtable");
    lua_pushinteger(L, static_cast<lua_Integer>(c.static_data));
    lua_setfield(L, -2, "staticData");
    if (c.parent) {
        if (const auto p = client.describe(c.parent)) {
            lua_pushlstring(L, p->full_name.data(), p->full_name.size());
            lua_setfield(L, -2, "parent");
        }
    }
    const auto fields = client.all_fields(c);
    lua_createtable(L, static_cast<int>(fields.size()), 0);
    lua_Integer i = 1;
    for (const auto& f : fields) {
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, f.name.data(), f.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, f.type_name.data(), f.type_name.size());
        lua_setfield(L, -2, "type");
        lua_pushinteger(L, f.is_thread_static() ? -1 : static_cast<lua_Integer>(f.offset));
        lua_setfield(L, -2, "offset");
        lua_pushboolean(L, f.is_static());
        lua_setfield(L, -2, "static");
        lua_pushboolean(L, f.is_const());
        lua_setfield(L, -2, "const");
        lua_rawseti(L, -2, i++);
    }
    lua_setfield(L, -2, "fields");
    lua_createtable(L, static_cast<int>(c.methods.size()), 0);
    i = 1;
    for (const auto& m : c.methods) {
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, m.name.data(), m.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, m.signature.data(), m.signature.size());
        lua_setfield(L, -2, "parameters");
        lua_pushlstring(L, m.return_type.data(), m.return_type.size());
        lua_setfield(L, -2, "returns");
        lua_pushboolean(L, m.is_static());
        lua_setfield(L, -2, "static");
        lua_rawseti(L, -2, i++);
    }
    lua_setfield(L, -2, "methods");
}

// The module to search: by name (argument `index`), the one holding `around`, or the game's EXE.
const ModuleInfo* searchModule(lua_State* L, int index, Address around) {
    LuaEngine& e = engine(L);
    if (lua_isstring(L, index)) {
        const std::string wanted = lua_tostring(L, index);
        for (const auto& m : e.modules().modules()) {
            std::string name(m.name.begin(), m.name.end());
            if (_stricmp(name.c_str(), wanted.c_str()) == 0) return &m;
        }
        luaL_error(L, "There's no module called %s in the game.", wanted.c_str());
    }
    if (around) {
        if (const auto* m = e.modules().find(around)) return m;
    }
    for (const auto& m : e.modules().modules()) {
        if (m.name == e.process()->name()) return &m;
    }
    luaL_error(L, "Couldn't find the game's EXE.");
    return nullptr;
}

int l_findReferences(lua_State* L) {
    LuaEngine& e = engine(L);
    Process& p = needProcess(L);
    const Address target = addressArg(L, 1);
    const ModuleInfo* m = searchModule(L, 2, target);
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 3, 200), 1, 10000));
    const auto image = PeImage::from_process(p, m->base);
    if (!image) luaL_error(L, "Couldn't read the module's headers.");
    std::vector<Address> slots;
    for (const auto& imp : image->imports()) {
        const Address slot = m->base + imp.slot_rva;
        if (const auto value = p.read_pointer(slot); value && *value == target) slots.push_back(slot);
    }
    const auto began = std::chrono::steady_clock::now();
    const auto refs = find_references(process_reader(p), code_ranges(*image, m->base), target, max, slots);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    lua_createtable(L, static_cast<int>(refs.size()), 0);
    lua_Integer i = 1;
    for (const auto& r : refs) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, static_cast<lua_Integer>(r.from));
        lua_setfield(L, -2, "address");
        const auto kind = to_string(r.kind);
        lua_pushlstring(L, kind.data(), kind.size());
        lua_setfield(L, -2, "kind");
        lua_pushlstring(L, r.text.data(), r.text.size());
        lua_setfield(L, -2, "text");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_findStrings(lua_State* L) {
    LuaEngine& e = engine(L);
    Process& p = needProcess(L);
    const std::string text = luaL_optstring(L, 1, "");
    const ModuleInfo* m = searchModule(L, 2, 0);
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 3, 500), 1, 100000));
    const auto image = PeImage::from_process(p, m->base);
    if (!image) luaL_error(L, "Couldn't read the module's headers.");
    const auto began = std::chrono::steady_clock::now();
    const auto found = find_strings(process_reader(p), data_ranges(*image, m->base), 4, text, max);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    lua_createtable(L, static_cast<int>(found.size()), 0);
    lua_Integer i = 1;
    for (const auto& s : found) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, static_cast<lua_Integer>(s.address));
        lua_setfield(L, -2, "address");
        lua_pushlstring(L, s.text.data(), s.text.size());
        lua_setfield(L, -2, "text");
        lua_pushboolean(L, s.wide);
        lua_setfield(L, -2, "wide");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_decompile(lua_State* L) {
    LuaEngine& e = engine(L);
    const Address at = addressArg(L, 1);
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    const auto code = e.host().decompile(at, &error);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    if (!code) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushlstring(L, code->data(), code->size());
    return 1;
}

int l_monoIsMono(lua_State* L) {
    LuaEngine& e = engine(L);
    lua_pushboolean(L, e.process() && mono::supported(e.modules()));
    return 1;
}

int l_monoConnect(lua_State* L) {
    needMono(L);
    lua_pushboolean(L, true);
    return 1;
}

int l_monoFind(lua_State* L) {
    mono::Client& client = needMono(L);
    std::string error;
    const auto c = client.find(luaL_checkstring(L, 1), &error, luaL_optstring(L, 2, ""));
    if (!c) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    pushMonoClass(L, client, *c);
    return 1;
}

int l_monoClasses(lua_State* L) {
    mono::Client& client = needMono(L);
    const auto began = std::chrono::steady_clock::now();
    const auto found = client.search(luaL_optstring(L, 1, ""), 1000, luaL_optstring(L, 2, ""));
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    lua_createtable(L, static_cast<int>(found.size()), 0);
    lua_Integer i = 1;
    for (const auto& [a, t] : found) {
        lua_pushlstring(L, t.full_name.data(), t.full_name.size());
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_monoAddress(lua_State* L) {
    const std::string path = luaL_checkstring(L, 1);
    const mono::PathTarget t = needMonoTarget(L, path);
    const auto at = resolve(*engine(L).process(), ModuleMap(), t.path);
    if (!at) {
        lua_pushnil(L);
        lua_pushstring(L, (path + " can't be followed right now.").c_str());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    return 1;
}

int l_monoRead(lua_State* L) {
    const std::string path = luaL_checkstring(L, 1);
    const mono::PathTarget t = needMonoTarget(L, path);
    Process& p = *engine(L).process();
    const auto at = resolve(p, ModuleMap(), t.path);
    if (!at) {
        lua_pushnil(L);
        return 1;
    }
    if (t.field.type_code == mono::type_code::Boolean) {
        const auto v = p.read<std::uint8_t>(*at);
        if (v) lua_pushboolean(L, *v != 0); else lua_pushnil(L);
        return 1;
    }
    if (const auto type = mono::value_type_of(t.field)) {
        pushTyped(L, *at, type->first);
        return 1;
    }
    if (!needMono(L).holds_reference(t.field)) {
        lua_pushinteger(L, static_cast<lua_Integer>(*at));  // a struct: where it is
        return 1;
    }
    const auto object = p.read_pointer(*at);
    if (!object || !*object) {
        lua_pushnil(L);
    } else if (t.field.type_code == mono::type_code::String) {
        const auto text = mono::read_string(p, *object);
        if (text) lua_pushlstring(L, text->data(), text->size()); else lua_pushnil(L);
    } else {
        lua_pushinteger(L, static_cast<lua_Integer>(*object));  // the object's address
    }
    return 1;
}

int l_monoWrite(lua_State* L) {
    const std::string path = luaL_checkstring(L, 1);
    const mono::PathTarget t = needMonoTarget(L, path);
    const auto type = mono::value_type_of(t.field);
    if (!type) luaL_error(L, "%s is a %s; only numbers and booleans can be changed.", path.c_str(), t.field.type_name.c_str());
    const auto at = resolve(*engine(L).process(), ModuleMap(), t.path);
    if (!at) luaL_error(L, "%s can't be followed right now.", path.c_str());
    bool ok = false;
    if (t.field.type_code == mono::type_code::Boolean) {
        const std::uint8_t value = lua_isboolean(L, 2) ? (lua_toboolean(L, 2) ? 1 : 0) : (luaL_checknumber(L, 2) != 0 ? 1 : 0);
        ok = engine(L).write(*at, &value, 1);
    } else {
        ok = writeTyped(L, *at, type->first, 2);
    }
    if (!ok) luaL_error(L, "Couldn't write %s.", path.c_str());
    lua_pushboolean(L, true);
    return 1;
}

int l_monoInstances(lua_State* L) {
    mono::Client& client = needMono(L);
    std::string error;
    const auto c = client.find(luaL_checkstring(L, 1), &error);
    if (!c) luaL_error(L, "%s", error.c_str());
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 100), 1, 100000));
    const auto began = std::chrono::steady_clock::now();
    const auto fields = client.all_fields(*c);
    const auto found = mono::find_instances(*engine(L).process(), *c, max, &fields);
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    enforceTimeLimit(L);
    lua_createtable(L, static_cast<int>(found.size()), 0);
    lua_Integer i = 1;
    for (const auto a : found) {
        lua_pushinteger(L, static_cast<lua_Integer>(a));
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_monoMethod(lua_State* L) {
    mono::Client& client = needMono(L);
    std::string error;
    const auto at = client.method_address(luaL_checkstring(L, 1), &error);
    if (!at) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    return 1;
}

// mono.call("Namespace.Class:Method", args...) -> what it returned as text ("" for void), or nil
// and why. Runs one of the game's static C# methods on its main thread (Unity games). Arguments
// are passed as text: numbers, booleans, strings; nil for null.
int l_monoCall(lua_State* L) {
    LuaEngine& e = engine(L);
    mono::Client& client = needMono(L);
    const std::string method = luaL_checkstring(L, 1);
    std::vector<std::string> args;
    for (int i = 2; i <= lua_gettop(L); ++i) {
        if (lua_isnil(L, i)) {
            args.emplace_back("null");
        } else if (lua_isboolean(L, i)) {
            args.emplace_back(lua_toboolean(L, i) ? "true" : "false");
        } else {
            std::size_t n = 0;
            const char* s = luaL_tolstring(L, i, &n);
            args.emplace_back(s, n);
            lua_pop(L, 1);
        }
    }
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    std::string object;
    const auto result = client.call(method, args, &error, &object);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    if (!result) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushlstring(L, result->data(), result->size());
    if (object.empty()) return 1;
    lua_pushlstring(L, object.data(), object.size());  // an object it returned: "object:<hex>"
    return 2;
}

// mono.callOn(object, "Namespace.Class:Method", args...): the same for a method of an object
// ("object:<hex>", a mono: path to a field holding it, or a Unity object's name).
int l_monoCallOn(lua_State* L) {
    LuaEngine& e = engine(L);
    mono::Client& client = needMono(L);
    const std::string on = luaL_checkstring(L, 1);
    const std::string method = luaL_checkstring(L, 2);
    std::vector<std::string> args;
    for (int i = 3; i <= lua_gettop(L); ++i) {
        if (lua_isnil(L, i)) {
            args.emplace_back("null");
        } else if (lua_isboolean(L, i)) {
            args.emplace_back(lua_toboolean(L, i) ? "true" : "false");
        } else {
            std::size_t n = 0;
            const char* s = luaL_tolstring(L, i, &n);
            args.emplace_back(s, n);
            lua_pop(L, 1);
        }
    }
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    std::string object;
    const auto result = client.call_on(*e.process(), on, method, args, &error, &object);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    if (!result) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushlstring(L, result->data(), result->size());
    if (object.empty()) return 1;
    lua_pushlstring(L, object.data(), object.size());
    return 2;
}

// mono.rename(target, name) -> true, or nil and why.
int l_monoRename(lua_State* L) {
    LuaEngine& e = engine(L);
    needMono(L);
    std::string error;
    const auto done = e.host().renameCSharp(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), &error);
    if (!done) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

int l_monoSource(lua_State* L) {
    LuaEngine& e = engine(L);
    needMono(L);
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    const auto code = e.host().csharpSource(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""), &error);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    if (!code) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushlstring(L, code->data(), code->size());
    return 1;
}

int l_monoMethodAt(lua_State* L) {
    mono::Client& client = needMono(L);
    const auto m = client.method_at(addressArg(L, 1));
    if (!m) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, m->name.data(), m->name.size());
    lua_pushinteger(L, static_cast<lua_Integer>(m->code));
    // How many other methods share this code (IL2CPP merges identical ones); nil while unknown.
    if (m->others) {
        lua_pushinteger(L, static_cast<lua_Integer>(*m->others));
    } else {
        lua_pushnil(L);
    }
    return 3;
}

int l_unrealIsUnreal(lua_State* L) {
    lua_pushboolean(L, engine(L).reader() != nullptr);
    return 1;
}

int l_unrealRead(lua_State* L) {
    pushUnrealValue(L, pathArg(L, 1));
    return 1;
}

int l_unrealWrite(lua_State* L) {
    writeUnrealValue(L, pathArg(L, 1), 2);
    lua_pushboolean(L, true);
    return 1;
}

int l_unrealObject(lua_State* L) {
    const std::string path = pathArg(L, 1);
    const unreal::PathTarget t = needTarget(L, path);
    const char* kind = t.is_object || t.property.is_object() ? "object"
                       : t.property.is_struct()             ? "struct"
                       : t.property.is_array()              ? "array"
                       : t.property.is_map()                ? "map"
                       : t.property.is_set()                ? "set"
                                                            : nullptr;
    if (!kind) luaL_error(L, "%s is a %s, not an object; use unreal.read.", path.c_str(), t.property.type.c_str());
    pushProxy(L, path, kind);
    return 1;
}

int l_unrealAddress(lua_State* L) {
    const std::string path = pathArg(L, 1);
    std::string error;
    const auto at = resolveText(engine(L), path, &error);
    if (!at) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushinteger(L, static_cast<lua_Integer>(*at));
    return 1;
}

int l_unrealFind(lua_State* L) {
    unreal::Reader& reader = needReader(L);
    const char* text = luaL_checkstring(L, 1);
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 50), 1, 1000));
    const auto began = std::chrono::steady_clock::now();
    const auto found = reader.find_objects(text, max);
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    enforceTimeLimit(L);
    lua_createtable(L, static_cast<int>(found.size()), 0);
    lua_Integer i = 1;
    for (const auto& o : found) {
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, o.name.data(), o.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, o.class_name.data(), o.class_name.size());
        lua_setfield(L, -2, "class");
        const std::string path = "object:" + std::to_string(o.index);
        lua_pushlstring(L, path.data(), path.size());
        lua_setfield(L, -2, "path");
        lua_pushinteger(L, static_cast<lua_Integer>(o.address));
        lua_setfield(L, -2, "address");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

// unreal.instances(className [, max]): the objects of a class or a class made from it.
int l_unrealInstances(lua_State* L) {
    unreal::Reader& reader = needReader(L);
    const char* name = luaL_checkstring(L, 1);
    const auto max = static_cast<std::size_t>(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 200), 1, 5000));
    const auto began = std::chrono::steady_clock::now();
    const auto found = reader.instances_of(name, max);
    engine(L).extendDeadline(std::chrono::steady_clock::now() - began);
    enforceTimeLimit(L);
    lua_createtable(L, static_cast<int>(found.size()), 0);
    lua_Integer i = 1;
    for (const auto& o : found) {
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, o.name.data(), o.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, o.class_name.data(), o.class_name.size());
        lua_setfield(L, -2, "class");
        const std::string path = "object:" + std::to_string(o.index);
        lua_pushlstring(L, path.data(), path.size());
        lua_setfield(L, -2, "path");
        lua_pushinteger(L, static_cast<lua_Integer>(o.address));
        lua_setfield(L, -2, "address");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_unrealFields(lua_State* L) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    const std::string path = pathArg(L, 1);
    const unreal::PathTarget t = needTarget(L, path);
    Address strukt = 0;
    if (t.is_object) {
        strukt = reader.class_of(t.object);
    } else if (t.property.is_struct()) {
        strukt = t.property.struct_type;
    } else if (t.property.is_object()) {
        if (const auto at = resolve(*e.process(), e.modules(), t.path)) {
            if (const auto object = e.process()->read<Address>(*at); object && *object) strukt = reader.class_of(*object);
        }
    }
    if (!strukt) luaL_error(L, "%s has no fields.", path.c_str());
    const auto props = reader.properties(strukt);
    lua_createtable(L, static_cast<int>(props.size()), 0);
    lua_Integer i = 1;
    for (const auto& prop : props) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, prop.name.data(), prop.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, prop.type.data(), prop.type.size());
        lua_setfield(L, -2, "type");
        lua_pushinteger(L, prop.offset);
        lua_setfield(L, -2, "offset");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_unrealGameSpeed(lua_State* L) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    if (const auto speed = unreal::game_speed(reader, *e.process(), e.modules())) {
        lua_pushnumber(L, *speed);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int l_unrealSetGameSpeed(lua_State* L) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    const auto speed = static_cast<float>(luaL_checknumber(L, 1));
    // Remember the speed and the engine's limits (set_game_speed may widen them) for undo.
    for (const char* field : {"TimeDilation", "MinGlobalTimeDilation", "MaxGlobalTimeDilation"}) {
        std::string error;
        const std::string path = std::string("world.PersistentLevel.WorldSettings.") + field;
        if (const auto at = resolveText(e, path, &error)) e.remember(*at, sizeof(float));
    }
    std::string error;
    if (!unreal::set_game_speed(reader, *e.process(), e.modules(), speed, &error)) luaL_error(L, "%s", error.c_str());
    lua_pushboolean(L, true);
    return 1;
}

// ---- Unreal functions (through the engine's ProcessEvent) ----

// The object a Lua argument names: an unreal.object(), an Unreal path ("player.PlayerInventory"),
// or an address; a field that holds an object gives that object.
Address unrealObjectArg(lua_State* L, int index) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    std::string error;
    std::optional<Address> at;
    if (const char* path = proxyPath(L, index)) {
        at = resolveText(e, path, &error);
    } else if (lua_type(L, index) == LUA_TSTRING) {
        at = resolveText(e, lua_tostring(L, index), &error);
    } else {
        at = addressArg(L, index);
    }
    if (!at) luaL_error(L, "%s", error.c_str());
    if (reader.is_object(*at)) return *at;
    const auto held = e.process()->read<Address>(*at);
    if (held && *held && reader.is_object(*held)) return *held;
    luaL_error(L, "That isn't an Unreal object.");
    return 0;
}

struct UnrealCalls {
    unreal::Reader* reader;
    HelperConnection* helper;
    const unreal::ProcessEventInfo* pe;
};

UnrealCalls needCalls(lua_State* L) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    std::string error;
    const unreal::ProcessEventInfo* pe = nullptr;
    HelperConnection* helper = e.unrealCalls(&pe, &error);
    if (!helper) luaL_error(L, "%s", error.c_str());
    return {&reader, helper, pe};
}

Address playerArg(lua_State* L) {
    const Address pawn = needReader(L).player_pawn();
    if (!pawn) luaL_error(L, "There's no player right now (is a level loaded?).");
    return pawn;
}

// unreal.console("stat fps"): runs a console command in the game. true, or nil and why.
int l_unrealConsole(lua_State* L) {
    LuaEngine& e = engine(L);
    const std::string command = luaL_checkstring(L, 1);
    const auto calls = needCalls(L);
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    const bool ok = unreal::run_console_command(*calls.reader, *e.process(), *calls.helper, *calls.pe, command, &error);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    if (!ok) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

// unreal.call(object, "Function", args...): what it gave back as text, or nil and why.
int l_unrealCall(lua_State* L) {
    LuaEngine& e = engine(L);
    const Address object = unrealObjectArg(L, 1);
    const std::string name = luaL_checkstring(L, 2);
    const auto calls = needCalls(L);
    const auto function = unreal::function_named(*calls.reader, *e.process(), *calls.pe, object, name);
    if (!function) luaL_error(L, "That object has no function %s.", name.c_str());
    std::vector<std::string> args;
    for (int i = 3; i <= lua_gettop(L); ++i) {
        if (lua_isnil(L, i)) {
            args.emplace_back("null");
        } else if (lua_isboolean(L, i)) {
            args.emplace_back(lua_toboolean(L, i) ? "true" : "false");
        } else {
            std::size_t n = 0;
            const char* s = luaL_tolstring(L, i, &n);
            args.emplace_back(s, n);
            lua_pop(L, 1);
        }
    }
    std::string error;
    const auto began = std::chrono::steady_clock::now();
    const auto result = unreal::call_function(*calls.reader, *e.process(), *calls.helper, *calls.pe, object, *function, args, &error);
    e.extendDeadline(std::chrono::steady_clock::now() - began);
    if (!result) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushlstring(L, result->data(), result->size());
    return 1;
}

// unreal.functions(object): a list of its functions' signatures.
int l_unrealFunctions(lua_State* L) {
    LuaEngine& e = engine(L);
    const Address object = unrealObjectArg(L, 1);
    const auto calls = needCalls(L);
    lua_newtable(L);
    int i = 0;
    for (const auto& f : unreal::functions_of(*calls.reader, *e.process(), *calls.pe, object)) {
        const std::string text = f.signature();
        lua_pushlstring(L, text.data(), text.size());
        lua_rawseti(L, -2, ++i);
    }
    return 1;
}

// unreal.position(): the player's x, y, z (centimetres; z is up).
int l_unrealPosition(lua_State* L) {
    LuaEngine& e = engine(L);
    const Address pawn = playerArg(L);
    const auto calls = needCalls(L);
    std::string error;
    const auto at = unreal::actor_location(*calls.reader, *e.process(), *calls.helper, *calls.pe, pawn, &error);
    if (!at) luaL_error(L, "%s", error.c_str());
    lua_pushnumber(L, at->x);
    lua_pushnumber(L, at->y);
    lua_pushnumber(L, at->z);
    return 3;
}

int teleportTo(lua_State* L, const unreal::Position& to) {
    LuaEngine& e = engine(L);
    const Address pawn = playerArg(L);
    const auto calls = needCalls(L);
    std::string error;
    if (!unreal::set_actor_location(*calls.reader, *e.process(), *calls.helper, *calls.pe, pawn, to, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

// unreal.teleport(x, y, z): moves the player there.
int l_unrealTeleport(lua_State* L) {
    return teleportTo(L, {luaL_checknumber(L, 1), luaL_checknumber(L, 2), luaL_checknumber(L, 3)});
}

// unreal.moveBy(dx, dy, dz): moves the player by that much.
int l_unrealMoveBy(lua_State* L) {
    LuaEngine& e = engine(L);
    const Address pawn = playerArg(L);
    const auto calls = needCalls(L);
    std::string error;
    auto at = unreal::actor_location(*calls.reader, *e.process(), *calls.helper, *calls.pe, pawn, &error);
    if (!at) luaL_error(L, "%s", error.c_str());
    at->x += luaL_checknumber(L, 1);
    at->y += luaL_checknumber(L, 2);
    at->z += luaL_checknumber(L, 3);
    return teleportTo(L, *at);
}

// unreal.level(): the loaded level's (world's) name.
int l_unrealLevel(lua_State* L) {
    unreal::Reader& reader = needReader(L);
    const std::string name = reader.world() ? reader.object_name(reader.world()) : std::string();
    lua_pushlstring(L, name.data(), name.size());
    return 1;
}

// unreal.fly(on [, throughWalls]): the player flies (or walks again), optionally through walls.
// unreal.flyVertical(direction): while flying, up (1) or down (-1) at the flying speed, or 0 to
// stop (the movement's vertical speed, written in memory; nothing runs in the game).
int l_unrealFlyVertical(lua_State* L) {
    LuaEngine& e = engine(L);
    const double direction = luaL_checknumber(L, 1);
    const Address pawn = playerArg(L);
    std::string error;
    if (!e.process() || !unreal::push_vertical(needReader(L), *e.process(), pawn, direction, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

int l_unrealFly(lua_State* L) {
    LuaEngine& e = engine(L);
    const bool on = lua_toboolean(L, 1);
    const bool walls = lua_toboolean(L, 2);
    const Address pawn = playerArg(L);
    const auto calls = needCalls(L);
    std::string error;
    if (!unreal::set_move_state(*calls.reader, *e.process(), *calls.helper, *calls.pe, pawn, {on, !walls}, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

// ---- Unity scenes ----

mono::Client& needUnity(lua_State* L) {
    std::string error;
    mono::Client* client = engine(L).host().monoClient(&error);
    if (!client) luaL_error(L, "%s", error.c_str());
    return *client;
}

void pushSceneNode(lua_State* L, const mono::SceneNode& n) {
    lua_newtable(L);
    lua_pushinteger(L, n.id);
    lua_setfield(L, -2, "id");
    lua_pushlstring(L, n.name.data(), n.name.size());
    lua_setfield(L, -2, "name");
    lua_pushboolean(L, n.active);
    lua_setfield(L, -2, "active");
    lua_pushinteger(L, n.children);
    lua_setfield(L, -2, "children");
    lua_pushlstring(L, n.scene.data(), n.scene.size());
    lua_setfield(L, -2, "scene");
}

int pushSceneNodes(lua_State* L, const std::optional<std::vector<mono::SceneNode>>& nodes, const std::string& error) {
    if (!nodes) luaL_error(L, "%s", error.c_str());
    lua_newtable(L);
    int i = 0;
    for (const auto& n : *nodes) {
        pushSceneNode(L, n);
        lua_rawseti(L, -2, ++i);
    }
    return 1;
}

// unity.scene(): the loaded scenes' top-level objects ({id=, name=, active=, children=, scene=}).
int l_unityScene(lua_State* L) {
    mono::Client& client = needUnity(L);
    std::string error;
    return pushSceneNodes(L, client.scene_roots(&error), error);
}

// unity.children(id): an object's children.
int l_unityChildren(lua_State* L) {
    mono::Client& client = needUnity(L);
    std::string error;
    return pushSceneNodes(L, client.scene_children(static_cast<std::int32_t>(luaL_checkinteger(L, 1)), &error), error);
}

// unity.all([levels]): every shown object down to `levels` (3) below the top, in one call.
int l_unityAll(lua_State* L) {
    mono::Client& client = needUnity(L);
    std::string error;
    const int levels = static_cast<int>(luaL_optinteger(L, 1, 3));
    return pushSceneNodes(L, client.scene_walk(levels, 4000, 250, &error), error);
}

// unity.player(): the player's object (as MMOD's map finds it), or nil, reason.
int l_unityPlayer(lua_State* L) {
    mono::Client& client = needUnity(L);
    std::string error;
    const auto node = client.scene_player(&error);
    if (!node) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    pushSceneNode(L, *node);
    return 1;
}

// unity.position(id): x, y, z of an object.
int l_unityPosition(lua_State* L) {
    mono::Client& client = needUnity(L);
    std::string error;
    const auto node = client.scene_object(static_cast<std::int32_t>(luaL_checkinteger(L, 1)), &error);
    if (!node) luaL_error(L, "%s", error.c_str());
    double x = 0, y = 0, z = 0;
    if (std::sscanf(node->position.c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3) luaL_error(L, "Can't read its position.");
    lua_pushnumber(L, x);
    lua_pushnumber(L, y);
    lua_pushnumber(L, z);
    return 3;
}

int unitySet(lua_State* L, const std::string& field, const std::string& value) {
    mono::Client& client = needUnity(L);
    std::string error;
    if (!client.scene_set(static_cast<std::int32_t>(luaL_checkinteger(L, 1)), field, value, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

// unity.setPosition(id, x, y, z) and unity.setActive(id, on).
int l_unitySetPosition(lua_State* L) {
    char text[96];
    std::snprintf(text, sizeof text, "%.9g,%.9g,%.9g", luaL_checknumber(L, 2), luaL_checknumber(L, 3), luaL_checknumber(L, 4));
    return unitySet(L, "position", text);
}
int l_unitySetActive(lua_State* L) {
    return unitySet(L, "active", lua_toboolean(L, 2) ? "1" : "0");
}

int l_unrealCharacterSpeed(lua_State* L) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    if (const auto speed = unreal::character_speed(reader, *e.process(), e.modules())) {
        lua_pushnumber(L, *speed);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

// Unlike setGameSpeed, no error when there's no character (a menu, loading): false and the reason,
// so a timer can keep trying.
int l_unrealSetCharacterSpeed(lua_State* L) {
    LuaEngine& e = engine(L);
    unreal::Reader& reader = needReader(L);
    const auto speed = static_cast<float>(luaL_checknumber(L, 1));
    std::string error;
    const std::string path(unreal::kCharacterSpeedPath);
    if (const auto at = resolveText(e, path, &error)) e.remember(*at, sizeof(float));
    if (!unreal::set_character_speed(reader, *e.process(), e.modules(), speed, &error)) {
        lua_pushboolean(L, false);
        lua_pushstring(L, error.c_str());
        return 2;
    }
    lua_pushboolean(L, true);
    return 1;
}

// ---- address list and structs ----

int listIndexArg(lua_State* L, int index, const std::vector<LuaListEntry>& list) {
    if (lua_isinteger(L, index)) {
        const lua_Integer i = lua_tointeger(L, index);
        if (i < 1 || i > static_cast<lua_Integer>(list.size())) {
            luaL_error(L, "The address list has %d entries; there's no entry %d.", static_cast<int>(list.size()),
                       static_cast<int>(i));
        }
        return static_cast<int>(i - 1);
    }
    const std::string wanted = lower(luaL_checkstring(L, index));
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (lower(list[i].description) == wanted) return static_cast<int>(i);
    }
    luaL_error(L, "There's no address list entry called '%s'.", lua_tostring(L, index));
    return -1;
}

void pushListValue(lua_State* L, const std::string& value) {
    if (value.empty()) {
        lua_pushnil(L);
        return;
    }
    lua_pushlstring(L, value.data(), value.size());
    if (lua_stringtonumber(L, value.c_str()) != 0) lua_remove(L, -2);  // a number when it is one
}

int l_listCount(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(engine(L).host().addressList().size()));
    return 1;
}

int l_listGet(lua_State* L) {
    const auto list = engine(L).host().addressList();
    const int i = listIndexArg(L, 1, list);
    const auto& entry = list[static_cast<std::size_t>(i)];
    lua_createtable(L, 0, 6);
    lua_pushinteger(L, i + 1);
    lua_setfield(L, -2, "index");
    lua_pushlstring(L, entry.description.data(), entry.description.size());
    lua_setfield(L, -2, "description");
    lua_pushlstring(L, entry.address.data(), entry.address.size());
    lua_setfield(L, -2, "address");
    lua_pushlstring(L, entry.type.data(), entry.type.size());
    lua_setfield(L, -2, "type");
    pushListValue(L, entry.value);
    lua_setfield(L, -2, "value");
    lua_pushboolean(L, entry.frozen);
    lua_setfield(L, -2, "frozen");
    return 1;
}

int l_listGetValue(lua_State* L) {
    const auto list = engine(L).host().addressList();
    pushListValue(L, list[static_cast<std::size_t>(listIndexArg(L, 1, list))].value);
    return 1;
}

int l_listSetValue(lua_State* L) {
    LuaEngine& e = engine(L);
    const auto list = e.host().addressList();
    const int i = listIndexArg(L, 1, list);
    std::string error;
    if (!e.host().setAddressValue(i, valueArg(L, 2), &error)) luaL_error(L, "%s", error.c_str());
    lua_pushboolean(L, true);
    return 1;
}

int l_listSetFrozen(lua_State* L) {
    LuaEngine& e = engine(L);
    const auto list = e.host().addressList();
    const int i = listIndexArg(L, 1, list);
    std::string error;
    if (!e.host().setAddressFrozen(i, lua_isnone(L, 2) || lua_toboolean(L, 2), &error)) luaL_error(L, "%s", error.c_str());
    lua_pushboolean(L, true);
    return 1;
}

// addressList.add(target, type, description) -> the new entry's index
int l_listAdd(lua_State* L) {
    LuaEngine& e = engine(L);
    std::string target;
    if (lua_isinteger(L, 1)) {
        target = hex(static_cast<Address>(lua_tointeger(L, 1)));
    } else {
        target = pathArg(L, 1);
    }
    const std::string type = lower(luaL_optstring(L, 2, ""));
    const std::string description = luaL_optstring(L, 3, target.c_str());
    std::string error;
    if (!e.host().addAddress(target, type, description, &error)) luaL_error(L, "%s", error.c_str());
    lua_pushinteger(L, static_cast<lua_Integer>(e.host().addressList().size()));
    return 1;
}

// readStruct(address, structName) -> {Field = value, ...}
int l_readStruct(lua_State* L) {
    const Address at = addressArg(L, 1);
    const char* name = luaL_checkstring(L, 2);
    const auto def = engine(L).host().structDef(name);
    if (!def) luaL_error(L, "There's no struct called '%s' in the Dissect tab.", name);
    const Snapshot snap = take_snapshot(needProcess(L), at, def->size);
    lua_createtable(L, 0, static_cast<int>(def->fields.size()));
    for (const auto& f : def->fields) {
        const auto bytes = snap.field_bytes(f);
        if (bytes.empty()) continue;
        if (f.pointer && bytes.size() >= 8) {
            Address v = 0;
            std::memcpy(&v, bytes.data(), 8);
            lua_pushinteger(L, static_cast<lua_Integer>(v));
        } else if (is_numeric(f.type) && bytes.size() >= fixed_size(f.type)) {
            switch (f.type) {
                case ValueType::Int8: { std::int8_t v; std::memcpy(&v, bytes.data(), 1); lua_pushinteger(L, v); break; }
                case ValueType::Bool: lua_pushboolean(L, static_cast<int>(bytes[0]) != 0); break;
                case ValueType::Int16: { std::int16_t v; std::memcpy(&v, bytes.data(), 2); lua_pushinteger(L, v); break; }
                case ValueType::Int32: { std::int32_t v; std::memcpy(&v, bytes.data(), 4); lua_pushinteger(L, v); break; }
                case ValueType::Int64: { std::int64_t v; std::memcpy(&v, bytes.data(), 8); lua_pushinteger(L, v); break; }
                case ValueType::Float: { float v; std::memcpy(&v, bytes.data(), 4); lua_pushnumber(L, v); break; }
                default: { double v; std::memcpy(&v, bytes.data(), 8); lua_pushnumber(L, v); break; }
            }
        } else {
            const std::string text = format_field(f, bytes);
            lua_pushlstring(L, text.data(), text.size());
        }
        lua_setfield(L, -2, f.name.c_str());
    }
    return 1;
}

// ---- timers, hotkeys, time ----

int checkedId(lua_State* L, const char* type) {
    return *static_cast<int*>(luaL_checkudata(L, 1, type));
}

void pushHandle(lua_State* L, int id, const char* type) {
    *static_cast<int*>(lua_newuserdatauv(L, sizeof(int), 0)) = id;
    luaL_setmetatable(L, type);
}

// createTimer(intervalMs, function) (either order) -> timer
int l_createTimer(lua_State* L) {
    if (lua_isfunction(L, 1)) lua_rotate(L, 1, 1);  // (function, ms) -> (ms, function)
    const auto ms = std::clamp<lua_Integer>(luaL_checkinteger(L, 1), 10, 3'600'000);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    pushHandle(L, engine(L).addTimer(ref, std::chrono::milliseconds(ms)), kTimerType);
    return 1;
}

int l_timerStop(lua_State* L) {
    engine(L).removeTimer(checkedId(L, kTimerType));
    return 0;
}

int l_timerIsActive(lua_State* L) {
    const int id = checkedId(L, kTimerType);
    lua_pushboolean(L, engine(L).hasTimer(id));
    return 1;
}

int l_timerSetInterval(lua_State* L) {
    const int id = checkedId(L, kTimerType);
    const auto ms = std::clamp<lua_Integer>(luaL_checkinteger(L, 2), 10, 3'600'000);
    engine(L).setTimerInterval(id, std::chrono::milliseconds(ms));
    return 0;
}

// createHotkey("Ctrl+F5", function [, {anywhere = true}]) -> hotkey. Hotkeys fire while the game
// has the keyboard focus; with anywhere, in any window.
// isKeyDown('Space'): whether that key (or 'Ctrl+Q' together) is held while the game is in front.
int l_isKeyDown(lua_State* L) {
    std::string error;
    const auto keys = parse_hotkey(luaL_checkstring(L, 1), &error);
    if (keys.empty()) luaL_error(L, "%s", error.c_str());
    lua_pushboolean(L, engine(L).keysHeldInGame(keys));
    return 1;
}

int l_createHotkey(lua_State* L) {
    if (lua_isfunction(L, 1)) {  // (function, keys, ...) -> (keys, function, ...)
        lua_pushvalue(L, 1);
        lua_remove(L, 1);
        lua_insert(L, 2);
    }
    const char* text = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    bool anywhere = false;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "anywhere");
        anywhere = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    std::string error;
    auto keys = parse_hotkey(text, &error);
    if (keys.empty()) luaL_error(L, "%s", error.c_str());
    lua_pushvalue(L, 2);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    pushHandle(L, engine(L).addHotkey(ref, std::move(keys), text, anywhere), kHotkeyType);
    return 1;
}

int l_hotkeyStop(lua_State* L) {
    engine(L).removeHotkey(checkedId(L, kHotkeyType));
    return 0;
}

// sleep(ms): counts towards the time limit (a loop of sleeps is stopped like any other loop).
int l_sleep(lua_State* L) {
    const auto ms = std::clamp<lua_Integer>(luaL_checkinteger(L, 1), 0, 2000);
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    enforceTimeLimit(L);
    return 0;
}

// setSpeed(x): the speedhack (the game's clocks run x times as fast; 1 = normal).
int l_setSpeed(lua_State* L) {
    needProcess(L);
    const double speed = luaL_checknumber(L, 1);
    std::string error;
    if (!engine(L).host().setClockSpeed(speed, &error)) luaL_error(L, "%s", error.c_str());
    lua_pushboolean(L, true);
    return 1;
}

int l_getSpeed(lua_State* L) {
    if (const auto speed = engine(L).host().clockSpeed()) {
        lua_pushnumber(L, *speed);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int l_getTickCount(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(GetTickCount64()));
    return 1;
}

int l_print(lua_State* L) {
    std::string text;
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i) {
        std::size_t len = 0;
        const char* s = luaL_tolstring(L, i, &len);
        if (i > 1) text += '\t';
        text.append(s, len);
        lua_pop(L, 1);
    }
    engine(L).printed(text);
    return 0;
}

// load() for text only (no precompiled chunks).
int l_load(lua_State* L) {
    std::size_t len = 0;
    const char* text = luaL_checklstring(L, 1, &len);
    const char* name = luaL_optstring(L, 2, "=(load)");
    if (luaL_loadbufferx(L, text, len, name, "t") != LUA_OK) {
        lua_pushnil(L);
        lua_insert(L, -2);
        return 2;
    }
    if (!lua_isnoneornil(L, 4)) {
        lua_pushvalue(L, 4);
        if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
    } else if (const std::string& owner = engine(L).currentOwner(); !owner.empty()) {
        // Like the script itself: its own globals, not the table every script shares.
        lua_getfield(L, LUA_REGISTRYINDEX, kEnvironments);
        lua_getfield(L, -1, owner.c_str());
        if (lua_istable(L, -1) && lua_setupvalue(L, -3, 1)) {
            lua_pop(L, 1);
        } else {
            lua_pop(L, 2);
        }
    }
    return 1;
}

int messageHandler(lua_State* L) {
    if (lua_type(L, 1) != LUA_TSTRING) {
        if (luaL_callmeta(L, 1, "__tostring") && lua_type(L, -1) == LUA_TSTRING) return 1;
        lua_pushfstring(L, "(error object is a %s value)", luaL_typename(L, 1));
    }
    return 1;
}

int toStringHelper(lua_State* L) {
    luaL_tolstring(L, 1, nullptr);
    return 1;
}

// tostring() of a value, protected (a broken __tostring can't escape).
std::string safeText(lua_State* L, int index) {
    index = lua_absindex(L, index);
    lua_pushcfunction(L, toStringHelper);
    lua_pushvalue(L, index);
    std::string out = "(can't be shown)";
    if (lua_pcall(L, 1, 1, 0) == LUA_OK) {
        std::size_t len = 0;
        if (const char* s = lua_tolstring(L, -1, &len)) out.assign(s, len);
    }
    lua_pop(L, 1);
    return out;
}

void timeLimitHook(lua_State* L, lua_Debug*) {
    enforceTimeLimit(L);
}

void enforceTimeLimit(lua_State* L) {
    LuaEngine& e = engine(L);
    if (e.killed() || e.pastDeadline()) {
        if (!e.killed()) {
            // From now on check every instruction (in this coroutine and the main one): the error
            // then also lands outside any pcall the script wraps around its loop, where it can't be
            // caught. call() puts the normal interval back.
            lua_sethook(L, timeLimitHook, LUA_MASKCOUNT, 1);
            lua_sethook(e.state(), timeLimitHook, LUA_MASKCOUNT, 1);
        }
        e.kill();
        const auto seconds = static_cast<double>(e.currentLimit().count()) / 1000.0;
        char message[96];
        std::snprintf(message, sizeof(message), "stopped: it ran for more than %g seconds (an endless loop?)", seconds);
        luaL_error(L, "%s", message);
    }
}

// Splits "Name:12: message" into 12 and "message".
int splitLine(std::string* message, const std::string& owner) {
    std::size_t p = std::string::npos;
    const std::string prefix = owner + ":";
    if (message->starts_with(prefix)) {
        p = prefix.size();
    } else if (const auto at = message->find(prefix); at != std::string::npos) {
        p = at + prefix.size();
    }
    if (p == std::string::npos) return 0;
    std::size_t q = p;
    while (q < message->size() && std::isdigit(static_cast<unsigned char>((*message)[q]))) ++q;
    if (q == p || q >= message->size() || (*message)[q] != ':') return 0;
    const int line = std::stoi(message->substr(p, q - p));
    if (p == prefix.size()) *message = trim(message->substr(q + 1));
    return line;
}

// The Lua side of the class-like helpers: memory(address) views.
const char* kPrelude = R"lua(
local Memory = {}
Memory.__index = Memory
function memory(address)
  local at, problem = getAddress(address)
  if not at then error(problem, 2) end
  return setmetatable({address = at}, Memory)
end
function Memory:at(offset) return memory(self.address + (offset or 0)) end
function Memory:read(valueType, offset) return readValue(self.address + (offset or 0), valueType) end
function Memory:write(valueType, offset, value) return writeValue(self.address + (offset or 0), valueType, value) end
for _, t in ipairs({"int8", "int16", "int32", "int64", "float", "double"}) do
  Memory[t] = function(self, offset) return self:read(t, offset) end
  Memory["set" .. t:sub(1, 1):upper() .. t:sub(2)] = function(self, offset, value) return self:write(t, offset, value) end
end
function Memory:pointer(offset) return readPointer(self.address + (offset or 0)) end
function Memory:follow(offset)
  local p = self:pointer(offset)
  if not p or p == 0 then return nil end
  return memory(p)
end
Memory.__tostring = function(self) return string.format("memory at 0x%X", self.address) end
)lua";

}  // namespace

// ---- hotkeys ----

namespace {

// Key names for hotkeys, lower case. The first name for a key is the one hotkey_name() writes.
// The punctuation keys are named after the US layout's key at that place.
const std::pair<const char*, int> kKeyNames[] = {
    {"ctrl", VK_CONTROL},   {"control", VK_CONTROL}, {"shift", VK_SHIFT},     {"alt", VK_MENU},
    {"space", VK_SPACE},    {"enter", VK_RETURN},    {"return", VK_RETURN},   {"tab", VK_TAB},
    {"esc", VK_ESCAPE},     {"escape", VK_ESCAPE},   {"backspace", VK_BACK},  {"insert", VK_INSERT},
    {"ins", VK_INSERT},     {"delete", VK_DELETE},   {"del", VK_DELETE},      {"home", VK_HOME},
    {"end", VK_END},        {"pageup", VK_PRIOR},    {"pagedown", VK_NEXT},   {"up", VK_UP},
    {"down", VK_DOWN},      {"left", VK_LEFT},       {"right", VK_RIGHT},     {"capslock", VK_CAPITAL},
    {"numpadadd", VK_ADD},  {"numpadsubtract", VK_SUBTRACT}, {"numpadmultiply", VK_MULTIPLY},
    {"numpaddivide", VK_DIVIDE}, {"numpaddecimal", VK_DECIMAL}, {"pause", VK_PAUSE},
    {"minus", VK_OEM_MINUS}, {"equals", VK_OEM_PLUS}, {"leftbracket", VK_OEM_4}, {"rightbracket", VK_OEM_6},
    {"backslash", VK_OEM_5}, {"semicolon", VK_OEM_1}, {"quote", VK_OEM_7}, {"comma", VK_OEM_COMMA},
    {"period", VK_OEM_PERIOD}, {"slash", VK_OEM_2}, {"backtick", VK_OEM_3},
};

// Controller buttons: "Pad A" and so on (bits of pad_buttons()). The first name for a button is
// the one hotkey_name() writes.
const std::pair<const char*, int> kPadNames[] = {
    {"Pad A", 12},    {"Pad B", 13},     {"Pad X", 14},     {"Pad Y", 15},      {"Pad LB", 8},
    {"Pad RB", 9},    {"Pad LT", 16},    {"Pad RT", 17},    {"Pad Back", 5},    {"Pad View", 5},
    {"Pad Start", 4}, {"Pad Menu", 4},   {"Pad LS", 6},     {"Pad RS", 7},      {"Pad Up", 0},
    {"Pad Down", 1},  {"Pad Left", 2},   {"Pad Right", 3},
};

// "pageup" -> "PageUp": the written form of a key's first name.
std::string displayName(const char* name) {
    static const std::pair<const char*, const char*> kCased[] = {
        {"pageup", "PageUp"}, {"pagedown", "PageDown"}, {"capslock", "CapsLock"}, {"numpadadd", "NumpadAdd"},
        {"numpadsubtract", "NumpadSubtract"}, {"numpadmultiply", "NumpadMultiply"}, {"numpaddivide", "NumpadDivide"},
        {"numpaddecimal", "NumpadDecimal"}, {"leftbracket", "LeftBracket"}, {"rightbracket", "RightBracket"},
    };
    for (const auto& [from, to] : kCased) {
        if (std::string_view(name) == from) return to;
    }
    std::string out = name;
    out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

}  // namespace

std::string hotkey_name(const std::vector<int>& keys) {
    std::vector<int> order;
    for (const int modifier : {VK_CONTROL, VK_SHIFT, VK_MENU}) {
        if (std::find(keys.begin(), keys.end(), modifier) != keys.end()) order.push_back(modifier);
    }
    for (const int k : keys) {
        if (std::find(order.begin(), order.end(), k) == order.end()) order.push_back(k);
    }
    std::string out;
    for (const int k : order) {
        std::string name;
        if ((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9')) {
            name = std::string(1, static_cast<char>(k));
        } else if (k >= VK_F1 && k <= VK_F24) {
            name = "F" + std::to_string(k - VK_F1 + 1);
        } else if (k >= VK_NUMPAD0 && k <= VK_NUMPAD9) {
            name = "Numpad" + std::to_string(k - VK_NUMPAD0);
        } else if (is_pad_key(k)) {
            for (const auto& [n, bit] : kPadNames) {
                if (kPadKeyBase + bit == k) {
                    name = n;
                    break;
                }
            }
        } else {
            for (const auto& [n, code] : kKeyNames) {
                if (code == k) {
                    name = displayName(n);
                    break;
                }
            }
        }
        if (name.empty()) return {};
        if (!out.empty()) out += '+';
        out += name;
    }
    return out;
}

std::vector<int> parse_hotkey(std::string_view text, std::string* error) {
    const auto& kNames = kKeyNames;
    std::vector<int> keys;
    std::size_t start = 0;
    const std::string all(text);
    while (start <= all.size()) {
        const std::size_t plus = all.find('+', start);
        const std::string part = lower(trim(all.substr(start, plus == std::string::npos ? std::string::npos : plus - start)));
        start = plus == std::string::npos ? all.size() + 1 : plus + 1;
        if (part.empty()) continue;
        int vk = 0;
        for (const auto& [name, code] : kNames) {
            if (part == name) vk = code;
        }
        if (!vk && part.size() == 1 && std::isalnum(static_cast<unsigned char>(part[0]))) {
            vk = std::toupper(static_cast<unsigned char>(part[0]));  // 'A'..'Z', '0'..'9'
        }
        if (!vk && part.size() >= 2 && part[0] == 'f' && std::isdigit(static_cast<unsigned char>(part[1]))) {
            const int n = std::atoi(part.c_str() + 1);
            if (n >= 1 && n <= 24) vk = VK_F1 + n - 1;
        }
        if (!vk && part.starts_with("pad")) {
            std::string compact;  // "pad a" or "pada"
            for (const char c : part) {
                if (c != ' ') compact += c;
            }
            for (const auto& [name, bit] : kPadNames) {
                std::string n = lower(name);
                n.erase(std::remove(n.begin(), n.end(), ' '), n.end());
                if (compact == n) vk = kPadKeyBase + bit;
            }
        }
        if (!vk && part.starts_with("numpad") && part.size() == 7 && std::isdigit(static_cast<unsigned char>(part[6]))) {
            vk = VK_NUMPAD0 + (part[6] - '0');
        }
        if (!vk) {
            if (error) {
                *error = "Unknown key '" + part + "' in '" + all +
                         "'. Use names like F5, Ctrl+Shift+H, Numpad1, Insert, PageUp, Space, Minus, Comma, or controller "
                         "buttons like Pad Back+Pad A (A, B, X, Y, LB, RB, LT, RT, Back, Start, LS, RS, Up, Down, Left, Right).";
            }
            return {};
        }
        keys.push_back(vk);
    }
    if (keys.empty() && error) *error = "No keys given for the hotkey.";
    return keys;
}

// ---- LuaEngine ------------------------------------------------------------------------------

HelperConnection* LuaEngine::unrealCalls(const unreal::ProcessEventInfo** pe, std::string* error) {
    if (!process_ || !reader_) {
        *error = "This isn't an Unreal Engine game (or MMOD hasn't recognised it yet).";
        return nullptr;
    }
    if (!processEvent_ || processEventPid_ != process_->pid()) {
        processEvent_ = unreal::find_process_event(*reader_, *process_, error);
        if (!processEvent_) return nullptr;
        processEventPid_ = process_->pid();
        unrealHelper_.reset();
    }
    if (!unrealHelper_ || !unrealHelper_->ping()) {
        unrealHelper_ = HelperConnection::load(*process_, modules_, host_.helperDll(), error);
        if (!unrealHelper_) return nullptr;
    }
    *pe = &*processEvent_;
    return unrealHelper_.get();
}

LuaEngine::LuaEngine(LuaHost& host) : host_(host) {
    static_assert(sizeof(Budget) == 2 * sizeof(std::size_t));
    L_ = lua_newstate(limitedAlloc, &budget_);
    if (!L_) throw std::bad_alloc();
    *static_cast<LuaEngine**>(lua_getextraspace(L_)) = this;
    lua_atpanic(L_, [](lua_State* L) -> int {
        const char* message = lua_tostring(L, -1);
        throw std::runtime_error(std::string("Lua: ") + (message ? message : "unprotected error"));
    });

    // A safe subset of the standard library: no io, os.execute, package/require or debug.
    const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},       {LUA_STRLIBNAME, luaopen_string},
                             {LUA_TABLIBNAME, luaopen_table}, {LUA_MATHLIBNAME, luaopen_math},
                             {LUA_UTF8LIBNAME, luaopen_utf8}, {LUA_COLIBNAME, luaopen_coroutine},
                             {LUA_OSLIBNAME, luaopen_os}};
    for (const auto& lib : libs) {
        luaL_requiref(L_, lib.name, lib.func, 1);
        lua_pop(L_, 1);
    }
    // os: only the clock and dates.
    lua_getglobal(L_, "os");
    lua_createtable(L_, 0, 4);
    for (const char* keep : {"clock", "time", "date", "difftime"}) {
        lua_getfield(L_, -2, keep);
        lua_setfield(L_, -2, keep);
    }
    lua_setglobal(L_, "os");
    lua_pop(L_, 1);
    for (const char* remove : {"dofile", "loadfile"}) {
        lua_pushnil(L_);
        lua_setglobal(L_, remove);
    }

    const luaL_Reg globals[] = {
        {"print", safe<l_print>},
        {"load", safe<l_load>},
        {"isAttached", safe<l_isAttached>},
        {"getProcessName", safe<l_getProcessName>},
        {"getProcessId", safe<l_getProcessId>},
        {"getModule", safe<l_getModule>},
        {"getModules", safe<l_getModules>},
        {"getAddress", safe<l_getAddress>},
        {"allocateMemory", safe<l_allocateMemory>},
        {"freeMemory", safe<l_freeMemory>},
        {"readByte", safe<readT<std::uint8_t>>},
        {"readSmallInteger", safe<readT<std::int16_t>>},
        {"readShort", safe<readT<std::int16_t>>},
        {"readInteger", safe<readT<std::int32_t>>},
        {"readQword", safe<readT<std::int64_t>>},
        {"readPointer", safe<readT<std::uint64_t>>},
        {"readFloat", safe<readT<float>>},
        {"readDouble", safe<readT<double>>},
        {"readInt8", safe<readT<std::int8_t>>},
        {"readInt16", safe<readT<std::int16_t>>},
        {"readInt32", safe<readT<std::int32_t>>},
        {"readInt64", safe<readT<std::int64_t>>},
        {"writeByte", safe<writeT<std::uint8_t>>},
        {"writeSmallInteger", safe<writeT<std::int16_t>>},
        {"writeShort", safe<writeT<std::int16_t>>},
        {"writeInteger", safe<writeT<std::int32_t>>},
        {"writeQword", safe<writeT<std::int64_t>>},
        {"writePointer", safe<writeT<std::uint64_t>>},
        {"writeFloat", safe<writeT<float>>},
        {"writeDouble", safe<writeT<double>>},
        {"writeInt8", safe<writeT<std::int8_t>>},
        {"writeInt16", safe<writeT<std::int16_t>>},
        {"writeInt32", safe<writeT<std::int32_t>>},
        {"writeInt64", safe<writeT<std::int64_t>>},
        {"readValue", safe<l_readValue>},
        {"writeValue", safe<l_writeValue>},
        {"readBytes", safe<l_readBytes>},
        {"writeBytes", safe<l_writeBytes>},
        {"readString", safe<l_readString>},
        {"writeString", safe<l_writeString>},
        {"aobScan", safe<l_aobScan>},
        {"aobScanModule", safe<l_aobScanModule>},
        {"autoAssemble", safe<l_autoAssemble>},
        {"assemble", safe<l_assemble>},
        {"disassemble", safe<l_disassemble>},
        {"readStruct", safe<l_readStruct>},
        {"createTimer", safe<l_createTimer>},
        {"createHotkey", safe<l_createHotkey>},
        {"isKeyDown", safe<l_isKeyDown>},
        {"sleep", safe<l_sleep>},
        {"getTickCount", safe<l_getTickCount>},
        {"setSpeed", safe<l_setSpeed>},
        {"getSpeed", safe<l_getSpeed>},
        {"speedhack_setSpeed", safe<l_setSpeed>},  // Cheat Engine's names
        {"speedhack_getSpeed", safe<l_getSpeed>},
    };
    lua_pushglobaltable(L_);
    for (const auto& f : globals) {
        lua_pushcfunction(L_, f.func);
        lua_setfield(L_, -2, f.name);
    }
    lua_pop(L_, 1);

    const luaL_Reg scanFunctions[] = {{"first", safe<l_scanFirst>}, {"next", safe<l_scanNext>},
                                      {"results", safe<l_scanResults>}, {"count", safe<l_scanCount>},
                                      {"reset", safe<l_scanReset>},  {nullptr, nullptr}};
    luaL_newlib(L_, scanFunctions);
    lua_setglobal(L_, "scan");

    const luaL_Reg unrealFunctions[] = {
        {"isUnreal", safe<l_unrealIsUnreal>}, {"read", safe<l_unrealRead>},       {"write", safe<l_unrealWrite>},
        {"object", safe<l_unrealObject>},     {"address", safe<l_unrealAddress>}, {"find", safe<l_unrealFind>},
        {"instances", safe<l_unrealInstances>},
        {"fields", safe<l_unrealFields>},     {"gameSpeed", safe<l_unrealGameSpeed>},
        {"setGameSpeed", safe<l_unrealSetGameSpeed>}, {"characterSpeed", safe<l_unrealCharacterSpeed>},
        {"setCharacterSpeed", safe<l_unrealSetCharacterSpeed>}, {"console", safe<l_unrealConsole>},
        {"call", safe<l_unrealCall>}, {"functions", safe<l_unrealFunctions>}, {"position", safe<l_unrealPosition>},
        {"teleport", safe<l_unrealTeleport>}, {"moveBy", safe<l_unrealMoveBy>}, {"fly", safe<l_unrealFly>}, {"flyVertical", safe<l_unrealFlyVertical>}, {"level", safe<l_unrealLevel>},
        {nullptr, nullptr}};
    luaL_newlib(L_, unrealFunctions);
    lua_setglobal(L_, "unreal");

    const luaL_Reg unityFunctions[] = {{"scene", safe<l_unityScene>},           {"children", safe<l_unityChildren>},
                                    {"all", safe<l_unityAll>},               {"player", safe<l_unityPlayer>},
                                       {"position", safe<l_unityPosition>},     {"setPosition", safe<l_unitySetPosition>},
                                       {"setActive", safe<l_unitySetActive>},   {nullptr, nullptr}};
    luaL_newlib(L_, unityFunctions);
    lua_setglobal(L_, "unity");

    const luaL_Reg monoFunctions[] = {
        {"isMono", safe<l_monoIsMono>},       {"connect", safe<l_monoConnect>},   {"find", safe<l_monoFind>},
        {"classes", safe<l_monoClasses>},     {"address", safe<l_monoAddress>},   {"read", safe<l_monoRead>},
        {"write", safe<l_monoWrite>},         {"instances", safe<l_monoInstances>}, {"method", safe<l_monoMethod>},
        {"methodAt", safe<l_monoMethodAt>},   {"source", safe<l_monoSource>},   {"rename", safe<l_monoRename>},
        {"call", safe<l_monoCall>},          {"callOn", safe<l_monoCallOn>},
        {nullptr, nullptr}};
    luaL_newlib(L_, monoFunctions);
    lua_setglobal(L_, "mono");
    lua_register(L_, "decompile", safe<l_decompile>);
    lua_register(L_, "findReferences", safe<l_findReferences>);
    lua_register(L_, "findStrings", safe<l_findStrings>);

    const luaL_Reg listFunctions[] = {{"count", safe<l_listCount>},         {"get", safe<l_listGet>},
                                      {"getValue", safe<l_listGetValue>},   {"setValue", safe<l_listSetValue>},
                                      {"setFrozen", safe<l_listSetFrozen>}, {"add", safe<l_listAdd>},
                                      {nullptr, nullptr}};
    luaL_newlib(L_, listFunctions);
    lua_setglobal(L_, "addressList");

    // Object types.
    luaL_newmetatable(L_, kUnrealType);
    const luaL_Reg proxy[] = {{"__index", safe<l_proxyIndex>}, {"__newindex", safe<l_proxyNewIndex>},
                              {"__len", safe<l_proxyLen>},     {"__tostring", safe<l_proxyToString>},
                              {nullptr, nullptr}};
    luaL_setfuncs(L_, proxy, 0);
    lua_pop(L_, 1);

    luaL_newmetatable(L_, kTimerType);
    const luaL_Reg timer[] = {{"stop", safe<l_timerStop>}, {"isActive", safe<l_timerIsActive>},
                              {"setInterval", safe<l_timerSetInterval>}, {nullptr, nullptr}};
    luaL_newlib(L_, timer);
    lua_setfield(L_, -2, "__index");
    lua_pop(L_, 1);

    luaL_newmetatable(L_, kHotkeyType);
    const luaL_Reg hotkey[] = {{"stop", safe<l_hotkeyStop>}, {nullptr, nullptr}};
    luaL_newlib(L_, hotkey);
    lua_setfield(L_, -2, "__index");
    lua_pop(L_, 1);

    lua_newtable(L_);
    lua_setfield(L_, LUA_REGISTRYINDEX, kEnvironments);

    if (luaL_loadbufferx(L_, kPrelude, std::strlen(kPrelude), "=MMOD", "t") != LUA_OK || lua_pcall(L_, 0, 0, 0) != LUA_OK) {
        const std::string message = lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "prelude failed";
        lua_close(L_);
        throw std::logic_error("Lua prelude: " + message);
    }

    lua_sethook(L_, timeLimitHook, LUA_MASKCOUNT, 10'000);
}

LuaEngine::~LuaEngine() {
    lua_close(L_);
}

void LuaEngine::setTarget(Process* process, const ModuleMap& modules, std::shared_ptr<unreal::Reader> reader,
                          std::shared_ptr<AutoAssembler> assembler) {
    if (process != process_) {
        // If the game has closed, there's nothing for onDisable() to put back (and it would only
        // fail): just stop the scripts.
        stopAll(process_ == nullptr || process_->is_running());
        journals_.clear();  // they belong to the old game
        scanner_ = process ? std::make_unique<Scanner>(*process) : nullptr;
    }
    process_ = process;
    modules_ = modules;
    reader_ = std::move(reader);
    assembler_ = std::move(assembler);
}

void LuaEngine::setModules(const ModuleMap& modules) {
    modules_ = modules;
}

void LuaEngine::pushEnvironment(const std::string& owner, bool fresh) {
    lua_getfield(L_, LUA_REGISTRYINDEX, kEnvironments);
    lua_getfield(L_, -1, owner.c_str());
    if (fresh || !lua_istable(L_, -1)) {
        lua_pop(L_, 1);
        // The owner's own globals; MMOD's functions and the standard library are found through _G.
        lua_newtable(L_);
        lua_createtable(L_, 0, 1);
        lua_pushglobaltable(L_);
        lua_setfield(L_, -2, "__index");
        lua_setmetatable(L_, -2);
        lua_pushvalue(L_, -1);
        lua_setfield(L_, -3, owner.c_str());
    }
    lua_remove(L_, -2);
}

void LuaEngine::dropEnvironment(const std::string& owner) {
    lua_getfield(L_, LUA_REGISTRYINDEX, kEnvironments);
    lua_pushnil(L_);
    lua_setfield(L_, -2, owner.c_str());
    lua_pop(L_, 1);
}

LuaResult LuaEngine::run(std::string_view code, const std::string& owner, bool console) {
    if (console) {
        consoles_.insert(owner);
    } else {
        stop(owner);  // its previous run's timers, hotkeys and onDisable
    }
    const std::string chunk = "=" + owner;
    int status = LUA_ERRSYNTAX;
    if (console) {
        // An expression shows its value: try "return <code>" first.
        const std::string expression = "return " + std::string(code);
        status = luaL_loadbufferx(L_, expression.data(), expression.size(), chunk.c_str(), "t");
        if (status != LUA_OK) lua_pop(L_, 1);
    }
    if (status != LUA_OK) status = luaL_loadbufferx(L_, code.data(), code.size(), chunk.c_str(), "t");
    if (status != LUA_OK) {
        LuaResult r;
        r.error = lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "can't be loaded";
        r.line = splitLine(&r.error, owner);
        lua_pop(L_, 1);
        return r;
    }
    pushEnvironment(owner, !console);
    lua_setupvalue(L_, -2, 1);  // _ENV
    LuaResult r = call(0, owner, runLimit_, console);
    if (!console) {
        if (r.ok) {
            running_.insert(owner);
        } else {
            // A failed run leaves nothing running (what it wrote before the error stays, for undo()).
            stopCallbacks(owner);
            dropEnvironment(owner);
        }
    }
    return r;
}

LuaResult LuaEngine::check(std::string_view code, const std::string& owner) {
    LuaResult r;
    lua_State* L = luaL_newstate();
    const std::string chunk = "=" + owner;
    if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") == LUA_OK) {
        r.ok = true;
    } else {
        r.error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "can't be loaded";
        r.line = splitLine(&r.error, owner);
    }
    lua_close(L);
    return r;
}

LuaResult LuaEngine::call(int nargs, const std::string& owner, std::chrono::milliseconds limit, bool keepValues) {
    LuaResult r;
    const int fn = lua_gettop(L_) - nargs;
    lua_pushcfunction(L_, messageHandler);
    lua_insert(L_, fn);
    // Save the state of an outer run (a script can't nest runs today, but keep it correct).
    const std::string previousOwner = current_;
    auto* const previousOutput = output_;
    const auto previousDeadline = deadline_;
    const auto previousHardDeadline = hardDeadline_;
    const bool previousKilled = killed_;
    const auto previousLimit = limit_;
    current_ = owner;
    output_ = &r.output;
    limit_ = limit;
    const auto now = std::chrono::steady_clock::now();
    deadline_ = now + limit;
    hardDeadline_ = now + limit * 6;
    killed_ = false;
    const int status = lua_pcall(L_, nargs, keepValues ? LUA_MULTRET : 0, fn);
    const bool wasKilled = killed_;
    if (wasKilled && !previousKilled) lua_sethook(L_, timeLimitHook, LUA_MASKCOUNT, 10'000);
    current_ = previousOwner;
    output_ = previousOutput;
    deadline_ = previousDeadline;
    hardDeadline_ = previousHardDeadline;
    killed_ = previousKilled;
    limit_ = previousLimit;
    if (status == LUA_OK) {
        r.ok = true;
        for (int i = fn + 1; i <= lua_gettop(L_); ++i) r.values.push_back(safeText(L_, i));
    } else if (status == LUA_ERRMEM) {
        r.error = "stopped: it needed more than " + std::to_string(budget_.limit >> 20) +
                  " MB of memory (scripts share that much)";
    } else {
        r.error = lua_tostring(L_, -1) ? lua_tostring(L_, -1) : "unknown error";
        r.line = splitLine(&r.error, owner);
        if (wasKilled && r.error.find("stopped:") == std::string::npos) {
            // The limit hit again while handling the error (e.g. inside a __tostring).
            char message[96];
            std::snprintf(message, sizeof(message), "stopped: it ran for more than %g seconds (an endless loop?)",
                          static_cast<double>(limit.count()) / 1000.0);
            r.error = message;
        }
    }
    lua_settop(L_, fn - 1);
    if (status == LUA_ERRMEM) lua_gc(L_, LUA_GCCOLLECT);  // give back what the failed run held
    return r;
}

void LuaEngine::runCallback(int function, const std::string& owner, const std::string& what) {
    lua_rawgeti(L_, LUA_REGISTRYINDEX, function);
    const LuaResult r = call(0, owner, callbackLimit_, false);
    if (!r.ok) {
        lastCallbackFailed_ = true;
        host_.print(owner, "Error in " + what + (r.line > 0 ? " (line " + std::to_string(r.line) + ")" : "") + ": " +
                               r.error + ". It was stopped.");
    }
}

void LuaEngine::stop(const std::string& owner, bool callOnDisable) {
    // Its onDisable(), if it has one (looked up in its own globals only).
    lua_getfield(L_, LUA_REGISTRYINDEX, kEnvironments);
    lua_getfield(L_, -1, owner.c_str());
    if (callOnDisable && lua_istable(L_, -1)) {
        lua_pushstring(L_, "onDisable");
        lua_rawget(L_, -2);
        if (lua_isfunction(L_, -1)) {
            const LuaResult r = call(0, owner, callbackLimit_, false);
            if (!r.ok) {
                host_.print(owner, "Error in onDisable" + (r.line > 0 ? " (line " + std::to_string(r.line) + ")" : "") +
                                       ": " + r.error);
            }
        } else {
            lua_pop(L_, 1);
        }
    }
    lua_pop(L_, 2);
    stopCallbacks(owner);
    running_.erase(owner);
    if (!consoles_.contains(owner)) dropEnvironment(owner);
}

void LuaEngine::stopAll(bool callOnDisable) {
    std::set<std::string> owners(consoles_);
    for (const auto& [id, t] : timers_) owners.insert(t.owner);
    for (const auto& [id, h] : hotkeys_) owners.insert(h.owner);
    lua_getfield(L_, LUA_REGISTRYINDEX, kEnvironments);
    lua_pushnil(L_);
    while (lua_next(L_, -2) != 0) {
        if (lua_type(L_, -2) == LUA_TSTRING) owners.insert(lua_tostring(L_, -2));
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);
    for (const auto& owner : owners) stop(owner, callOnDisable);
}

void LuaEngine::stopCallbacks(const std::string& owner) {
    for (auto it = timers_.begin(); it != timers_.end();) {
        if (it->second.owner == owner) {
            luaL_unref(L_, LUA_REGISTRYINDEX, it->second.function);
            it = timers_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = hotkeys_.begin(); it != hotkeys_.end();) {
        if (it->second.owner == owner) {
            luaL_unref(L_, LUA_REGISTRYINDEX, it->second.function);
            it = hotkeys_.erase(it);
        } else {
            ++it;
        }
    }
}

std::string LuaEngine::undo(const std::string& owner) {
    stop(owner);
    const auto it = journals_.find(owner);
    if (it == journals_.end() || !process_) return "Stopped " + owner + "; it hadn't changed anything.";
    Journal journal = std::move(it->second);
    journals_.erase(it);
    std::vector<std::string> done;
    for (auto a = journal.actions.rbegin(); a != journal.actions.rend(); ++a) (*a)();
    if (!journal.actions.empty()) done.push_back("undid " + std::to_string(journal.actions.size()) + " address list change(s)");
    int scripts = 0;
    for (auto s = journal.scripts.rbegin(); s != journal.scripts.rend(); ++s) {
        if (assembler_ && assembler_->run(s->second, ScriptSection::Disable, s->first).ok) ++scripts;
    }
    if (scripts > 0) done.push_back("disabled " + std::to_string(scripts) + " Auto Assembler script(s)");
    int restored = 0;
    for (auto w = journal.writes.rbegin(); w != journal.writes.rend(); ++w) {
        // Inside a module (code or its data): write the way code patches are written.
        const bool inModule = modules_.find(w->address) != nullptr;
        const bool ok = inModule ? write_code(*process_, w->address, w->original.data(), w->original.size())
                                 : process_->write(w->address, w->original.data(), w->original.size());
        if (ok) ++restored;
    }
    if (restored > 0) done.push_back("put back " + std::to_string(restored) + " changed place(s)");
    int freed = 0;
    for (const auto& [a, size] : journal.allocations) freed += process_->free(a) ? 1 : 0;
    if (freed > 0) done.push_back("freed " + std::to_string(freed) + " allocation(s)");
    std::string text = "Stopped " + owner;
    for (std::size_t i = 0; i < done.size(); ++i) text += (i + 1 == done.size() && i > 0 ? " and " : ", ") + done[i];
    return text + ".";
}

bool LuaEngine::isActive(const std::string& owner) const {
    for (const auto& [id, t] : timers_) {
        if (t.owner == owner) return true;
    }
    for (const auto& [id, h] : hotkeys_) {
        if (h.owner == owner) return true;
    }
    return false;
}

std::vector<std::string> LuaEngine::activeOwners() const {
    std::set<std::string> owners;
    for (const auto& [id, t] : timers_) owners.insert(t.owner);
    for (const auto& [id, h] : hotkeys_) owners.insert(h.owner);
    return {owners.begin(), owners.end()};
}

std::size_t LuaEngine::changedPlaces(const std::string& owner) const {
    const auto it = journals_.find(owner);
    return it == journals_.end() ? 0 : it->second.writes.size();
}

bool LuaEngine::update() {
    bool ran = false;
    const auto now = std::chrono::steady_clock::now();
    std::vector<int> due;
    for (const auto& [id, t] : timers_) {
        if (t.next <= now) due.push_back(id);
    }
    for (const int id : due) {
        const auto it = timers_.find(id);
        if (it == timers_.end()) continue;  // stopped by an earlier callback
        it->second.next = std::max(it->second.next + it->second.interval, now);
        const int function = it->second.function;
        const std::string owner = it->second.owner;
        lastCallbackFailed_ = false;
        runCallback(function, owner, "a timer");
        if (lastCallbackFailed_) removeTimer(id);
        ran = true;
    }
    std::vector<int> pressed;
    const bool focused = hotkeys_.empty() ? false : gameFocused_ ? gameFocused_() : gameHasFocus();
    for (auto& [id, h] : hotkeys_) {
        bool down = !h.keys.empty();
        for (const int key : h.keys) {
            down = down && (keyDown_ ? keyDown_(key) : key_held(key));
        }
        if (down && !h.wasDown && (h.anywhere || focused)) pressed.push_back(id);
        h.wasDown = down;
    }
    for (const int id : pressed) {
        const auto it = hotkeys_.find(id);
        if (it == hotkeys_.end()) continue;
        const int function = it->second.function;
        const std::string owner = it->second.owner;
        const std::string what = "the hotkey " + it->second.text;
        lastCallbackFailed_ = false;
        runCallback(function, owner, what);
        if (lastCallbackFailed_) removeHotkey(id);
        ran = true;
    }
    return ran;
}

void LuaEngine::remember(Address address, std::size_t size) {
    if (current_.empty() || !process_ || size == 0) return;
    Journal& j = journals_[current_];
    for (const auto& w : j.writes) {
        if (w.address == address && w.original.size() == size) return;  // the oldest value is kept
    }
    if (j.writes.size() >= kMaxJournal) return;
    std::vector<std::uint8_t> original(size);
    if (process_->read(address, original.data(), size) == size) j.writes.push_back({address, std::move(original)});
}

bool LuaEngine::write(Address address, const void* data, std::size_t size, bool code) {
    if (!process_) return false;
    remember(address, size);
    return code ? write_code(*process_, address, data, size) : process_->write(address, data, size);
}

void LuaEngine::noteAllocation(Address address, std::size_t size) {
    if (!current_.empty()) journals_[current_].allocations.emplace_back(address, size);
}

void LuaEngine::forgetAllocation(Address address) {
    std::size_t size = 0;
    for (auto& [owner, journal] : journals_) {
        for (const auto& [a, s] : journal.allocations) {
            if (a == address) size = s;
        }
        std::erase_if(journal.allocations, [&](const auto& a) { return a.first == address; });
    }
    if (size == 0) return;
    for (auto& [owner, journal] : journals_) {
        std::erase_if(journal.writes, [&](const auto& w) { return w.address >= address && w.address < address + size; });
    }
}

void LuaEngine::addUndoAction(std::function<void()> action) {
    if (!current_.empty()) journals_[current_].actions.push_back(std::move(action));
}

bool LuaEngine::hasChanges(const std::string& owner) const {
    const auto it = journals_.find(owner);
    return it != journals_.end() && (!it->second.writes.empty() || !it->second.allocations.empty() ||
                                     !it->second.scripts.empty() || !it->second.actions.empty());
}

void LuaEngine::noteScript(const std::string& name, const std::string& text, bool enabled) {
    if (current_.empty()) return;
    auto& scripts = journals_[current_].scripts;
    std::erase_if(scripts, [&](const auto& s) { return s.first == name; });
    if (enabled) scripts.emplace_back(name, text);
}

void LuaEngine::printed(const std::string& text) {
    if (output_ && output_->size() < kMaxOutputLines) output_->push_back(text);
    host_.print(current_, text);
}

int LuaEngine::addTimer(int function, std::chrono::milliseconds interval) {
    const int id = nextId_++;
    timers_[id] = Timer{id, current_, function, interval, std::chrono::steady_clock::now() + interval};
    return id;
}

int LuaEngine::addHotkey(int function, std::vector<int> keys, std::string text, bool anywhere) {
    const int id = nextId_++;
    hotkeys_[id] = Hotkey{id, current_, function, std::move(keys), std::move(text), true, anywhere};
    return id;
}

bool LuaEngine::keysHeldInGame(const std::vector<int>& keys) const {
    if (keys.empty() || !(gameFocused_ ? gameFocused_() : gameHasFocus())) return false;
    for (const int key : keys) {
        if (!(keyDown_ ? keyDown_(key) : key_held(key))) return false;
    }
    return true;
}

bool LuaEngine::gameHasFocus() const {
    if (!process_) return false;
    DWORD pid = 0;
    const HWND window = GetForegroundWindow();
    return window && GetWindowThreadProcessId(window, &pid) && pid == process_->pid();
}

bool LuaEngine::removeTimer(int id) {
    const auto it = timers_.find(id);
    if (it == timers_.end()) return false;
    luaL_unref(L_, LUA_REGISTRYINDEX, it->second.function);
    timers_.erase(it);
    return true;
}

bool LuaEngine::removeHotkey(int id) {
    const auto it = hotkeys_.find(id);
    if (it == hotkeys_.end()) return false;
    luaL_unref(L_, LUA_REGISTRYINDEX, it->second.function);
    hotkeys_.erase(it);
    return true;
}

void LuaEngine::setTimerInterval(int id, std::chrono::milliseconds interval) {
    if (const auto it = timers_.find(id); it != timers_.end()) {
        it->second.interval = interval;
        it->second.next = std::chrono::steady_clock::now() + interval;
    }
}

}  // namespace mmod::scripting
