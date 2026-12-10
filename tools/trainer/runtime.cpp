#include "runtime.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <exception>
#include <fstream>
#include <span>

#include <mmod/core/helper.hpp>
#include <mmod/scripting/gamepad.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/value.hpp>

namespace mmod::trainer {
namespace {

std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// Whether a Lua script uses Unreal paths or the unreal table.
bool usesUnreal(std::string script) {
    for (char& ch : script) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const char* hint : {"unreal", "\"player", "'player", "\"world", "'world", "object:"}) {
        if (script.find(hint) != std::string::npos) return true;
    }
    return false;
}

bool sameName(const std::wstring& a, const std::wstring& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) {
               return std::towlower(x) == std::towlower(y);
           });
}

}  // namespace

Runtime::Runtime(Spec spec) : spec_(std::move(spec)) {
    on_.assign(spec_.cheats.size(), false);
    before_.resize(spec_.cheats.size());
    for (const Cheat& c : spec_.cheats) choice_.push_back(c.choices.empty() ? -1 : 0);
    keyWasDown_.assign(spec_.cheats.size(), true);  // keys already held at start don't count
    for (const Cheat& c : spec_.cheats) {
        keys_.push_back(c.hotkey.empty() ? std::vector<int>{} : scripting::parse_hotkey(c.hotkey));
        defaults_.push_back(c.hotkey);
    }
    keyDown_ = [](int key) { return scripting::key_held(key); };
    lua_ = std::make_unique<scripting::LuaEngine>(*this);
    setStatus(State::Waiting, "Waiting for " + utf8(spec_.process) + " to start…");
}

Runtime::~Runtime() {
    allOff();
    leaveHelper();
    lua_.reset();
}

std::optional<Address> Runtime::find(const HeldValue& v) const {
    if (!process_) return std::nullopt;
    if (v.backups.empty()) return mmod::resolve(*process_, modules_, v.path);
    return mmod::resolve_agreed(*process_, modules_, v.path, v.backups);
}

void Runtime::leaveHelper() {
    if (!mono_) return;
    // Only a helper the trainer put there: if MMOD loaded it, MMOD is still using it.
    if (process_ && helperIsOurs_) mono_->helper().unload(*process_, nullptr);
    mono_.reset();
    helperIsOurs_ = false;
}

void Runtime::setKeysForTests(std::function<bool(int key)> keyDown) {
    keyDown_ = std::move(keyDown);
    lua_->setInputForTests(keyDown_, [] { return true; });
}

std::string Runtime::owner(std::size_t index) const {
    return "cheat " + std::to_string(index + 1) + ": " + spec_.cheats[index].name;
}

void Runtime::log(const std::string& text) {
    if (log_) log_(text);
}

void Runtime::print(const std::string&, const std::string& text) {
    log(text);
}

void Runtime::setStatus(State state, std::string text) {
    state_ = state;
    status_ = std::move(text);
}

bool Runtime::poll() {
    bool changed = false;
    if (process_ && !process_->is_running()) {
        detach(true);
        log(utf8(spec_.process) + " has closed; every cheat is off.");
        changed = true;
    }
    if (!process_) {
        const std::uint64_t now = GetTickCount64();
        if (lastLook_ == 0 || now - lastLook_ >= 1000) {
            lastLook_ = now;
            std::uint32_t pid = testPid_;
            if (!pid) {
                for (const ProcessInfo& p : list_processes()) {
                    if (sameName(p.name, spec_.process)) {
                        pid = p.pid;
                        break;
                    }
                }
            }
            if (!pid) {
                if (state_ != State::Waiting) {
                    setStatus(State::Waiting, "Waiting for " + utf8(spec_.process) + " to start…");
                    changed = true;
                }
                refusedPid_ = 0;
            } else if (pid != refusedPid_) {
                attach(pid);
                changed = true;
            }
        }
    }
    if (process_ && GetTickCount64() - lastModules_ >= 1000) {
        if (refreshModules()) changed = true;
    }
    if (process_) {
        freeze();
        lua_->update();
    }
    if (checkHotkeys()) changed = true;
    return changed;
}

void Runtime::attach(std::uint32_t pid) {
    std::unique_ptr<Process> process;
    try {
        process = std::make_unique<Process>(Process::open(pid));
    } catch (const std::exception&) {
        refusedPid_ = pid;
        setStatus(State::NoAccess, utf8(spec_.process) + " is running, but the trainer can't open it. Try running the "
                                                         "trainer as administrator.");
        return;
    }
    ModuleMap modules(process->modules());
    const auto findings = detect_anti_cheat(*process, modules);
    if (anti_cheat_running(findings)) {
        refusedPid_ = pid;
        setStatus(State::AntiCheat, utf8(spec_.process) + " runs anti-cheat (" + describe_anti_cheat(findings) +
                                        "), so the trainer stays out of it. Trainers are for single-player, offline games.");
        return;
    }
    process_ = std::move(process);
    modules_ = std::move(modules);
    lastModules_ = GetTickCount64();
    assembler_ = std::make_shared<AutoAssembler>(*process_);
    assembler_->set_modules(modules_);
    // Unreal paths in Lua scripts need the Unreal reader: looked for when such a script is switched
    // on (the game may only just have started now).
    lua_->setTarget(process_.get(), modules_, nullptr, assembler_);
    setStatus(State::Attached, utf8(spec_.process) + " is running (PID " + std::to_string(process_->pid()) + ").");
    log("Found " + utf8(spec_.process) + ".");
}

void Runtime::detach(bool gameClosed) {
    if (!process_) return;
    if (!gameClosed) {
        allOff();
    } else {
        for (std::size_t i = 0; i < on_.size(); ++i) {
            if (on_[i] && assembler_) assembler_->forget(owner(i));
            on_[i] = false;
            before_[i].clear();
        }
    }
    lua_->setTarget(nullptr, {}, nullptr, nullptr);  // stops every Lua script (onDisable only if the game is still there)
    if (gameClosed) mono_.reset();  // gone with the game
    leaveHelper();
    assembler_.reset();
    process_.reset();
    modules_ = {};
    setStatus(State::Waiting, "Waiting for " + utf8(spec_.process) + " to start…");
}

bool Runtime::refreshModules() {
    lastModules_ = GetTickCount64();
    std::vector<ModuleInfo> list = process_->modules();
    if (list.empty()) return false;  // closing, or not readable right now
    ModuleMap fresh(std::move(list));
    const auto& before = modules_.modules();
    const auto& now = fresh.modules();
    if (std::equal(before.begin(), before.end(), now.begin(), now.end(),
                   [](const ModuleInfo& a, const ModuleInfo& b) { return a.base == b.base && a.name == b.name; })) {
        return false;
    }
    modules_ = std::move(fresh);
    assembler_->set_modules(modules_);
    lua_->setModules(modules_);
    // Anti-cheat loaded after the trainer found the game: everything off, and the trainer stays out.
    const auto findings = detect_anti_cheat_modules(modules_);
    if (anti_cheat_running(findings)) {
        const std::uint32_t pid = process_->pid();
        detach(false);
        refusedPid_ = pid;
        setStatus(State::AntiCheat, utf8(spec_.process) + " runs anti-cheat (" + describe_anti_cheat(findings) +
                                        "), so the trainer switched every cheat off and stays out of it.");
        log(status_);
        return true;
    }
    return false;
}

bool Runtime::set(std::size_t index, bool on, std::string* error) {
    auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return false;
    };
    if (index >= spec_.cheats.size()) return fail("There's no such cheat.");
    if (spec_.cheats[index].kind == Cheat::Kind::Call) return !on || call(index, error);
    if (on_[index] == on) return true;
    const Cheat& c = spec_.cheats[index];
    if (!process_) {
        if (!on) {
            on_[index] = false;
            return true;
        }
        return fail(state_ == State::Waiting ? "Start " + utf8(spec_.process) + " first." : status_);
    }
    if (on) {
        // DLLs the game loaded since the last look (a value or script may be in one).
        if (refreshModules() || !process_) return fail(status_);
    }
    switch (c.kind) {
    case Cheat::Kind::Value: {
        auto& before = before_[index];
        if (on) {
            // All of its values are found first, so a cheat is never left half on.
            std::vector<Address> where;
            for (const HeldValue& v : c.values) {
                const auto at = find(v);
                if (!at) return fail(c.name + " can't be found right now (try again once you're in the game).");
                where.push_back(*at);
            }
            before.assign(c.values.size(), {});
            for (std::size_t k = 0; k < c.values.size(); ++k) {
                const HeldValue& v = c.values[k];
                if (v.restore) {
                    std::vector<std::uint8_t> old(v.bytes.size());
                    if (process_->read(where[k], old.data(), old.size()) == old.size()) {
                        // A true/false in some bits: what it was (0 or 1), not the whole byte.
                        if (v.bitMask && !old.empty()) old = {static_cast<std::uint8_t>(bool_in_byte(old[0], v.bitMask) ? 1 : 0)};
                        before[k] = std::move(old);
                    }
                }
                if (!put(v, where[k], v.bytes)) {
                    // Put back what this cheat already changed.
                    for (std::size_t j = 0; j < k; ++j) {
                        if (!before[j].empty()) put(c.values[j], where[j], before[j]);
                    }
                    before.clear();
                    return fail(c.name + " couldn't be changed.");
                }
            }
        } else {
            for (std::size_t k = 0; k < before.size() && k < c.values.size(); ++k) {
                if (before[k].empty()) continue;
                // Wherever the value is now (the game may have rebuilt it since).
                if (const auto at = find(c.values[k])) put(c.values[k], *at, before[k]);
            }
            before.clear();
        }
        break;
    }
    case Cheat::Kind::AutoAssembler: {
        const auto result = assembler_->run(c.script, on ? ScriptSection::Enable : ScriptSection::Disable, owner(index));
        if (!result.ok) {
            return fail(c.name + ": " + result.error +
                        (result.line > 0 ? " (line " + std::to_string(result.line) + ")" : std::string()));
        }
        break;
    }
    case Cheat::Kind::Lua: {
        if (on) {
            // Unreal paths ("player.Pawn.Health", unreal.object(...)) need the Unreal reader. It's
            // looked for now rather than when the game appeared: by now the engine has started.
            // (Not in Unity games: words like "player" in a script's text are no sign of Unreal there.)
            const bool unity = modules_.base_of(L"UnityPlayer.dll").has_value();
            if (!lua_->reader() && !unity && usesUnreal(c.script)) {
                std::string why;
                auto reader = std::shared_ptr<unreal::Reader>(unreal::Reader::attach(*process_, modules_, &why));
                if (!reader) log("Unreal Engine wasn't found in the game (" + why + "); Unreal paths won't work yet.");
                lua_->setReader(std::move(reader));
            }
            const auto result = lua_->run(c.script, owner(index));
            if (!result.ok) {
                lua_->stop(owner(index), false);
                return fail(c.name + ": " + result.error +
                            (result.line > 0 ? " (line " + std::to_string(result.line) + ")" : std::string()));
            }
        } else {
            lua_->stop(owner(index));
        }
        break;
    }
    }
    on_[index] = on;
    log(c.name + (on ? " on." : " off."));
    return true;
}

bool Runtime::call(std::size_t index, std::string* error) {
    auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return false;
    };
    const Cheat& c = spec_.cheats[index];
    if (!process_) return fail(state_ == State::Waiting ? "Start " + utf8(spec_.process) + " first." : status_);
    if (std::string why; !connectMono(&why)) return fail(c.name + ": " + why);
    const int picked = choice_[index];
    const auto& args = picked >= 0 && static_cast<std::size_t>(picked) < c.choices.size() ? c.choices[picked].arguments
                                                                                         : c.arguments;
    std::string why;
    const auto result = c.on.empty() ? mono_->call(c.method, args, &why)
                                     : mono_->call_on(*process_, c.on, c.method, args, &why);
    if (!result) return fail(c.name + ": " + why);
    log(c.name + (picked >= 0 ? " (" + c.choices[picked].label + ")" : std::string()) +
        (result->empty() ? std::string(": done.") : ": done (" + *result + ")."));
    return true;
}

mono::Client* Runtime::connectMono(std::string* error) {
    // Still there? (MMOD may have taken it out of the game since.)
    if (mono_ && !mono_->helper().ping()) {
        mono_.reset();
        helperIsOurs_ = false;
    }
    if (mono_) return mono_.get();
    if (!process_) {
        if (error) *error = "the game isn't running";
        return nullptr;
    }
    if (helperPath_.empty()) {
        if (error) *error = "this trainer can't reach the game's C# code (its helper is missing)";
        return nullptr;
    }
    if (refreshModules() || !process_) {  // anti-cheat loaded since
        if (error) *error = status_;
        return nullptr;
    }
    const bool there = helper_loaded(*process_);
    mono_ = mono::Client::attach(*process_, modules_, helperPath_, error);
    if (mono_) helperIsOurs_ = !there;
    return mono_.get();
}

mono::Client* Runtime::monoClient(std::string* error) {
    return connectMono(error);
}

std::optional<Address> Runtime::resolve(const std::string& text, std::string* error) {
    if (mono::is_path(text)) {
        mono::Client* client = connectMono(error);
        if (!client || !process_) return std::nullopt;
        const auto target = mono::resolve_path(*client, *process_, text, error);
        if (!target) return std::nullopt;
        const auto at = mmod::resolve(*process_, modules_, target->path);
        if (!at && error) *error = text + " can't be followed right now.";
        return at;
    }
    return LuaHost::resolve(text, error);
}

bool Runtime::setChoice(std::size_t index, std::size_t choice, std::string* error) {
    if (index >= spec_.cheats.size() || choice >= spec_.cheats[index].choices.size()) {
        if (error) *error = "There's no such choice.";
        return false;
    }
    Cheat& c = spec_.cheats[index];
    const Choice& picked = c.choices[choice];
    if (c.kind == Cheat::Kind::Call) {  // what the next call passes
        choice_[index] = static_cast<int>(choice);
        log(c.name + ": " + picked.label + ".");
        return true;
    }
    if (picked.bytes.size() != c.values.size()) {
        if (error) *error = "That choice doesn't match the cheat's values.";
        return false;
    }
    for (std::size_t k = 0; k < c.values.size(); ++k) {
        if (picked.bytes[k].size() != c.values[k].bytes.size()) {
            if (error) *error = "That choice doesn't match the cheat's values.";
            return false;
        }
    }
    for (std::size_t k = 0; k < c.values.size(); ++k) c.values[k].bytes = picked.bytes[k];
    choice_[index] = static_cast<int>(choice);
    if (on_[index]) writeValues(index);
    log(c.name + ": " + picked.label + ".");
    return true;
}

bool Runtime::setValue(std::size_t index, std::size_t value, const std::string& text, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (index >= spec_.cheats.size() || value >= spec_.cheats[index].values.size()) return fail("There's no such value.");
    Cheat& c = spec_.cheats[index];
    HeldValue& v = c.values[value];
    if (!v.editable) return fail("This value can't be changed in the trainer.");
    switch (v.type) {
    case ValueType::Int8:
    case ValueType::Int16:
    case ValueType::Int32:
    case ValueType::Int64:
    case ValueType::Float:
    case ValueType::Double:
    case ValueType::Bool: break;
    default: return fail("Only numbers and true/false can be changed in the trainer.");
    }
    std::vector<std::uint8_t> bytes;
    try {
        const auto parsed = parse_value(v.type, text);
        if (parsed.has_wildcards()) return fail("Enter a number.");
        bytes.resize(parsed.bytes.size());
        std::memcpy(bytes.data(), parsed.bytes.data(), bytes.size());
    } catch (const std::exception& ex) {
        return fail(ex.what());
    }
    if (bytes.size() != v.bytes.size()) return fail("Enter a number.");
    v.bytes = std::move(bytes);
    choice_[index] = -1;  // a value of the player's own now
    if (on_[index]) writeValues(index);
    log(c.name + ": " + (v.label.empty() ? std::string("value") : v.label) + " set to " + text + ".");
    return true;
}

std::string Runtime::valueText(std::size_t index) const {
    if (index >= spec_.cheats.size()) return {};
    std::string out;
    if (const Cheat& c = spec_.cheats[index]; c.kind == Cheat::Kind::Call) {
        const int picked = choice_[index];
        const auto& args = picked >= 0 && static_cast<std::size_t>(picked) < c.choices.size() ? c.choices[picked].arguments
                                                                                             : c.arguments;
        for (const auto& a : args) out += (out.empty() ? "" : ", ") + a;
        const auto colon = c.method.find(':');
        return (colon == std::string::npos ? c.method : c.method.substr(colon + 1)) + "(" + out + ")";
    }
    for (const HeldValue& v : spec_.cheats[index].values) {
        if (!out.empty()) out += ", ";
        const auto* b = reinterpret_cast<const std::byte*>(v.bytes.data());
        out += format_value(v.type, std::span<const std::byte>(b, v.bytes.size()));
    }
    return out;
}

void Runtime::writeValues(std::size_t index) {
    if (!process_) return;
    for (const HeldValue& v : spec_.cheats[index].values) {
        if (v.bytes.empty()) continue;
        if (const auto at = find(v)) put(v, *at, v.bytes);
    }
}

bool Runtime::put(const HeldValue& value, Address at, const std::vector<std::uint8_t>& bytes) {
    if (value.type == ValueType::Bool && value.bitMask && !bytes.empty()) {
        // Only its bits: the rest of the byte is other values the game keeps changing.
        const auto byte = process_->read<std::uint8_t>(at);
        if (!byte) return false;
        const bool want = bytes[0] != 0;
        if (bool_in_byte(*byte, value.bitMask) == want) return true;
        return process_->write(at, set_bool_in_byte(*byte, value.bitMask, want));
    }
    return process_->write(at, bytes.data(), bytes.size());
}

void Runtime::allOff() {
    for (std::size_t i = on_.size(); i-- > 0;) {
        if (!on_[i]) continue;
        std::string why;
        if (!set(i, false, &why)) {
            log(why);
            on_[i] = false;
        }
    }
}

void Runtime::freeze() {
    for (std::size_t i = 0; i < on_.size(); ++i) {
        const Cheat& c = spec_.cheats[i];
        if (!on_[i] || c.kind != Cheat::Kind::Value) continue;
        for (const HeldValue& v : c.values) {
            if (v.bytes.empty()) continue;
            const auto at = find(v);
            if (!at) continue;  // e.g. between levels: kept until it's there again
            if (v.type == ValueType::Bool && v.bitMask) {
                put(v, *at, v.bytes);
                continue;
            }
            std::vector<std::uint8_t> now(v.bytes.size());
            if (process_->read(*at, now.data(), now.size()) == now.size() && now == v.bytes) continue;
            process_->write(*at, v.bytes.data(), v.bytes.size());
        }
    }
}

bool Runtime::setHotkey(std::size_t index, const std::string& text, std::string* error) {
    if (index >= keys_.size()) return false;
    std::vector<int> keys;
    std::string name;
    if (!text.empty()) {
        std::string why;
        keys = scripting::parse_hotkey(text, &why);
        if (keys.empty()) {
            if (error) *error = why;
            return false;
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        name = scripting::hotkey_name(keys);
        if (name.empty()) name = text;
        for (std::size_t j = 0; j < keys_.size(); ++j) {
            std::vector<int> other = keys_[j];
            std::sort(other.begin(), other.end());
            other.erase(std::unique(other.begin(), other.end()), other.end());
            if (j != index && other == keys) {
                if (error) *error = name + " is already the hotkey for " + spec_.cheats[j].name + ".";
                return false;
            }
        }
    }
    keys_[index] = std::move(keys);
    spec_.cheats[index].hotkey = name;
    keyWasDown_[index] = true;  // the keys just pressed to choose it don't switch the cheat
    return true;
}

std::string Runtime::savedName(std::size_t index) const {
    std::size_t same = 0;
    for (std::size_t j = 0; j <= index; ++j) {
        if (spec_.cheats[j].name == spec_.cheats[index].name) ++same;
    }
    return same > 1 ? spec_.cheats[index].name + " #" + std::to_string(same) : spec_.cheats[index].name;
}

void Runtime::loadHotkeys(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return;  // nothing changed yet
    std::vector<std::pair<std::size_t, std::string>> saved;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t tab = line.find('\t');
        if (line.empty() || tab == std::string::npos) continue;
        const std::string cheat = line.substr(0, tab);
        std::string key = line.substr(tab + 1);
        if (key == "none") key.clear();
        std::size_t index = keys_.size();
        for (std::size_t i = 0; i < keys_.size(); ++i) {
            if (savedName(i) == cheat) index = i;
        }
        if (index == keys_.size()) {
            log("Your hotkey for \"" + cheat + "\" was skipped: this trainer has no cheat by that name.");
            continue;
        }
        saved.emplace_back(index, std::move(key));
    }
    // Two cheats may have swapped keys: clear the changed ones first, so neither clashes with the
    // other's old key.
    for (const auto& [index, key] : saved) keys_[index].clear();
    for (const auto& [index, key] : saved) {
        std::string why;
        if (setHotkey(index, key, &why)) continue;
        log("Your hotkey for " + savedName(index) + " was skipped: " + why);
        if (!setHotkey(index, defaults_[index], nullptr)) setHotkey(index, {}, nullptr);
    }
}

bool Runtime::saveHotkeys(const std::filesystem::path& file, std::string* error) const {
    std::string text;
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        const std::string& now = spec_.cheats[i].hotkey;
        if (now == defaults_[i]) continue;
        text += savedName(i) + "\t" + (now.empty() ? std::string("none") : now) + "\n";
    }
    std::error_code ec;
    if (text.empty()) {
        std::filesystem::remove(file, ec);  // back to the trainer's own hotkeys
        return true;
    }
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) {
        if (error) *error = "Couldn't save your hotkeys to " + utf8(file.wstring()) + ".";
        return false;
    }
    return true;
}

bool Runtime::checkHotkeys() {
    bool changed = false;
    std::vector<bool> down(keys_.size(), false);
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i].empty()) continue;
        down[i] = hotkeysOn_ && std::all_of(keys_[i].begin(), keys_[i].end(), [&](int k) { return keyDown_(k); });
    }
    // Ctrl+F1 held also holds F1: only the hotkey with more keys counts.
    auto within = [](const std::vector<int>& small, const std::vector<int>& big) {
        return small.size() < big.size() &&
               std::all_of(small.begin(), small.end(), [&](int k) { return std::find(big.begin(), big.end(), k) != big.end(); });
    };
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (!down[i]) continue;
        for (std::size_t j = 0; j < keys_.size(); ++j) {
            if (j != i && down[j] && within(keys_[i], keys_[j])) down[i] = false;
        }
    }
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        if (keys_[i].empty()) continue;
        if (down[i] && !keyWasDown_[i]) {
            std::string why;
            const bool ok = set(i, !on_[i], &why);
            if (!ok) log(why);
            // A game function ran (a high beep, like switching something on).
            const bool call = spec_.cheats[i].kind == Cheat::Kind::Call;
            if (hotkeyUsed_) hotkeyUsed_(i, call ? ok : on_[i], ok);
            changed = true;
        }
        keyWasDown_[i] = down[i];
    }
    return changed;
}

}  // namespace mmod::trainer
