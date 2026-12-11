// Standalone trainers: the cheat list added to MMOD-Trainer.exe, and what a trainer does with it
// (against MMOD-TestTarget.exe, whose hunger drains 50 times a second).

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/unreal.hpp>
#include <mmod/core/autoassembler.hpp>
#include <mmod/core/helper.hpp>
#include <mmod/core/mono.hpp>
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

#include "menu.hpp"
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
    value.values = {{{L"Gäme.exe", 0x1A2B0, {0x30, -8}}, mmod::ValueType::Float, {0, 0, 0xC8, 0x42}, false},
                    {{L"Gäme.exe", 0x40, {}}, mmod::ValueType::Int8, {1}, true, "Flag", true}};
    value.choices = {{"Full", {{0, 0, 0xC8, 0x42}, {1}}}, {"Half", {{0, 0, 0x48, 0x42}, {0}}}};
    value.values[0].backups = {{L"Gäme.exe", 0x1A2C0, {0x30, -8}}, {L"Other.dll", 0x40, {}}};
    // Code signatures (chains that survive game updates) on the main chain and a backup.
    value.values[0].path.signature = "48 8B 05 ** ** ** ** | 48 85 C0";
    value.values[0].backups[1].signature = "8B 0D ** ** ** ** 85 C9";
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
    REQUIRE(back->cheats[0].values.size() == 2);
    CHECK(back->cheats[0].values[0].path == spec.cheats[0].values[0].path);
    CHECK(back->cheats[0].values[0].type == mmod::ValueType::Float);
    CHECK(back->cheats[0].values[0].bytes == spec.cheats[0].values[0].bytes);
    CHECK_FALSE(back->cheats[0].values[0].restore);
    CHECK(back->cheats[0].values[1].type == mmod::ValueType::Int8);
    CHECK(back->cheats[0].values[1].restore);
    CHECK(back->cheats[0].values[1].label == "Flag");
    CHECK(back->cheats[0].values[0].backups == spec.cheats[0].values[0].backups);
    CHECK(back->cheats[0].values[0].path.signature == "48 8B 05 ** ** ** ** | 48 85 C0");
    CHECK(back->cheats[0].values[0].backups[1].signature == "8B 0D ** ** ** ** 85 C9");
    CHECK(back->cheats[0].values[1].backups.empty());
    CHECK(back->cheats[0].values[1].editable);
    CHECK_FALSE(back->cheats[0].values[0].editable);
    REQUIRE(back->cheats[0].choices.size() == 2);
    CHECK(back->cheats[0].choices[1].label == "Half");
    CHECK(back->cheats[0].choices[1].bytes == spec.cheats[0].choices[1].bytes);
    CHECK(back->cheats[1].values.empty());
    CHECK(back->cheats[1].choices.empty());

    // A true/false in some bits of its byte keeps its bits; other types don't have any.
    {
        Spec bits = spec;
        bits.cheats[0].values[1].type = mmod::ValueType::Bool;
        bits.cheats[0].values[1].bitMask = 4;
        const auto again = mmod::trainer::read_spec(mmod::trainer::write_spec(bits));
        REQUIRE(again);
        CHECK(again->cheats[0].values[1].type == mmod::ValueType::Bool);
        CHECK(again->cheats[0].values[1].bitMask == 4);
        CHECK(again->cheats[0].values[0].bitMask == 0);
    }

    // Choices that don't match the values (one per value, each as long as it) are refused.
    {
        Spec bad = spec;
        bad.cheats[0].choices[1].bytes.pop_back();
        std::string error;
        CHECK_FALSE(mmod::trainer::read_spec(mmod::trainer::write_spec(bad), &error));
        CHECK_THAT(error, ContainsSubstring("choices"));
        bad = spec;
        bad.cheats[0].choices[0].bytes[0].push_back(0);
        CHECK_FALSE(mmod::trainer::read_spec(mmod::trainer::write_spec(bad), &error));
    }
    CHECK(back->cheats[0].hotkey == "F1");
    CHECK(back->cheats[1].kind == Cheat::Kind::Lua);
    CHECK(back->cheats[1].script == "print('hi')");

    // Trainers made by earlier versions (format 1: one value per cheat; 2: several values with
    // "restore") still load.
    for (const std::uint32_t format : {1u, 2u}) {
        std::vector<std::uint8_t> v1;
        auto u32 = [&](std::uint32_t x) { v1.insert(v1.end(), reinterpret_cast<std::uint8_t*>(&x), reinterpret_cast<std::uint8_t*>(&x) + 4); };
        auto u64 = [&](std::uint64_t x) { v1.insert(v1.end(), reinterpret_cast<std::uint8_t*>(&x), reinterpret_cast<std::uint8_t*>(&x) + 8); };
        auto text = [&](const std::string& t) { u32(static_cast<std::uint32_t>(t.size())); v1.insert(v1.end(), t.begin(), t.end()); };
        u32(format);
        text("Old");
        text("Game.exe");
        u32(2);
        v1.push_back(1);  // a value
        text("Health");
        text("F1");
        if (format == 2) u32(1);  // how many values
        text("Game.exe");
        u64(0x1A2B0);
        u32(1);
        u64(0x30);
        text("int32");
        u32(4);
        v1.insert(v1.end(), {100, 0, 0, 0});
        if (format == 2) v1.push_back(0);  // restore
        text("");
        v1.push_back(3);  // Lua (format 1: with the empty value every cheat had)
        text("Gold");
        text("");
        if (format == 1) {
            text("");
            u64(0);
            u32(0);
            text("int32");
            u32(0);
        } else {
            u32(0);
        }
        text("print(1)");
        std::string error;
        const auto old = mmod::trainer::read_spec(v1, &error);
        INFO(error);
        REQUIRE(old);
        REQUIRE(old->cheats.size() == 2);
        REQUIRE(old->cheats[0].values.size() == 1);
        CHECK(old->cheats[0].values[0].path == mmod::PointerPath{L"Game.exe", 0x1A2B0, {0x30}});
        CHECK(old->cheats[0].values[0].bytes == std::vector<std::uint8_t>{100, 0, 0, 0});
        CHECK_FALSE(old->cheats[0].values[0].restore);
        CHECK(old->cheats[1].values.empty());
        CHECK(old->cheats[1].script == "print(1)");
        CHECK(old->cheats[0].choices.empty());
        CHECK_FALSE(old->cheats[0].values[0].editable);
    }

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
    const std::int32_t value = 777;
    keep.values.push_back({{exe.name, slot - exe.base, {0}}, mmod::ValueType::Int32, {}, false});
    keep.values[0].bytes.resize(4);
    std::memcpy(keep.values[0].bytes.data(), &value, 4);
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
    inDll.values = {{{dllName, 0, {}}, mmod::ValueType::Bytes, {'M', 'Z'}, false}};
    Cheat withCtrl = inDll;
    withCtrl.name = "With Ctrl";
    withCtrl.hotkey = "Ctrl+F1";
    withCtrl.values[0].path = {exeName(), 0, {}};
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

TEST_CASE("a trainer cheat keeps several values together and can put them back when switched off") {
    TestTarget target;
    const Address health = target.address("health");
    REQUIRE(health != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    // The player is on the heap; the EXE points to it (g_player): health at +0, stamina at +4.
    const mmod::ModuleInfo& exe = modules.modules().front();
    std::vector<std::uint8_t> image(exe.size);
    image.resize(process.read(exe.base, image.data(), image.size()));
    Address slot = 0;
    for (std::size_t i = 0; i + 8 <= image.size() && !slot; i += 8) {
        Address v = 0;
        std::memcpy(&v, image.data() + i, 8);
        if (v == health) slot = exe.base + i;
    }
    REQUIRE(slot != 0);
    const std::int32_t healthBefore = process.read<std::int32_t>(health).value_or(0);
    const float staminaBefore = process.read<float>(health + 4).value_or(0);

    Cheat both;
    both.kind = Cheat::Kind::Value;
    both.name = "Both";
    mmod::trainer::HeldValue h{{exe.name, slot - exe.base, {0}}, mmod::ValueType::Int32, {}, true};  // put back
    const std::int32_t lots = 5000;
    h.bytes.assign(reinterpret_cast<const std::uint8_t*>(&lots), reinterpret_cast<const std::uint8_t*>(&lots) + 4);
    mmod::trainer::HeldValue st{{exe.name, slot - exe.base, {4}}, mmod::ValueType::Float, {}, false};  // left as is
    const float full = 999.5f;
    st.bytes.assign(reinterpret_cast<const std::uint8_t*>(&full), reinterpret_cast<const std::uint8_t*>(&full) + 4);
    both.values = {h, st};
    // Health's main chain is broken (a DLL that isn't there), but its backups lead to it.
    both.values[0].backups = {both.values[0].path, both.values[0].path};
    both.values[0].path = {L"NotLoaded.dll", 0x10, {0}};
    Cheat lost = both;  // one of its values can't be found: nothing is changed
    lost.name = "Lost";
    lost.values.push_back({{L"NotLoaded.dll", 0, {}}, mmod::ValueType::Int32, {1, 0, 0, 0}, true});
    lost.values[0].backups.clear();  // and here not even Health can be found
    Spec spec;
    spec.title = "Together";
    spec.process = exeName();
    spec.cheats = {both, lost};

    Runtime runtime(spec);
    runtime.setKeysForTests([](int) { return false; });
    runtime.setPidForTests(target.pid());
    run(runtime, 50ms);
    REQUIRE(runtime.state() == Runtime::State::Attached);
    std::string error;

    CHECK_FALSE(runtime.set(1, true, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == healthBefore);
    CHECK(process.read<float>(health + 4).value_or(0) == staminaBefore);

    REQUIRE(runtime.set(0, true, &error));
    process.write(health, std::int32_t{1});  // the game changes it: kept anyway
    run(runtime, 200ms);
    CHECK(process.read<std::int32_t>(health).value_or(0) == lots);
    CHECK(process.read<float>(health + 4).value_or(0) == full);

    REQUIRE(runtime.set(0, false, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == healthBefore);  // put back
    CHECK(process.read<float>(health + 4).value_or(0) == full);             // just no longer kept
    process.write(health + 4, staminaBefore);
}

TEST_CASE("a trainer's in-game menu picks a cheat with the arrows and switches it with Enter") {
    TestTarget target;
    const Address health = target.address("health");
    REQUIRE(health != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    const mmod::ModuleInfo& exe = modules.modules().front();
    // The player is on the heap; the EXE points to it (g_player).
    std::vector<std::uint8_t> image(exe.size);
    image.resize(process.read(exe.base, image.data(), image.size()));
    Address slot = 0;
    for (std::size_t i = 0; i + 8 <= image.size() && !slot; i += 8) {
        Address v = 0;
        std::memcpy(&v, image.data() + i, 8);
        if (v == health) slot = exe.base + i;
    }
    REQUIRE(slot != 0);
    const std::int32_t before = process.read<std::int32_t>(health).value_or(0);

    Cheat keep;
    keep.kind = Cheat::Kind::Value;
    keep.name = "Lots of health";
    keep.hotkey = "F5";
    const std::int32_t lots = 4321;
    mmod::trainer::HeldValue h{{exe.name, slot - exe.base, {0}}, mmod::ValueType::Int32, {}, true};
    h.bytes.assign(reinterpret_cast<const std::uint8_t*>(&lots), reinterpret_cast<const std::uint8_t*>(&lots) + 4);
    keep.values = {h};
    Cheat other = keep;
    other.name = "Other";
    other.hotkey.clear();
    Spec spec;
    spec.title = "Menu";
    spec.process = exeName();
    spec.cheats = {keep, other};
    Runtime runtime(spec);
    runtime.setKeysForTests([](int) { return false; });
    runtime.setPidForTests(target.pid());
    run(runtime, 50ms);
    REQUIRE(runtime.state() == Runtime::State::Attached);

    mmod::trainer::Menu menu;
    auto lines = menu.lines(runtime);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].picked);
    CHECK(lines[0].name == "Lots of health");
    CHECK(lines[0].state == "off");
    CHECK(lines[0].value == "4321");
    CHECK(lines[0].hotkey == "F5");
    // The arrows go round: up from the first is the last.
    menu.up(2);
    CHECK(menu.picked(2) == 1);
    menu.down(2);
    CHECK(menu.picked(2) == 0);
    // Enter switches the picked one on, and again off (the game's value put back).
    std::string error;
    REQUIRE(menu.use(runtime, &error));
    lines = menu.lines(runtime);
    CHECK(lines[0].state == "ON");
    CHECK(lines[0].on);
    run(runtime, 100ms);
    CHECK(process.read<std::int32_t>(health).value_or(0) == lots);
    REQUIRE(menu.use(runtime, &error));
    CHECK(menu.lines(runtime)[0].state == "off");
    CHECK(process.read<std::int32_t>(health).value_or(0) == before);
    // A cheat list that got shorter keeps the pick in range.
    menu.down(2);
    CHECK(menu.picked(1) == 0);
}

TEST_CASE("a trainer cheat's choices and typed values change what it keeps, and still put back the game's own") {
    TestTarget target;
    const Address health = target.address("health");
    REQUIRE(health != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    const mmod::ModuleInfo& exe = modules.modules().front();
    std::vector<std::uint8_t> image(exe.size);
    image.resize(process.read(exe.base, image.data(), image.size()));
    Address slot = 0;
    for (std::size_t i = 0; i + 8 <= image.size() && !slot; i += 8) {
        Address v = 0;
        std::memcpy(&v, image.data() + i, 8);
        if (v == health) slot = exe.base + i;
    }
    REQUIRE(slot != 0);
    const std::int32_t healthBefore = process.read<std::int32_t>(health).value_or(0);
    auto bytesOf = [](std::int32_t v) {
        return std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&v), reinterpret_cast<const std::uint8_t*>(&v) + 4);
    };

    Cheat c;
    c.kind = Cheat::Kind::Value;
    c.name = "Health";
    c.values = {{{exe.name, slot - exe.base, {0}}, mmod::ValueType::Int32, bytesOf(500), true, "Health", true}};
    c.choices = {{"500", {bytesOf(500)}}, {"9000", {bytesOf(9000)}}};
    Cheat fixed = c;  // not editable, no choices
    fixed.name = "Fixed";
    fixed.values[0].editable = false;
    fixed.choices.clear();
    Spec spec;
    // A true/false value (here health's lowest byte), which people can switch in the trainer.
    Cheat flag;
    flag.kind = Cheat::Kind::Value;
    flag.name = "Flag";
    flag.values = {{{exe.name, slot - exe.base, {0}}, mmod::ValueType::Bool, {1}, true, "Flag", true}};
    // And one in a single bit of that byte (as Unreal keeps bools): the byte's other bits are left alone.
    Cheat bit = flag;
    bit.name = "Bit";
    bit.values[0].bitMask = 0x02;
    spec.title = "Choices";
    spec.process = exeName();
    spec.cheats = {c, fixed, flag, bit};

    Runtime runtime(spec);
    runtime.setKeysForTests([](int) { return false; });
    runtime.setPidForTests(target.pid());
    run(runtime, 50ms);
    REQUIRE(runtime.state() == Runtime::State::Attached);
    std::string error;
    CHECK(runtime.choice(0) == 0);
    CHECK(runtime.choice(1) == -1);
    CHECK(runtime.valueText(0) == "500");

    // Picked while off: kept from when it goes on.
    REQUIRE(runtime.setChoice(0, 1, &error));
    CHECK(runtime.valueText(0) == "9000");
    CHECK(process.read<std::int32_t>(health).value_or(0) == healthBefore);
    REQUIRE(runtime.set(0, true, &error));
    run(runtime, 100ms);
    CHECK(process.read<std::int32_t>(health).value_or(0) == 9000);

    // Changed while on: at once, and "Put back" still restores the game's value, not the last choice.
    REQUIRE(runtime.setChoice(0, 0, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == 500);
    REQUIRE(runtime.setValue(0, 0, "1234", &error));
    CHECK(runtime.choice(0) == -1);
    CHECK(process.read<std::int32_t>(health).value_or(0) == 1234);
    run(runtime, 100ms);
    CHECK(process.read<std::int32_t>(health).value_or(0) == 1234);
    REQUIRE(runtime.set(0, false, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == healthBefore);

    // Refused: not a number, a value that isn't editable, a choice that isn't there.
    CHECK_FALSE(runtime.setValue(0, 0, "lots", &error));
    CHECK_FALSE(runtime.setValue(0, 0, "??", &error));
    CHECK_FALSE(runtime.setValue(1, 0, "5", &error));
    CHECK_THAT(error, ContainsSubstring("can't be changed"));
    CHECK_FALSE(runtime.setChoice(1, 0, &error));
    CHECK_FALSE(runtime.setChoice(0, 2, &error));
    CHECK(runtime.valueText(0) == "1234");

    // True/false: switched with true or false (the trainer's tick box), shown so, put back when off.
    process.write(health, std::int32_t{256});  // its lowest byte is 0: false
    CHECK(runtime.valueText(2) == "true");
    REQUIRE(runtime.setValue(2, 0, "false", &error));
    CHECK(runtime.valueText(2) == "false");
    REQUIRE(runtime.setValue(2, 0, "true", &error));
    REQUIRE(runtime.set(2, true, &error));
    CHECK(process.read<std::uint8_t>(health).value_or(0) == 1);
    REQUIRE(runtime.set(2, false, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == 256);
    CHECK_FALSE(runtime.setValue(2, 0, "maybe", &error));

    process.write(health, std::int32_t{0x105});  // bits 0 and 2 of the lowest byte: other values
    REQUIRE(runtime.set(3, true, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == 0x107);
    process.write(health, std::int32_t{0x100});  // the game changes the others and clears ours
    run(runtime, 200ms);
    CHECK(process.read<std::int32_t>(health).value_or(0) == 0x102);  // ours set again, the rest as the game left them
    process.write(health, std::int32_t{0x10B});  // the game sets bit 3 meanwhile
    REQUIRE(runtime.set(3, false, &error));
    CHECK(process.read<std::int32_t>(health).value_or(0) == 0x109);  // put back: ours off again, bit 3 kept
    process.write(health, healthBefore);
}

TEST_CASE("a trainer runs a Unity game's functions, once per press, with the picked choice's arguments") {
    TestTarget target(L"--mono");  // a fake Unity game (see tools/fake_mono)
    auto process = mmod::Process::open(target.pid());
    const Address gold = target.address("mono player") + 0x14;
    const std::int32_t before = process.read<std::int32_t>(gold).value_or(0);

    Cheat give;
    give.kind = Cheat::Kind::Call;
    give.name = "Give gold";
    give.hotkey = "F6";
    give.method = "Game.GameManager:AddGold";
    give.arguments = {"1"};
    give.choices = {{"Some", {}, {"10"}}, {"Lots", {}, {"1000"}}};
    Cheat hurt = give;  // a method of an object: the player the game manager holds
    hurt.name = "Hurt";
    hurt.hotkey.clear();
    hurt.method = "Game.PlayerStats:TakeDamage";
    hurt.on = "mono:Game.GameManager.instance.player";
    hurt.arguments = {"5"};
    hurt.choices.clear();
    Cheat broken = give;
    broken.name = "Broken";
    broken.hotkey.clear();
    broken.method = "Game.GameManager:Fail";
    broken.arguments.clear();
    broken.choices.clear();
    Spec spec;
    spec.title = "Calls";
    spec.process = exeName();
    spec.cheats = {give, broken, hurt};
    // Through the file, as a trainer gets it.
    const auto back = mmod::trainer::read_spec(mmod::trainer::write_spec(spec));
    REQUIRE(back);
    REQUIRE(back->cheats[0].kind == Cheat::Kind::Call);
    CHECK(back->cheats[0].method == give.method);
    CHECK(back->cheats[0].choices[1].arguments == std::vector<std::string>{"1000"});
    CHECK(back->cheats[2].on == hurt.on);

    std::string error;
    {
        Runtime runtime(*back);
        std::vector<std::string> log;
        runtime.setLog([&](const std::string& line) { log.push_back(line); });
        std::set<int> held;
        runtime.setKeysForTests([&](int key) { return held.contains(key); });
        runtime.setPidForTests(target.pid());
        run(runtime, 50ms);
        REQUIRE(runtime.state() == Runtime::State::Attached);
        CHECK(runtime.valueText(0) == "AddGold(10)");

        // Without the helper it can't.
        CHECK_FALSE(runtime.set(0, true, &error));
        CHECK_THAT(error, ContainsSubstring("helper is missing"));
        runtime.setHelperPath(MMOD_HELPER_PATH_W);

        // Ticked: runs once and isn't "on".
        INFO(error);
        REQUIRE(runtime.set(0, true, &error));
        CHECK_FALSE(runtime.isOn(0));
        CHECK(process.read<std::int32_t>(gold) == before + 10);
        CHECK(mmod::helper_loaded(process));

        // The hotkey runs it again (once per press), with the choice picked now.
        REQUIRE(runtime.setChoice(0, 1, &error));
        CHECK(runtime.valueText(0) == "AddGold(1000)");
        int beeps = 0;
        runtime.setHotkeyUsed([&](std::size_t, bool on, bool ok) { beeps += on && ok ? 1 : 0; });
        held.insert(VK_F6);
        run(runtime, 100ms);
        held.clear();
        run(runtime, 50ms);
        CHECK(process.read<std::int32_t>(gold) == before + 1010);
        CHECK(beeps == 1);

        // On an object.
        const Address health = target.address("mono player") + 0x10;
        const float hp = process.read<float>(health).value_or(0);
        REQUIRE(runtime.set(2, true, &error));
        CHECK(process.read<float>(health) == hp - 5);
        process.write(health, hp);

        // The game's exception is reported; nothing is left on.
        CHECK_FALSE(runtime.set(1, true, &error));
        CHECK_THAT(error, ContainsSubstring("InvalidOperationException"));
        CHECK_FALSE(runtime.isOn(1));
        CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) { return l.find("Give gold (Lots): done") != std::string::npos; }));
    }
    // Closing the trainer takes MMOD's helper out of the game again.
    CHECK_FALSE(mmod::helper_loaded(process));
    CHECK(target.running());
}

TEST_CASE("a trainer's Lua scripts reach a Unity game's C# code (mono.*, mono: paths)") {
    TestTarget target(L"--mono");
    auto process = mmod::Process::open(target.pid());
    const Address gold = target.address("mono player") + 0x14;
    const std::int32_t before = process.read<std::int32_t>(gold).value_or(0);

    Cheat lua;
    lua.kind = Cheat::Kind::Lua;
    lua.name = "Rich";
    lua.script = R"(
        print('health', mono.read('Game.GameManager.instance.player.health'))
        writeInteger('mono:Game.GameManager.instance.player.gold', 5000)
        mono.call('Game.GameManager:AddGold', 7)
        print('gold', readInteger('mono:Game.GameManager.instance.player.gold'))
    )";
    Spec spec;
    spec.title = "Lua and C#";
    spec.process = exeName();
    spec.cheats = {lua};
    std::string error;
    {
        Runtime runtime(spec);
        std::vector<std::string> log;
        runtime.setLog([&](const std::string& line) { log.push_back(line); });
        runtime.setKeysForTests([](int) { return false; });
        runtime.setHelperPath(MMOD_HELPER_PATH_W);
        runtime.setPidForTests(target.pid());
        run(runtime, 50ms);
        REQUIRE(runtime.state() == Runtime::State::Attached);
        INFO(error);
        REQUIRE(runtime.set(0, true, &error));
        CHECK(process.read<std::int32_t>(gold) == 5007);
        CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) { return l.find("health\t100.0") != std::string::npos; }));
        CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) { return l.find("gold\t5007") != std::string::npos; }));
        REQUIRE(runtime.set(0, false, &error));
    }
    CHECK(process.read<std::int32_t>(gold) == 5007);  // a script's writes stay (only Undo in MMOD puts them back)
    CHECK_FALSE(mmod::helper_loaded(process));
    process.write(gold, before);
}

TEST_CASE("a trainer leaves MMOD's helper in the game, and finds it again if it was taken out") {
    TestTarget target(L"--mono");
    auto process = mmod::Process::open(target.pid());
    const Address gold = target.address("mono player") + 0x14;
    std::string error;
    // MMOD connected first (its helper is in the game).
    auto mmodClient = mmod::mono::Client::attach(process, mmod::ModuleMap(process.modules()), MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(mmodClient);

    Cheat give;
    give.kind = Cheat::Kind::Call;
    give.name = "Give gold";
    give.method = "Game.GameManager:AddGold";
    give.arguments = {"1"};
    Spec spec;
    spec.title = "Shared helper";
    spec.process = exeName();
    spec.cheats = {give};
    {
        Runtime runtime(spec);
        runtime.setKeysForTests([](int) { return false; });
        runtime.setHelperPath(MMOD_HELPER_PATH_W);
        runtime.setPidForTests(target.pid());
        run(runtime, 50ms);
        REQUIRE(runtime.state() == Runtime::State::Attached);
        const std::int32_t before = process.read<std::int32_t>(gold).value_or(0);
        REQUIRE(runtime.set(0, true, &error));
        CHECK(process.read<std::int32_t>(gold) == before + 1);

        // MMOD takes its helper out (it detached): the trainer loads it again when it needs it.
        REQUIRE(mmodClient->helper().unload(process, &error));
        mmodClient.reset();
        CHECK_FALSE(mmod::helper_loaded(process));
        REQUIRE(runtime.set(0, true, &error));
        CHECK(process.read<std::int32_t>(gold) == before + 2);
        CHECK(mmod::helper_loaded(process));
    }
    // The trainer loaded that one itself: it's gone with the trainer.
    CHECK_FALSE(mmod::helper_loaded(process));

    // But one MMOD loaded stays when the trainer closes.
    mmodClient = mmod::mono::Client::attach(process, mmod::ModuleMap(process.modules()), MMOD_HELPER_PATH_W, &error);
    REQUIRE(mmodClient);
    {
        Runtime runtime(spec);
        runtime.setKeysForTests([](int) { return false; });
        runtime.setHelperPath(MMOD_HELPER_PATH_W);
        runtime.setPidForTests(target.pid());
        run(runtime, 50ms);
        REQUIRE(runtime.set(0, true, &error));
    }
    CHECK(mmod::helper_loaded(process));
    CHECK(mmodClient->helper().ping(&error));
    mmodClient->helper().unload(process, nullptr);
}

// 32-bit games: a trainer follows their 4-byte pointers and runs their functions with the 32-bit helper.
TEST_CASE("a trainer works in 32-bit games: chains and game functions") {
    TestTarget target(L"--il2cpp", MMOD_TEST_TARGET32_PATH_W);
    auto process = mmod::Process::open(target.pid());
    REQUIRE(process.pointer_size() == 4);
    const Address player = target.address("mono player");
    REQUIRE(player != 0);
    const Address gold = player + 0xC;  // after the 8-byte header and the float health

    // A value cheat through a chain: the static instance -> player -> gold.
    std::string error;
    auto client = mmod::mono::Client::attach(process, mmod::ModuleMap(process.modules()), MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(client);
    const auto path = mmod::mono::resolve_path(*client, process, "il2cpp:Game.GameManager.instance.player.gold", &error);
    REQUIRE(path);
    REQUIRE(mmod::resolve(process, mmod::ModuleMap(), path->path) == gold);
    client->helper().unload(process, nullptr);
    client.reset();

    Cheat rich;
    rich.name = "Rich";
    mmod::trainer::HeldValue v;
    v.path = path->path;
    v.type = mmod::ValueType::Int32;
    v.bytes = {0x39, 0x05, 0, 0};  // 1337
    rich.values = {v};
    Cheat give;
    give.kind = Cheat::Kind::Call;
    give.name = "Give gold";
    give.method = "Game.GameManager:AddGold";
    give.arguments = {"3"};
    Spec spec;
    spec.title = "32-bit";
    spec.process = exeName();
    spec.cheats = {rich, give};
    {
        Runtime runtime(spec);
        runtime.setPidForTests(target.pid());
        runtime.setHelperPath(MMOD_HELPER_PATH_W);
        run(runtime, 50ms);
        REQUIRE(runtime.state() == Runtime::State::Attached);
        REQUIRE(runtime.set(0, true, &error));
        run(runtime, 50ms);
        CHECK(process.read<std::int32_t>(gold) == 1337);
        REQUIRE(runtime.set(0, false, &error));
        INFO(error);
        REQUIRE(runtime.set(1, true, &error));
        CHECK(process.read<std::int32_t>(gold) == 1340);
    }
    CHECK_FALSE(mmod::helper_loaded(process));
    CHECK(target.running());
}
TEST_CASE("a trainer's ready-made Unreal cheats: fly through walls on and off") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto reader = mmod::unreal::Reader::attach(process, modules, &error);
    REQUIRE(reader);
    const Address pawn = reader->player_pawn();
    const Address movement = process.read<Address>(pawn + 0x4D0).value_or(0);
    REQUIRE(movement);

    Cheat fly;
    fly.kind = Cheat::Kind::Lua;
    fly.name = "Fly through walls";
    fly.script = "assert(unreal.fly(true, true))\nfunction onDisable() unreal.fly(false) end\n";  // as Export Trainer writes it
    Spec spec;
    spec.title = "Unreal ready-made";
    spec.process = exeName();
    spec.cheats = {fly};
    {
        Runtime runtime(spec);
        runtime.setKeysForTests([](int) { return false; });
        runtime.setHelperPath(MMOD_HELPER_PATH_W);
        runtime.setPidForTests(target.pid());
        run(runtime, 50ms);
        REQUIRE(runtime.state() == Runtime::State::Attached);
        INFO(error);
        REQUIRE(runtime.set(0, true, &error));
        CHECK(process.read<std::uint8_t>(movement + 0x201) == 5);  // Flying
        REQUIRE(runtime.set(0, false, &error));
        CHECK(process.read<std::uint8_t>(movement + 0x201) == 1);  // Walking again
    }
}
