#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod {

// ---- Anti-cheat ------------------------------------------------------------------------------
//
// MMOD is for single-player and offline games. Before it loads any code of its own into a game,
// it checks for anti-cheat and refuses if one is running there: that keeps MMOD out of online
// games, and keeps people from getting banned.

struct AntiCheatFinding {
    std::string name;      // e.g. "Easy Anti-Cheat"
    std::string evidence;  // e.g. "EasyAntiCheat_x64.dll is loaded in the game"
    bool running = false;  // loaded in the game (blocks the helper); false: only files in its folder
};

// What anti-cheat the game has: modules loaded in it (running), and anti-cheat files in its folder
// (installed; many games ship one for online play but don't start it offline).
std::vector<AntiCheatFinding> detect_anti_cheat(const Process& process, const ModuleMap& modules);
// Only the loaded modules (no file checks).
std::vector<AntiCheatFinding> detect_anti_cheat_modules(const ModuleMap& modules);
// Only anti-cheat files next to the game's EXE or up to `levelsUp` folders above it (Unreal games
// keep the EXE in <game>\Binaries\Win64; 0 when `exe`'s folder is already the game's top folder).
std::vector<AntiCheatFinding> detect_anti_cheat_files(const std::filesystem::path& exe, int levelsUp = 3);
bool anti_cheat_running(const std::vector<AntiCheatFinding>& findings);
// One line for people, e.g. "None found." or "Easy Anti-Cheat is running in this game (...)".
std::string describe_anti_cheat(const std::vector<AntiCheatFinding>& findings);

// ---- Loading a DLL into the game -------------------------------------------------------------

// What LoadLibraryW did in the game.
struct RemoteLoad {
    bool finished = false;     // it returned within the time allowed
    std::uint32_t result = 0;  // its return value (the low 32 bits of the module handle; 0: failed)
};
// Runs LoadLibraryW(dll) on a new thread in the game (Windows' normal way of loading a DLL) and
// waits up to `timeout`. It doesn't check for anti-cheat: callers do that first. nullopt (with
// *error) if the thread couldn't be started.
std::optional<RemoteLoad> load_library_in(const Process& process, const std::filesystem::path& dll,
                                          std::chrono::milliseconds timeout, std::string* error);

// ---- The in-game helper ----------------------------------------------------------------------
//
// MMOD-Helper.dll, loaded into the game when a feature needs code running inside it (the
// speedhack). MMOD talks to it over a named pipe that only the same Windows user can open.

inline constexpr std::wstring_view kHelperDllName = L"MMOD-Helper.dll";
// The helper's protocol version (its "pong"). An older helper found in a game is swapped for
// the current one.
inline constexpr int kHelperProtocol = 19;

// The speedhack's state in the game.
struct ClockSpeed {
    double speed = 1.0;      // 1 = normal
    double ahead_ms = 0.0;   // how far the game's clocks are ahead of real time (negative: behind)
    bool hooked = false;     // the clock functions are hooked
    std::string functions;   // which, e.g. "QueryPerformanceCounter,GetTickCount,GetTickCount64,timeGetTime"
    std::string skipped;     // functions that couldn't be hooked safely ("" if none)
};

// The fastest and slowest the game's clocks can be set to.
inline constexpr double kMinClockSpeed = 0.01;
inline constexpr double kMaxClockSpeed = 20.0;

// Where MMOD-Helper.dll is: next to the running program.
std::filesystem::path default_helper_path();
// The 32-bit helper that goes with `dll` (for 32-bit games): x86\<name>32.dll next to it, e.g.
// x86\MMOD-Helper32.dll. HelperConnection::load() uses it by itself for 32-bit games.
std::filesystem::path helper32_path(const std::filesystem::path& dll);

class HelperConnection {
public:
    // Loads the helper into the game (or connects to it if it's already there) and checks it
    // answers. Refuses if anti-cheat is running in the game (judged from `modules`, the game's
    // modules as the caller sees them; pass a fresh list). Returns null with *error on failure.
    static std::unique_ptr<HelperConnection> load(const Process& process, const ModuleMap& modules,
                                                  const std::filesystem::path& dll, std::string* error);
    // Connects to a helper that's already loaded (no loading). Null if there is none.
    static std::unique_ptr<HelperConnection> connect(std::uint32_t pid, std::string* error);

    ~HelperConnection();  // closes the connection (the helper stays loaded)
    HelperConnection(const HelperConnection&) = delete;
    HelperConnection& operator=(const HelperConnection&) = delete;

    // Sends one request and waits for the reply.
    std::optional<std::string> request(std::string_view text, std::string* error,
                                       std::chrono::milliseconds timeout = std::chrono::seconds(3));
    // "pong <version> <pid>" from the helper, or nullopt.
    std::optional<std::string> ping(std::string* error = nullptr);
    // Asks the helper to remove itself from the game (taking out its hooks first) and waits until
    // it's gone.
    bool unload(const Process& process, std::string* error);

    // The speedhack: the game's clocks (QueryPerformanceCounter, GetTickCount, GetTickCount64,
    // timeGetTime) run at `speed` times normal from now on (clamped to kMin/kMaxClockSpeed). Time
    // carries on smoothly from where it is; it never jumps or runs backwards.
    bool set_clock_speed(double speed, std::string* error);
    std::optional<ClockSpeed> clock_speed(std::string* error = nullptr);

    std::uint32_t pid() const { return pid_; }
    // The helper's protocol version, known after ping().
    int protocol() const { return protocol_; }

private:
    HelperConnection(std::uint32_t pid, void* pipe) : pid_(pid), pipe_(pipe) {}

    std::uint32_t pid_ = 0;
    void* pipe_ = nullptr;  // HANDLE
    int protocol_ = 0;
    bool reconnect_ = false;  // the last request timed out: the next one opens a fresh connection
};

// Whether MMOD-Helper.dll (or its copy) is loaded in the game right now.
bool helper_loaded(const Process& process);
// The copy of `dll` that games load (in %TEMP%\MMOD, named after its version), made if needed.
std::optional<std::filesystem::path> staged_helper_path(const std::filesystem::path& dll, std::string* error);

}  // namespace mmod
