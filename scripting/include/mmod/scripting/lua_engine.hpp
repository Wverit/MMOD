#pragma once

#include <filesystem>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <mmod/core/unreal_call.hpp>
#include <mmod/core/autoassembler.hpp>
#include <mmod/core/dissect.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/scanner.hpp>
#include <mmod/core/unreal.hpp>

struct lua_State;

namespace mmod::mono {
class Client;
}

namespace mmod::scripting {

// One row of MMOD's address list, as scripts see it.
struct LuaListEntry {
    std::string description;
    std::string address;  // as shown, e.g. "Game.exe+0x1A2B0" or a pointer chain
    std::string type;     // e.g. "int32", "float"
    std::string value;    // current value as text ("" if unreadable)
    bool frozen = false;
};

// What scripts can reach besides the game's memory: their output, MMOD's address list, saved
// dissector structs and address texts. The app implements it; every method has a harmless default
// (so the engine also works on its own, e.g. in tests).
class LuaHost {
public:
    virtual ~LuaHost() = default;
    // Something a script printed (or an error in one of its timers or hotkeys).
    virtual void print(const std::string& owner, const std::string& text);
    // An address written as text: hex ("1F2A3B4C5D0" or "0x..."), "Game.exe+1A2B0", or whatever
    // else the app understands (pointer chains, Unreal paths).
    virtual std::optional<Address> resolve(const std::string& text, std::string* error);
    // The address list (index 0 is the first row).
    virtual std::vector<LuaListEntry> addressList() { return {}; }
    virtual bool addAddress(const std::string& target, const std::string& type, const std::string& description,
                            std::string* error);
    virtual bool setAddressValue(int index, const std::string& value, std::string* error);
    virtual bool setAddressFrozen(int index, bool frozen, std::string* error);
    // A struct saved in the Dissect tab, by name (case-insensitive).
    virtual std::optional<StructDef> structDef(const std::string&) { return std::nullopt; }
    // The speedhack: how fast the game's clocks run (1 = normal), and changing it.
    virtual std::optional<double> clockSpeed() { return std::nullopt; }
    virtual bool setClockSpeed(double speed, std::string* error);
    // A Unity game's C# runtime (Mono), connecting to it if needed (that loads MMOD's helper).
    // Null with *error when it isn't a Mono game or can't be reached.
    virtual mono::Client* monoClient(std::string* error);
    // MMOD's helper DLL (for calling Unreal functions in the game): next to MMOD, or the copy a
    // trainer carries.
    virtual std::filesystem::path helperDll();
    // The function containing `address` as C (Ghidra's decompiler), or nullopt with *error.
    virtual std::optional<std::string> decompile(Address address, std::string* error);
    // A Mono game's C# source of a class (or one method), or nullopt with *error.
    virtual std::optional<std::string> csharpSource(const std::string& className, const std::string& method,
                                                    std::string* error);
    // Unity games: names an obfuscated class, field or method (saved with the project). Returns
    // what happened, or nullopt and *error.
    virtual std::optional<std::string> renameCSharp(const std::string& target, const std::string& name, std::string* error);
};

// The outcome of running (or checking) a piece of Lua.
struct LuaResult {
    bool ok = false;
    std::string error;                // the problem, e.g. "attempt to call a nil value (global 'foo')"
    int line = 0;                     // 1-based line of the problem in the script, 0 if unknown
    std::vector<std::string> output;  // what the script printed while it ran
    std::vector<std::string> values;  // console: what the line returned, as text
};

// Runs Lua 5.4 scripts against the attached game. One Lua state is shared by every script, but
// each script ("owner": a Scripts tab entry, the console, an agent's script) has its own globals
// and its own timers and hotkeys, so it can be stopped on its own.
//
// Scripts get MMOD's API (memory, scanning, Unreal paths, Auto Assembler, the address list,
// timers, hotkeys) and a safe subset of Lua's standard library: no files, no running programs,
// no loading binary chunks. A run that takes too long (an endless loop) is stopped.
//
// Not thread-safe: run(), update() and the rest must be called on one thread (the UI thread).
class LuaEngine {
public:
    explicit LuaEngine(LuaHost& host);
    ~LuaEngine();
    LuaEngine(const LuaEngine&) = delete;
    LuaEngine& operator=(const LuaEngine&) = delete;

    // The attached game (nullptr when detached), its modules, its Unreal reader (if it's an Unreal
    // game) and the Auto Assembler scripts share. Changing the game stops every script (calling
    // their onDisable(), unless the old game has closed).
    void setTarget(Process* process, const ModuleMap& modules, std::shared_ptr<unreal::Reader> reader,
                   std::shared_ptr<AutoAssembler> assembler);
    void setModules(const ModuleMap& modules);
    void setReader(std::shared_ptr<unreal::Reader> reader) { reader_ = std::move(reader); }
    void setAssembler(std::shared_ptr<AutoAssembler> assembler) { assembler_ = std::move(assembler); }

    // Runs `code` as `owner`'s script with fresh globals, stopping what that owner left running
    // first (its timers and hotkeys keep running afterwards). With `console`, globals persist
    // between runs and an expression's value is returned ("1+1" gives "2").
    LuaResult run(std::string_view code, const std::string& owner, bool console = false);
    // Checks the syntax only; nothing runs.
    static LuaResult check(std::string_view code, const std::string& owner);

    // Calls the owner's onDisable() function (if it defined one and `callOnDisable`), then stops
    // its timers and hotkeys.
    void stop(const std::string& owner, bool callOnDisable = true);
    void stopAll(bool callOnDisable = true);
    // stop(), then puts back everything the owner changed through the API: the memory it wrote
    // (oldest value first), the Auto Assembler scripts it enabled ([DISABLE] parts) and the memory
    // it allocated. Returns what was undone, for people.
    std::string undo(const std::string& owner);

    // The owner's script ran (successfully) and hasn't been stopped since. Its timers and hotkeys,
    // if it made any, are still running; stop() will call its onDisable().
    bool isRunning(const std::string& owner) const { return running_.contains(owner); }
    std::vector<std::string> runningOwners() const { return {running_.begin(), running_.end()}; }
    // The owner has timers or hotkeys running.
    bool isActive(const std::string& owner) const;
    std::vector<std::string> activeOwners() const;
    // How many places the owner has written (what undo() would restore).
    std::size_t changedPlaces(const std::string& owner) const;
    // Whether undo() has anything to put back for the owner (writes, Auto Assembler scripts,
    // allocations, address list changes).
    bool hasChanges(const std::string& owner) const;

    // Runs timers that are due and hotkeys that were just pressed. Call it often (every 10 ms or
    // so) on the thread that runs scripts. Returns true if anything ran.
    bool update();
    // Whether update() has anything to do (timers or hotkeys exist).
    bool needsUpdates() const { return !timers_.empty() || !hotkeys_.empty(); }

    // How much memory all scripts together may use (default 256 MB); a script that needs more is
    // stopped with an error.
    void setMemoryLimit(std::size_t bytes) { budget_.limit = bytes; }
    std::size_t memoryUsed() const { return budget_.used; }

    // Tests: where hotkeys read the keyboard and whether the game has focus (normally
    // GetAsyncKeyState and the foreground window), so no real keys are pressed.
    void setInputForTests(std::function<bool(int key)> keyDown, std::function<bool()> gameFocused) {
        keyDown_ = std::move(keyDown);
        gameFocused_ = std::move(gameFocused);
    }

    // isKeyDown(): whether these keys are all held right now, while the game is the window in front
    // (false otherwise: scripts don't read keys meant for other programs).
    bool keysHeldInGame(const std::vector<int>& keys) const;

    // How long a run (and each timer or hotkey call) may take before it's stopped.
    void setTimeLimits(std::chrono::milliseconds run, std::chrono::milliseconds callback) {
        runLimit_ = run;
        callbackLimit_ = callback;
    }

    // ---- used by the Lua functions (public so the C callbacks can reach them) ----
    struct Timer {
        int id = 0;
        std::string owner;
        int function = 0;  // registry reference
        std::chrono::milliseconds interval{100};
        std::chrono::steady_clock::time_point next;
    };
    struct Hotkey {
        int id = 0;
        std::string owner;
        int function = 0;
        std::vector<int> keys;  // virtual-key codes, all held together
        std::string text;
        bool wasDown = true;    // don't fire for keys already held when it's created
        bool anywhere = false;  // also when the game doesn't have the keyboard focus
    };
    struct Journal {
        struct Write {
            Address address = 0;
            std::vector<std::uint8_t> original;
        };
        std::vector<Write> writes;
        std::vector<std::pair<Address, std::size_t>> allocations;  // address, size
        std::vector<std::pair<std::string, std::string>> scripts;  // Auto Assembler: name, text (enabled)
        std::vector<std::function<void()>> actions;  // the host's own undo steps (address list changes)
    };

    LuaHost& host() { return host_; }
    lua_State* state() const { return L_; }
    Process* process() const { return process_; }
    const ModuleMap& modules() const { return modules_; }
    unreal::Reader* reader() const { return reader_.get(); }
    // For calling Unreal functions (unreal.call, .console, .teleport, .fly): the helper in the game
    // and where ProcessEvent is, found the first time. Null with *error if it can't be had.
    HelperConnection* unrealCalls(const unreal::ProcessEventInfo** pe, std::string* error);
    AutoAssembler* assembler() const { return assembler_.get(); }
    Scanner* scanner() const { return scanner_.get(); }
    const std::string& currentOwner() const { return current_; }
    // Writes through the API: remember the original bytes for undo(), then write.
    bool write(Address address, const void* data, std::size_t size, bool code = false);
    void noteAllocation(Address address, std::size_t size);
    // freeMemory(): undo() no longer frees it (whoever allocated it) or restores writes inside it.
    void forgetAllocation(Address address);
    // Something the host changed for the running script (e.g. froze an address list entry) and how
    // to reverse it; undo() runs these first, newest first.
    void addUndoAction(std::function<void()> action);
    void noteScript(const std::string& name, const std::string& text, bool enabled);
    void printed(const std::string& text);
    int addTimer(int function, std::chrono::milliseconds interval);
    int addHotkey(int function, std::vector<int> keys, std::string text, bool anywhere = false);
    bool removeTimer(int id);
    bool removeHotkey(int id);
    bool hasTimer(int id) const { return timers_.contains(id); }
    void setTimerInterval(int id, std::chrono::milliseconds interval);
    // Remembers the bytes at `address` for undo() (the first time this owner touches them).
    void remember(Address address, std::size_t size);

    // Scans don't count towards the time limit (sleep does). A run is still stopped at six times
    // its limit however much of it was spent scanning, so a loop of scans can't block forever.
    void extendDeadline(std::chrono::steady_clock::duration by) {
        if (deadline_ != std::chrono::steady_clock::time_point::max()) deadline_ += by;
    }
    bool pastDeadline() const {
        const auto now = std::chrono::steady_clock::now();
        return now > deadline_ || now > hardDeadline_;
    }
    // Once a run has hit its limit it keeps being stopped (a pcall can't catch its way past it).
    bool killed() const { return killed_; }
    void kill() { killed_ = true; }
    std::chrono::milliseconds currentLimit() const { return limit_; }

private:
    LuaResult call(int nargs, const std::string& owner, std::chrono::milliseconds limit, bool keepValues);
    void pushEnvironment(const std::string& owner, bool fresh);
    void dropEnvironment(const std::string& owner);
    void stopCallbacks(const std::string& owner);
    void runCallback(int function, const std::string& owner, const std::string& what);

    bool gameHasFocus() const;

    // Memory the Lua state has allocated, and the most it may.
    struct Budget {
        std::size_t used = 0;
        std::size_t limit = std::size_t{256} << 20;
    };

    LuaHost& host_;
    Budget budget_;
    lua_State* L_ = nullptr;
    std::function<bool(int)> keyDown_;
    std::function<bool()> gameFocused_;
    Process* process_ = nullptr;
    ModuleMap modules_;
    std::unique_ptr<HelperConnection> unrealHelper_;
    std::optional<unreal::ProcessEventInfo> processEvent_;
    std::uint32_t processEventPid_ = 0;
    std::shared_ptr<unreal::Reader> reader_;
    std::shared_ptr<AutoAssembler> assembler_;
    std::unique_ptr<Scanner> scanner_;

    std::map<int, Timer> timers_;
    std::map<int, Hotkey> hotkeys_;
    std::map<std::string, Journal> journals_;
    std::set<std::string> consoles_;  // owners whose globals persist between runs
    std::set<std::string> running_;   // see isRunning()
    int nextId_ = 1;
    bool lastCallbackFailed_ = false;

    std::string current_;  // the owner whose code is running
    std::vector<std::string>* output_ = nullptr;
    std::chrono::steady_clock::time_point deadline_ = std::chrono::steady_clock::time_point::max();
    std::chrono::steady_clock::time_point hardDeadline_ = std::chrono::steady_clock::time_point::max();
    bool killed_ = false;
    std::chrono::milliseconds limit_{0};
    std::chrono::milliseconds runLimit_{10'000};
    std::chrono::milliseconds callbackLimit_{2'000};
};

// Turns "Ctrl+Shift+F5" into virtual-key codes. Returns empty (and *error) for unknown keys.
std::vector<int> parse_hotkey(std::string_view text, std::string* error = nullptr);
// The other way: virtual-key codes as "Ctrl+Shift+F5" (modifiers first), which parse_hotkey reads
// back. Empty if a key has no name (a mouse button, a media key).
std::string hotkey_name(const std::vector<int>& keys);

}  // namespace mmod::scripting
