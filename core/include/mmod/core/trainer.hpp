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
struct Cheat {
    enum class Kind : std::uint8_t {
        Value = 1,          // keeps a value at an address (a frozen address list entry)
        AutoAssembler = 2,  // [ENABLE] when switched on, [DISABLE] when switched off
        Lua = 3,            // runs when switched on; stopped (onDisable() called) when switched off
    };
    Kind kind = Kind::Value;
    std::string name;    // e.g. "Infinite health"
    std::string hotkey;  // e.g. "F1" or "Ctrl+Shift+H"; empty: none

    // Value: where (a module offset, optionally with a pointer chain), the type and the bytes kept
    // there.
    PointerPath path;
    ValueType type = ValueType::Int32;
    std::vector<std::uint8_t> bytes;

    // Auto Assembler and Lua: the script.
    std::string script;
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
