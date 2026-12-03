#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/trainer.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/scripting/lua_engine.hpp>

namespace mmod::trainer {

// What a standalone trainer does, without its window: waits for the game, attaches, switches
// cheats on and off, keeps values frozen, runs Lua timers and reads hotkeys. No Qt, so it builds
// into the single-file MMOD-Trainer.exe; the tests drive it directly.
//
// Call poll() every 50 ms or so, on one thread.
class Runtime final : public scripting::LuaHost {
public:
    explicit Runtime(Spec spec);
    ~Runtime() override;
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    const Spec& spec() const { return spec_; }

    enum class State {
        Waiting,     // the game isn't running
        Attached,
        AntiCheat,   // the game runs anti-cheat: the trainer stays out
        NoAccess,    // the game is running but couldn't be opened
    };
    State state() const { return state_; }
    // One line for people, e.g. "Waiting for Game.exe…" or "Game.exe is running (PID 1234)".
    const std::string& status() const { return status_; }
    std::uint32_t pid() const { return process_ ? process_->pid() : 0; }

    // Attaches when the game has started, notices when it has closed, keeps values frozen, runs
    // Lua timers and hotkeys, and switches cheats whose hotkey was just pressed. Returns true if
    // anything people can see changed (state, status, cheats switched).
    bool poll();

    // Switches cheat `index` on or off. False with *error if it couldn't be (nothing changed).
    // A Call cheat (a game function) isn't on or off: switching it on runs it once.
    bool set(std::size_t index, bool on, std::string* error);
    bool isOn(std::size_t index) const { return index < on_.size() && on_[index]; }
    // Switches every cheat off (as when the trainer closes).
    void allOff();

    // A Value cheat's settings, changed in the trainer: what's kept from then on (at once if the
    // cheat is on; "Put back" still restores what the game had before the cheat went on).
    // choice() is the picked one of spec().cheats[i].choices, or -1 after a value was typed.
    int choice(std::size_t index) const { return index < choice_.size() ? choice_[index] : -1; }
    bool setChoice(std::size_t index, std::size_t choice, std::string* error);
    // Value `value` of the cheat, typed by the player (values marked editable, numbers only).
    bool setValue(std::size_t index, std::size_t value, const std::string& text, std::string* error);
    // The cheat's values as text, e.g. "2" or "99, 0, 0" (a Call cheat: "Class:Method(arguments)").
    std::string valueText(std::size_t index) const;

    // MMOD-Helper.dll, for Call cheats: the trainer loads it into the game the first time one runs
    // (after the anti-cheat check) and takes it out again when it leaves the game. Empty: the
    // trainer can't run game functions.
    void setHelperPath(std::filesystem::path dll) { helperPath_ = std::move(dll); }

    // Hotkeys can be changed in the trainer: spec().cheats[i].hotkey is the current one ("" for
    // none), defaultHotkey(i) the one the trainer came with. setHotkey refuses keys it can't read
    // and a hotkey another cheat already has; false with *error then.
    const std::string& defaultHotkey(std::size_t index) const { return defaults_.at(index); }
    bool setHotkey(std::size_t index, const std::string& text, std::string* error);
    // The changed hotkeys, saved as UTF-8 text: one "cheat name<TAB>hotkey" line each ("none" for
    // no hotkey). Loading skips (and logs) lines for cheats that aren't there or keys that clash.
    void loadHotkeys(const std::filesystem::path& file);
    bool saveHotkeys(const std::filesystem::path& file, std::string* error) const;

    // Messages for the log: what happened, what went wrong, what Lua scripts printed.
    void setLog(std::function<void(const std::string&)> log) { log_ = std::move(log); }
    // A hotkey was pressed: the cheat, whether it's on now, and whether switching worked (the
    // window beeps, since you're looking at the game, not the trainer).
    void setHotkeyUsed(std::function<void(std::size_t index, bool on, bool ok)> used) { hotkeyUsed_ = std::move(used); }

    // Tests: attach to this process instead of looking for the game by name, and read the
    // keyboard from here instead of GetAsyncKeyState.
    void setPidForTests(std::uint32_t pid) { testPid_ = pid; }
    void setKeysForTests(std::function<bool(int key)> keyDown);
    // Off while the trainer's own window has the keyboard (Space would also tick the selected row).
    void setHotkeysEnabled(bool on) { hotkeysOn_ = on; }

    // LuaHost
    void print(const std::string& owner, const std::string& text) override;
    // Unity games: Lua's mono.* and "mono:" paths, through MMOD's helper (loaded when first needed,
    // as for game functions).
    mono::Client* monoClient(std::string* error) override;
    std::filesystem::path helperDll() override { return helperPath_; }
    std::optional<Address> resolve(const std::string& text, std::string* error) override;

private:
    void attach(std::uint32_t pid);
    void detach(bool gameClosed);
    void freeze();
    void writeValues(std::size_t index);  // cheat `index`'s values, now (it's on)
    // Writes `bytes` as `value` at `at`: for a true/false in some bits of a byte only those bits
    // (bytes: 0 or 1), and only when they're wrong. False if the write failed.
    bool put(const HeldValue& value, Address at, const std::vector<std::uint8_t>& bytes);
    std::optional<Address> find(const HeldValue& value) const;  // where it is now (its chains' vote)
    bool call(std::size_t index, std::string* error);  // runs Call cheat `index`
    mono::Client* connectMono(std::string* error);     // the game's C# runtime, loading the helper if needed
    void leaveHelper();  // takes MMOD's helper out of the game if the trainer put it there
    // Takes in DLLs the game loaded since; re-checks for anti-cheat. True if that ended the attachment.
    bool refreshModules();
    bool checkHotkeys();
    void log(const std::string& text);
    void setStatus(State state, std::string text);
    std::string owner(std::size_t index) const;
    std::string savedName(std::size_t index) const;  // the cheat's name, "#2" added for a second one

    Spec spec_;
    std::vector<bool> on_;
    // For each cheat's values: what was there before it was switched on (put back when switched
    // off, for values marked "restore"; empty when not read).
    std::vector<std::vector<std::vector<std::uint8_t>>> before_;
    std::vector<int> choice_;
    std::filesystem::path helperPath_;
    std::unique_ptr<mono::Client> mono_;  // the game's C# runtime, through the helper (Call cheats)
    bool helperIsOurs_ = false;            // the trainer loaded it (MMOD may have, and keeps using it)
    std::vector<std::vector<int>> keys_;  // each cheat's hotkey (virtual-key codes)
    std::vector<std::string> defaults_;   // the hotkeys the trainer came with
    std::vector<bool> keyWasDown_;
    State state_ = State::Waiting;
    std::string status_;
    std::unique_ptr<Process> process_;
    ModuleMap modules_;
    std::shared_ptr<AutoAssembler> assembler_;
    std::unique_ptr<scripting::LuaEngine> lua_;
    std::function<void(const std::string&)> log_;
    std::function<bool(int)> keyDown_;
    std::function<void(std::size_t, bool, bool)> hotkeyUsed_;
    std::uint32_t testPid_ = 0;
    std::uint32_t refusedPid_ = 0;  // a game that has anti-cheat or couldn't be opened: not retried
    std::uint64_t lastLook_ = 0;    // GetTickCount64() when the game was last looked for
    std::uint64_t lastModules_ = 0; // ... and when its DLLs were last listed
    bool hotkeysOn_ = true;
};

}  // namespace mmod::trainer
