#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <mmod/core/pointer.hpp>
#include <mmod/core/value.hpp>

namespace mmod::trainer {

// What a standalone trainer does: a list of cheats for one game, each switched on and off with a
// checkbox or a hotkey. MMOD writes it (File > Export trainer); MMOD-Trainer.exe runs it.
// One value a Value cheat keeps: where (a module offset, optionally with a pointer chain), the type
// and the bytes kept there.
struct HeldValue {
    PointerPath path;
    ValueType type = ValueType::Int32;
    std::vector<std::uint8_t> bytes;
    // Put back what was there before when the cheat is switched off (e.g. gravity for "Fly");
    // otherwise the value is just no longer kept (e.g. health stays where it is).
    bool restore = false;
    // Its name in the trainer (the address list description, e.g. "Fly: extra jumps").
    std::string label;
    // The player may type another value for it in the trainer (numbers only).
    bool editable = false;
    // More chains to the same value: the address most of them (and `path`) agree on is used.
    std::vector<PointerPath> backups;
    // True/false only: the bits of the byte that are this value (Unreal keeps several bools in one
    // byte); only they are changed, and `bytes` is 0 or 1. 0: the whole byte.
    std::uint8_t bitMask = 0;
};

// One of a cheat's settings the player picks from in the trainer (e.g. "2x", "5x"). Value cheats:
// the bytes for each of the cheat's values, in order, each as long as that value's. Call cheats:
// the arguments to call with (as many as the cheat's own).
struct Choice {
    std::string label;
    std::vector<std::vector<std::uint8_t>> bytes;
    std::vector<std::string> arguments;
};

struct Cheat {
    enum class Kind : std::uint8_t {
        Value = 1,          // keeps values at addresses (frozen address list entries)
        AutoAssembler = 2,  // [ENABLE] when switched on, [DISABLE] when switched off
        Lua = 3,            // runs when switched on; stopped (onDisable() called) when switched off
        Call = 4,           // runs one of the game's static C# methods (Unity), once each time
    };
    Kind kind = Kind::Value;
    std::string name;    // e.g. "Infinite health"
    std::string hotkey;  // e.g. "F1" or "Ctrl+Shift+H"; empty: none

    // Value: the values it keeps, all switched on and off together (one for "Infinite health",
    // several for "Fly": no gravity and extra jumps).
    std::vector<HeldValue> values;
    // Value: settings to pick from (empty: just the values' own bytes). The values' bytes are
    // the first choice's.
    std::vector<Choice> choices;

    // Auto Assembler and Lua: the script.
    std::string script;

    // Call: the method ("Namespace.Class:Method", see mono::Client::call) and its arguments (or,
    // with choices, the picked choice's).
    std::string method;
    std::vector<std::string> arguments;
    // Call: the object to call it on, for methods that aren't static (see mono::Client::call_on:
    // a mono: path is the useful kind here, as it's read each time); "" for static methods.
    std::string on;
};

struct Spec {
    std::string title;    // the trainer window's title, e.g. "My Game trainer"
    std::wstring process; // the game's EXE name, e.g. L"Game.exe"
    std::vector<Cheat> cheats;
};

// The spec as bytes, and back. read_spec() returns nullopt (and *error) for anything malformed.
std::vector<std::uint8_t> write_spec(const Spec& spec);
std::optional<Spec> read_spec(const std::vector<std::uint8_t>& bytes, std::string* error = nullptr);

// A trainer is MMOD-Trainer.exe with its spec added at the end. make_trainer() copies `runtime`
// to `out` with `spec` added; embedded_spec() reads it back from a trainer (nullopt, without an
// error, when the file has none: it's the bare runtime).
bool make_trainer(const std::filesystem::path& runtime, const Spec& spec, const std::filesystem::path& out,
                  std::string* error);
std::optional<Spec> embedded_spec(const std::filesystem::path& exe, std::string* error);

}  // namespace mmod::trainer
