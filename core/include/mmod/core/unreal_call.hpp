#pragma once

// Calling Unreal Engine functions in a running game (Unreal tab > Console): console commands
// through KismetSystemLibrary.ExecuteConsoleCommand, and putting back a console the game left out.
//
// Everything is worked out from outside the game first, read-only: where UObject::ProcessEvent is
// (the one function in UObject's vtable that tests a UFunction's FUNC_Native flag through its
// second argument; exactly one must be found), the function, and its parameters' layout (from the
// engine's own reflection data). Then MMOD's helper makes the one call on the game thread
// (helper/unreal_call.hpp). Refused where anti-cheat runs (the helper isn't loaded there) and in
// 32-bit games.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/helper.hpp"
#include "mmod/core/unreal.hpp"

namespace mmod::unreal {

struct ProcessEventInfo {
    int slot = 0;                    // index in UObject's vtable
    Address code = 0;                // where it is (in the game's module)
    std::uint32_t flags_offset = 0;  // UFunction::FunctionFlags (NumParms, ParmsSize, ReturnValueOffset follow)
};

// Finds ProcessEvent. nullopt with *error if it can't be found unambiguously.
std::optional<ProcessEventInfo> find_process_event(const Reader& reader, const Process& process, std::string* error);

// Console commands that would take the game online (open <address>, travel, connect...): MMOD is for
// single-player games, so it doesn't run them. *why says so.
bool blocked_console_command(std::string_view command, std::string* why);

// Runs a console command in the game, as if typed into its console. Shipping games leave many
// commands out; those do nothing.
bool run_console_command(const Reader& reader, const Process& process, HelperConnection& helper,
                         const ProcessEventInfo& pe, std::string_view command, std::string* error);

struct ConsoleState {
    Address engine = 0;            // the GameEngine
    Address viewport = 0;          // GEngine->GameViewport (null in a menu-less moment)
    Address console = 0;           // GameViewport->ViewportConsole (null: the game left it out)
    std::vector<std::string> keys; // InputSettings' ConsoleKeys (e.g. "Tilde")
};
ConsoleState console_state(const Reader& reader, const Process& process);

// Creates the in-game console (GameplayStatics.SpawnObject of GEngine's ConsoleClass inside the
// viewport) and makes it the viewport's console, if it has none. Returns what happened, for people.
std::optional<std::string> unlock_console(const Reader& reader, const Process& process, HelperConnection& helper,
                                          const ProcessEventInfo& pe, std::string* error);

}  // namespace mmod::unreal
