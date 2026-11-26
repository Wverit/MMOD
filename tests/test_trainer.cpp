// Standalone trainers: the cheat list added to MMOD-Trainer.exe, and what a trainer does with it
// (against MMOD-TestTarget.exe, whose hunger drains 50 times a second).

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/trainer.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

#include "runtime.hpp"
#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;
using mmod::Address;
using mmod::trainer::Cheat;
using mmod::trainer::Runtime;
using mmod::trainer::Spec;
using namespace std::chrono_literals;

namespace {

Spec sampleSpec() {
    Spec spec;
    spec.title = "Café trainer";
    spec.process = L"Gäme.exe";
    Cheat value;
    value.kind = Cheat::Kind::Value;
    value.name = "Health";
    value.hotkey = "F1";
    value.path = {L"Gäme.exe", 0x1A2B0, {0x30, -8}};
    value.type = mmod::ValueType::Float;
    value.bytes = {0, 0, 0xC8, 0x42};
    Cheat script;
    script.kind = Cheat::Kind::Lua;
    script.name = "Gold";
    script.script = "print('hi')";
    spec.cheats = {value, script};
    return spec;
}

std::vector<std::uint8_t> fileBytes(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Polls the runtime for a while (as the trainer's window does every 50 ms).
void run(Runtime& runtime, std::chrono::milliseconds time) {
    const auto end = std::chrono::steady_clock::now() + time;
    while (std::chrono::steady_clock::now() < end) {
        runtime.poll();
        std::this_thread::sleep_for(10ms);
    }
}

// LoadLibraryW(dll) on a thread in the process, as if the game loaded it.
void loadInto(std::uint32_t pid, const std::wstring& dll) {
    HANDLE game = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    REQUIRE(game);
    const std::size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(game, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    REQUIRE(remote);
    REQUIRE(WriteProcessMemory(game, remote, dll.c_str(), bytes, nullptr));
    auto* loadLibrary = reinterpret_cast<LPTHREAD_START_ROUTINE>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW")));
    HANDLE thread = CreateRemoteThread(game, nullptr, 0, loadLibrary, remote, 0, nullptr);
    REQUIRE(thread);
    WaitForSingleObject(thread, 5000);
    CloseHandle(thread);
    CloseHandle(game);
}

std::wstring exeName() {
    return std::filesystem::path(MMOD_TEST_TARGET_PATH_W).filename().wstring();
}

}  // namespace

TEST_CASE("a trainer's cheat list survives the trip into the EXE and back") {
    const Spec spec = sampleSpec();
    const auto back = mmod::trainer::read_spec(mmod::trainer::write_spec(spec));
    REQUIRE(back);
    CHECK(back->title == spec.title);
    CHECK(back->process == spec.process);
    REQUIRE(back->cheats.size() == 2);
    CHECK(back->cheats[0].path == spec.cheats[0].path);
    CHECK(back->cheats[0].type == mmod::ValueType::Float);
    CHECK(back->cheats[0].bytes == spec.cheats[0].bytes);
    CHECK(back->cheats[0].hotkey == "F1");
    CHECK(back->cheats[1].kind == Cheat::Kind::Lua);
    CHECK(back->cheats[1].script == "print('hi')");

    // Damaged lists are refused with a reason, whatever is cut off.
    auto bytes = mmod::trainer::write_spec(spec);
    for (std::size_t cut = 0; cut < bytes.size(); cut += 7) {
        std::vector<std::uint8_t> part(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(cut));
        std::string error;
        CHECK_FALSE(mmod::trainer::read_spec(part, &error));
        CHECK_FALSE(error.empty());
    }

    const auto dir = std::filesystem::temp_directory_path() / L"mmod-trainer-test";
    std::filesystem::create_directories(dir);
    const auto runtime = dir / L"runtime.exe";
    {
        std::ofstream out(runtime, std::ios::binary | std::ios::trunc);
        out << "MZ pretend program";
    }
    std::string error;
    // The bare runtime has no cheats (and that's not an error).
    CHECK_FALSE(mmod::trainer::embedded_spec(runtime, &error));
    CHECK(error.empty());

    const auto made = dir / L"Trainer.exe";
    REQUIRE(mmod::trainer::make_trainer(runtime, spec, made, &error));
    const auto read = mmod::trainer::embedded_spec(made, &error);
    REQUIRE(read);
    CHECK(read->title == spec.title);
    const auto first = fileBytes(made);
    CHECK(std::string(first.begin(), first.begin() + 18) == "MZ pretend program");

    // Made again from a trainer: the old cheats are replaced, not stacked.
    Spec other = spec;
    other.title = "Second";
    other.cheats.pop_back();
    const auto again = dir / L"Again.exe";
    REQUIRE(mmod::trainer::make_trainer(made, other, again, &error));
    const auto second = mmod::trainer::embedded_spec(again, &error);
    REQUIRE(second);
    CHECK(second->title == "Second");
    CHECK(second->cheats.size() == 1);
    CHECK(fileBytes(again).size() < first.size());
    std::filesystem::remove_all(dir);
}

TEST_CASE("a trainer freezes values, runs code changes and Lua, and switches them with hotkeys") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    const Address code = target.address("hunger", true);
    REQUIRE(hunger != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    // hunger lives on the heap; the EXE has a pointer to it (g_survival), so the trainer gets it
    // as a pointer chain: "MMOD-TestTarget.exe"+slot -> 0.
    const mmod::ModuleInfo& exe = modules.modules().front();
    std::vector<std::uint8_t> image(exe.size);
    image.resize(process.read(exe.base, image.data(), image.size()));
    Address slot = 0;
    for (std::size_t i = 0; i + 8 <= image.size() && !slot; i += 8) {
        Address v = 0;
        std::memcpy(&v, image.data() + i, 8);
        if (v == hunger) slot = exe.base + i;
    }
    REQUIRE(slot != 0);

    std::string error;
    auto injection = mmod::injection_template(process, modules, code, false, &error);
    REQUIRE(injection);
    const auto at = injection->find("// Your code here: it runs before the original code.");
    REQUIRE(at != std::string::npos);
    injection->replace(at, std::string("// Your code here: it runs before the original code.").size(),
                       "mov dword ptr [rcx], #5001");

    Spec spec;
    spec.title = "Practice trainer";
    spec.process = exeName();
    Cheat keep;
    keep.kind = Cheat::Kind::Value;
    keep.name = "Full hunger";
    keep.hotkey = "F7";
    keep.path = {exe.name, slot - exe.base, {0}};
    keep.type = mmod::ValueType::Int32;
    const std::int32_t value = 777;
    keep.bytes.resize(4);
    std::memcpy(keep.bytes.data(), &value, 4);
    Cheat aa;
    aa.kind = Cheat::Kind::AutoAssembler;
    aa.name = "Pin hunger";
    aa.script = *injection;
    Cheat lua;
    lua.kind = Cheat::Kind::Lua;
    lua.name = "Lua hunger";
    char text[256];
    std::snprintf(text, sizeof text,
                  "local t = createTimer(20, function() writeInteger(0x%llX, 4242) end)\n"
                  "function onDisable() writeInteger(0x%llX, 10) end\nprint('Lua cheat started')",
                  static_cast<unsigned long long>(hunger), static_cast<unsigned long long>(hunger));
    lua.script = text;
    Cheat broken;
    broken.kind = Cheat::Kind::Lua;
    broken.name = "Broken";
    broken.script = "this is not lua";
    spec.cheats = {keep, aa, lua, broken};

    Runtime runtime(spec);
    std::vector<std::string> log;
    runtime.setLog([&](const std::string& line) { log.push_back(line); });
    std::set<int> held;
    runtime.setKeysForTests([&](int key) { return held.contains(key); });
    int hotkeyPresses = 0;
    runtime.setHotkeyUsed([&](std::size_t, bool, bool) { ++hotkeyPresses; });

    // Not attached yet: cheats can't be switched on.
    CHECK(runtime.state() == Runtime::State::Waiting);
    CHECK_FALSE(runtime.set(0, true, &error));
    CHECK_THAT(error, ContainsSubstring("first"));

    runtime.setPidForTests(target.pid());
    run(runtime, 50ms);
    REQUIRE(runtime.state() == Runtime::State::Attached);
    CHECK(runtime.pid() == target.pid());

    // A frozen value: kept at 777 while the game drains it.
    REQUIRE(runtime.set(0, true, &error));
    run(runtime, 300ms);
    const auto kept = process.read<std::int32_t>(hunger).value_or(0);
    CHECK(kept >= 770);
    CHECK(kept <= 777);
    REQUIRE(runtime.set(0, false, &error));
    run(runtime, 300ms);
    CHECK(process.read<std::int32_t>(hunger).value_or(0) < 770);

    // The hotkey switches it on and off (once per press).
    held.insert(VK_F7);
    run(runtime, 100ms);
    CHECK(runtime.isOn(0));
    held.clear();
    run(runtime, 50ms);
    CHECK(runtime.isOn(0));
    held.insert(VK_F7);
    run(runtime, 50ms);
    CHECK_FALSE(runtime.isOn(0));
    held.clear();
    CHECK(hotkeyPresses == 2);  // the window beeps for each

    // An Auto Assembler cheat: [ENABLE] on, [DISABLE] off (the game's code put back).
    std::vector<std::uint8_t> original(16), now(16);
    process.read(code, original.data(), original.size());
    REQUIRE(runtime.set(1, true, &error));
    run(runtime, 200ms);
    CHECK(process.read<std::int32_t>(hunger).value_or(0) == 5000);
    REQUIRE(runtime.set(1, false, &error));
    process.read(code, now.data(), now.size());
    CHECK(now == original);

    // Lua: its timer runs; switching it off calls onDisable().
    REQUIRE(runtime.set(2, true, &error));
    run(runtime, 200ms);
    const auto luaValue = process.read<std::int32_t>(hunger).value_or(0);
    CHECK(luaValue >= 4230);
    CHECK(luaValue <= 4242);
    CHECK(std::find(log.begin(), log.end(), "Lua cheat started") != log.end());
    REQUIRE(runtime.set(2, false, &error));
    CHECK(process.read<std::int32_t>(hunger).value_or(0) <= 10);

    // A broken script stays off, with its error.
    CHECK_FALSE(runtime.set(3, true, &error));
    CHECK_FALSE(runtime.isOn(3));
    CHECK_FALSE(error.empty());

    // Everything off when the trainer closes: the code change is undone.
    REQUIRE(runtime.set(1, true, &error));
    REQUIRE(runtime.set(0, true, &error));
    runtime.allOff();
    CHECK_FALSE(runtime.isOn(0));
    CHECK_FALSE(runtime.isOn(1));
    process.read(code, now.data(), now.size());
    CHECK(now == original);

    // The game closes: the trainer waits for it again, with every cheat off.
    REQUIRE(runtime.set(0, true, &error));
    TerminateProcess(OpenProcess(PROCESS_TERMINATE, FALSE, target.pid()), 0);
    for (int i = 0; i < 100 && runtime.state() == Runtime::State::Attached; ++i) run(runtime, 20ms);
    CHECK(runtime.state() != Runtime::State::Attached);
    CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) { return l.find("has closed") != std::string::npos; }));
    CHECK_FALSE(runtime.isOn(0));
}

TEST_CASE("hotkey names read back as the same keys, punctuation keys included") {
    using mmod::scripting::hotkey_name;
    using mmod::scripting::parse_hotkey;
    CHECK(hotkey_name({VK_F5, VK_SHIFT, VK_CONTROL}) == "Ctrl+Shift+F5");  // modifiers first
    CHECK(hotkey_name({VK_MENU, VK_OEM_MINUS}) == "Alt+Minus");
    CHECK(hotkey_name({VK_PRIOR}) == "PageUp");
    CHECK(hotkey_name({VK_LBUTTON}).empty());  // no name: can't be a hotkey
    for (const std::vector<int>& keys : std::vector<std::vector<int>>{
             {VK_CONTROL, VK_SHIFT, '1'}, {VK_OEM_COMMA}, {VK_MENU, VK_OEM_3}, {VK_NUMPAD7}, {VK_F24}, {VK_OEM_4, VK_OEM_6},
             {VK_SPACE}, {VK_CONTROL, VK_ADD}}) {
        const std::string name = hotkey_name(keys);
        INFO(name);
        CHECK(parse_hotkey(name) == keys);
    }
}

TEST_CASE("people can change a trainer's hotkeys, and the trainer keeps them") {
    Spec spec;
    spec.title = "Rebind";
    spec.process = L"Nothing-here.exe";
    for (const char* name : {"Health", "Stamina", "Health"}) {
        Cheat c;
        c.kind = Cheat::Kind::Lua;
        c.name = name;
        c.script = "print('on')";
        spec.cheats.push_back(c);
    }
    spec.cheats[0].hotkey = "F6";
    spec.cheats[1].hotkey = "Home";
    const auto file = std::filesystem::temp_directory_path() / "mmod-test-hotkeys" / "Rebind (Nothing-here.exe).txt";
    std::filesystem::remove_all(file.parent_path());

    {
        Runtime runtime(spec);
        std::string error;
        CHECK(runtime.setHotkey(0, "shift+ctrl+1", &error));
        CHECK(runtime.spec().cheats[0].hotkey == "Ctrl+Shift+1");  // written the usual way
        CHECK(runtime.defaultHotkey(0) == "F6");
        CHECK_FALSE(runtime.setHotkey(1, "Ctrl+Shift+1", &error));  // Health has it
        CHECK_THAT(error, ContainsSubstring("Health"));
        CHECK(runtime.spec().cheats[1].hotkey == "Home");           // unchanged
        CHECK_FALSE(runtime.setHotkey(1, "Ctrl+Banana", &error));
        CHECK(runtime.setHotkey(1, "", &error));                     // no hotkey
        CHECK(runtime.setHotkey(2, "Minus", &error));                // the second "Health"
        REQUIRE(runtime.saveHotkeys(file, &error));
    }
    {
        Runtime runtime(spec);
        std::vector<std::string> log;
        runtime.setLog([&](const std::string& text) { log.push_back(text); });
        runtime.loadHotkeys(file);
        CHECK(runtime.spec().cheats[0].hotkey == "Ctrl+Shift+1");
        CHECK(runtime.spec().cheats[1].hotkey.empty());
        CHECK(runtime.spec().cheats[2].hotkey == "Minus");
        CHECK(log.empty());

        // The trainer's own hotkeys again: nothing left to keep.
        for (std::size_t i = 0; i < 3; ++i) REQUIRE(runtime.setHotkey(i, runtime.defaultHotkey(i), nullptr));
        REQUIRE(runtime.saveHotkeys(file, nullptr));
        CHECK_FALSE(std::filesystem::exists(file));
    }
    {
        // Two cheats that swapped keys, and a line for a cheat this trainer doesn't have.
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << "Health\tHome\nStamina\tF6\nGold\tF9\n";
        Runtime runtime(spec);
        std::vector<std::string> log;
        runtime.setLog([&](const std::string& text) { log.push_back(text); });
        runtime.loadHotkeys(file);
        CHECK(runtime.spec().cheats[0].hotkey == "Home");
        CHECK(runtime.spec().cheats[1].hotkey == "F6");
        REQUIRE(log.size() == 1);
        CHECK_THAT(log[0], ContainsSubstring("Gold"));
    }
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("a trainer takes in DLLs the game loads later, and Ctrl+F1 doesn't also press F1") {
    TestTarget target;
    const std::wstring dll = MMOD_HELPER_PATH_W;
    const std::wstring dllName = std::filesystem::path(dll).filename().wstring();

    Spec spec;
    spec.title = "Late DLL";
    spec.process = exeName();
    Cheat inDll;  // a value in a DLL the game hasn't loaded yet (its "MZ" header, written back unchanged)
    inDll.kind = Cheat::Kind::Value;
    inDll.name = "In the DLL";
    inDll.hotkey = "F1";
    inDll.path = {dllName, 0, {}};
    inDll.type = mmod::ValueType::Bytes;
    inDll.bytes = {'M', 'Z'};
    Cheat withCtrl = inDll;
    withCtrl.name = "With Ctrl";
    withCtrl.hotkey = "Ctrl+F1";
    withCtrl.path = {exeName(), 0, {}};
    spec.cheats = {inDll, withCtrl};

    Runtime runtime(spec);
    std::set<int> held;
    runtime.setKeysForTests([&](int key) { return held.contains(key); });
    runtime.setPidForTests(target.pid());
    run(runtime, 50ms);
    REQUIRE(runtime.state() == Runtime::State::Attached);
    std::string error;
    CHECK_FALSE(runtime.set(0, true, &error));  // not loaded yet

    loadInto(target.pid(), dll);  // the game loads the DLL now

    INFO(error);
    CHECK(runtime.set(0, true, &error));  // found now
    CHECK(runtime.isOn(0));
    REQUIRE(runtime.set(0, false, &error));

    // Ctrl+F1: only the Ctrl+F1 cheat, not the F1 one too.
    held = {VK_CONTROL, VK_F1};
    run(runtime, 100ms);
    CHECK(runtime.isOn(1));
    CHECK_FALSE(runtime.isOn(0));
    held.clear();
    run(runtime, 50ms);
    held = {VK_F1};
    run(runtime, 100ms);
    CHECK(runtime.isOn(0));
    CHECK(runtime.isOn(1));
}

TEST_CASE("a trainer switches everything off and leaves when anti-cheat loads into the game") {
    TestTarget target;
    const Address code = target.address("hunger", true);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto injection = mmod::injection_template(process, modules, code, false, &error);
    REQUIRE(injection);

    Spec spec;
    spec.title = "Anti-cheat";
    spec.process = exeName();
    Cheat aa;
    aa.kind = Cheat::Kind::AutoAssembler;
    aa.name = "Code change";
    aa.script = *injection;
    spec.cheats = {aa};

    Runtime runtime(spec);
    std::vector<std::string> log;
    runtime.setLog([&](const std::string& line) { log.push_back(line); });
    runtime.setPidForTests(target.pid());
    run(runtime, 50ms);
    REQUIRE(runtime.state() == Runtime::State::Attached);
    std::vector<std::uint8_t> original(16), now(16);
    process.read(code, original.data(), original.size());
    REQUIRE(runtime.set(0, true, &error));
    process.read(code, now.data(), now.size());
    REQUIRE(now != original);

    // A DLL named like PunkBuster's client (a copy of a harmless Windows DLL) loads into the game.
    const auto dir = std::filesystem::temp_directory_path() / L"mmod-trainer-ac";
    std::filesystem::create_directories(dir);
    const auto fake = dir / L"pbcl.dll";
    std::filesystem::copy_file(LR"(C:\Windows\System32\version.dll)", fake, std::filesystem::copy_options::overwrite_existing);
    loadInto(target.pid(), fake.wstring());

    for (int i = 0; i < 100 && runtime.state() == Runtime::State::Attached; ++i) run(runtime, 20ms);
    CHECK(runtime.state() == Runtime::State::AntiCheat);
    CHECK_FALSE(runtime.isOn(0));
    process.read(code, now.data(), now.size());
    CHECK(now == original);  // the code change was undone before leaving
    run(runtime, 1500ms);    // and it stays out
    CHECK(runtime.state() == Runtime::State::AntiCheat);
    CHECK_FALSE(runtime.set(0, true, &error));
    CHECK_THAT(error, ContainsSubstring("anti-cheat"));
}
