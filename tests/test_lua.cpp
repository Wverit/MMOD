// The Lua engine: the language sandbox, owners, timers and errors on their own, then the memory,
// Unreal and Auto Assembler functions against MMOD-TestTarget.exe.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/scripting/lua_engine.hpp>
#include <mmod/scripting/gamepad.hpp>

#include <algorithm>
#include <chrono>
#include <set>
#include <thread>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;
using mmod::Address;
using mmod::scripting::LuaEngine;
using mmod::scripting::LuaHost;
using mmod::scripting::LuaResult;

namespace {

struct TestHost final : LuaHost {
    std::vector<std::pair<std::string, std::string>> printed;  // owner, text
    std::vector<mmod::scripting::LuaListEntry> list;
    void print(const std::string& owner, const std::string& text) override { printed.emplace_back(owner, text); }
    std::vector<mmod::scripting::LuaListEntry> addressList() override { return list; }
    bool addAddress(const std::string& target, const std::string& type, const std::string& description,
                    std::string*) override {
        list.push_back({description, target, type, "1", false});
        return true;
    }
    bool setAddressFrozen(int index, bool frozen, std::string*) override {
        list.at(static_cast<std::size_t>(index)).frozen = frozen;
        return true;
    }
    std::optional<mmod::StructDef> structDef(const std::string& name) override {
        if (name != "Player") return std::nullopt;
        mmod::StructDef def;
        def.name = "Player";
        def.size = 0x20;
        def.fields = {{0, mmod::ValueType::Int32, 4, false, "health", "", 0},
                      {4, mmod::ValueType::Float, 4, false, "stamina", "", 0},
                      {8, mmod::ValueType::Double, 8, false, "gold", "", 0}};
        return def;
    }
    bool saw(const std::string& text) const {
        return std::any_of(printed.begin(), printed.end(), [&](const auto& p) { return p.second == text; });
    }
};

void pump(LuaEngine& engine, std::chrono::milliseconds time) {
    const auto end = std::chrono::steady_clock::now() + time;
    while (std::chrono::steady_clock::now() < end) {
        engine.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::unique_ptr<mmod::unreal::Reader> attachUnreal(const mmod::Process& process, mmod::ModuleMap* modules) {
    std::string error;
    for (int attempt = 0; attempt < 50; ++attempt) {
        *modules = mmod::ModuleMap(process.modules());
        if (auto reader = mmod::unreal::Reader::attach(process, *modules, &error)) return reader;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    FAIL("attach failed: " << error);
    return nullptr;
}

}  // namespace

TEST_CASE("Lua runs scripts, prints, and reports errors with their line") {
    TestHost host;
    LuaEngine lua(host);

    auto r = lua.run("print('hello', 1 + 1)\nprint(string.format('%d%%', 50))", "Test");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"hello\t2", "50%"});
    CHECK(host.saw("hello\t2"));

    r = lua.run("local a = 1\nlocal b = = 2", "Broken");
    CHECK_FALSE(r.ok);
    CHECK(r.line == 2);
    CHECK_THAT(r.error, ContainsSubstring("unexpected symbol"));

    r = lua.run("local x = 1\n\nnoSuchFunction()", "Runtime");
    CHECK_FALSE(r.ok);
    CHECK(r.line == 3);
    CHECK_THAT(r.error, ContainsSubstring("noSuchFunction"));

    r = lua.run("error('my problem')", "Thrower");
    CHECK(r.line == 1);
    CHECK(r.error == "my problem");

    // MMOD's functions turn bad input into errors at the script's line.
    r = lua.run("\nscan.first('nonsense', 'exact', 1)", "BadScan");
    CHECK_FALSE(r.ok);
    CHECK(r.line == 2);

    // Checking only parses.
    CHECK(LuaEngine::check("print(1)", "C").ok);
    const auto bad = LuaEngine::check("if then", "C");
    CHECK_FALSE(bad.ok);
    CHECK(bad.line == 1);
}

TEST_CASE("Lua's console keeps globals and shows values; scripts have their own globals") {
    TestHost host;
    LuaEngine lua(host);
    REQUIRE(lua.run("x = 41", "Console", true).ok);
    auto r = lua.run("x + 1", "Console", true);
    REQUIRE(r.ok);
    CHECK(r.values == std::vector<std::string>{"42"});
    r = lua.run("'a', 2, nil", "Console", true);
    CHECK(r.values == std::vector<std::string>{"a", "2", "nil"});

    // Another owner doesn't see the console's x, and a script's globals start fresh each run.
    CHECK(lua.run("print(x)", "Other").output == std::vector<std::string>{"nil"});
    REQUIRE(lua.run("y = 5", "Other").ok);
    CHECK(lua.run("print(y)", "Other").output == std::vector<std::string>{"nil"});
}

TEST_CASE("Lua scripts can't reach files, programs or binary chunks") {
    TestHost host;
    LuaEngine lua(host);
    const auto r = lua.run(R"(
        print(io, os.execute, os.remove, os.getenv, require, dofile, loadfile, debug, package)
        print(type(os.clock()), type(os.time()))
        print(load(string.dump(function() end)))
        print(load('return 6 * 7')())
    )", "Sandbox");
    REQUIRE(r.ok);
    REQUIRE(r.output.size() == 4);
    CHECK(r.output[0] == "nil\tnil\tnil\tnil\tnil\tnil\tnil\tnil\tnil");
    CHECK(r.output[1] == "number\tnumber");
    CHECK_THAT(r.output[2], ContainsSubstring("attempt to load a binary chunk"));
    CHECK(r.output[3] == "42");
}

TEST_CASE("Lua stops a script that runs too long") {
    TestHost host;
    LuaEngine lua(host);
    lua.setTimeLimits(std::chrono::milliseconds(300), std::chrono::milliseconds(100));
    const auto start = std::chrono::steady_clock::now();
    auto r = lua.run("local n = 0\nwhile true do n = n + 1 end", "Loop");
    CHECK_FALSE(r.ok);
    CHECK_THAT(r.error, ContainsSubstring("stopped"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    // sleep() counts towards the limit: within it is fine, past it is stopped.
    r = lua.run("sleep(100) sleep(100) print('awake')", "Sleeper");
    CHECK(r.ok);
    r = lua.run("sleep(200) sleep(200) print('awake')", "Oversleeper");
    CHECK_FALSE(r.ok);
    // The engine still works afterwards, and a timer that loops forever is stopped on its own.
    REQUIRE(lua.run("createTimer(20, function() while true do end end)", "BadTimer").ok);
    CHECK(lua.isActive("BadTimer"));
    pump(lua, std::chrono::milliseconds(400));
    CHECK_FALSE(lua.isActive("BadTimer"));
    CHECK(std::any_of(host.printed.begin(), host.printed.end(),
                      [](const auto& p) { return p.first == "BadTimer" && p.second.find("stopped") != std::string::npos; }));
    CHECK(lua.run("print('fine')", "After").ok);
}

TEST_CASE("Lua's time limit can't be caught, slept or scanned past") {
    TestHost host;
    LuaEngine lua(host);
    lua.setTimeLimits(std::chrono::milliseconds(300), std::chrono::milliseconds(100));
    const auto start = std::chrono::steady_clock::now();
    // Catching the first stop doesn't buy another loop.
    auto r = lua.run("pcall(function() while true do end end)\nwhile true do end", "Catcher");
    CHECK_FALSE(r.ok);
    CHECK_THAT(r.error, ContainsSubstring("stopped"));
    r = lua.run("while true do pcall(function() while true do end end) end", "Catcher2");
    CHECK_FALSE(r.ok);
    // A loop of sleeps is stopped too.
    r = lua.run("while true do sleep(50) end", "Sleeper");
    CHECK_FALSE(r.ok);
    CHECK_THAT(r.error, ContainsSubstring("stopped"));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    CHECK(lua.run("print('still fine')", "After").ok);
}

TEST_CASE("Lua's load() runs code in the script's own globals") {
    TestHost host;
    LuaEngine lua(host);
    REQUIRE(lua.run("load('count = 5; print = nil')()\nassert(count == 5)", "A").ok);
    auto r = lua.run("print(count)", "B");  // B still has print, and no count
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"nil"});
    // With an explicit environment, that one is used.
    r = lua.run("local env = {}\nload('x = 1', 'chunk', 't', env)()\nprint(env.x, x)", "C");
    CHECK(r.output == std::vector<std::string>{"1\tnil"});
}

TEST_CASE("Lua timers run, stop, and belong to their script; onDisable runs on stop") {
    TestHost host;
    LuaEngine lua(host);
    REQUIRE(lua.run(R"(
        local n = 0
        local t
        t = createTimer(20, function()
          n = n + 1
          print('tick ' .. n)
          if n == 3 then t:stop() end
        end)
        createTimer(function() print('other') end, 30)
        function onDisable() print('bye') end
    )", "Ticker").ok);
    CHECK(lua.isActive("Ticker"));
    pump(lua, std::chrono::milliseconds(300));
    CHECK(host.saw("tick 3"));
    CHECK_FALSE(host.saw("tick 4"));
    CHECK(host.saw("other"));
    CHECK(lua.isActive("Ticker"));  // the second timer is still running
    CHECK(lua.activeOwners() == std::vector<std::string>{"Ticker"});
    lua.stop("Ticker");
    CHECK(host.saw("bye"));
    CHECK_FALSE(lua.isActive("Ticker"));

    // A timer that errors is stopped and the error is printed with its line.
    REQUIRE(lua.run("createTimer(10, function()\n  local x = nil + 1\nend)", "Faulty").ok);
    pump(lua, std::chrono::milliseconds(100));
    CHECK_FALSE(lua.isActive("Faulty"));
    CHECK(std::any_of(host.printed.begin(), host.printed.end(),
                      [](const auto& p) { return p.first == "Faulty" && p.second.find("line 2") != std::string::npos; }));

    // Running a script again replaces its old timers.
    REQUIRE(lua.run("createTimer(1000, function() end)", "Again").ok);
    REQUIRE(lua.run("createTimer(1000, function() end)", "Again").ok);
    CHECK(lua.activeOwners() == std::vector<std::string>{"Again"});
    lua.stopAll();
    CHECK(lua.activeOwners().empty());
}

TEST_CASE("Lua hotkeys take controller buttons") {
    TestHost host;
    LuaEngine lua(host);
    std::set<int> down;
    lua.setInputForTests([&](int key) { return down.contains(key); }, [] { return true; });
    REQUIRE(lua.run("createHotkey('Pad Back+Pad A', function() print('pad') end)", "Pad").ok);
    using mmod::scripting::kPadKeyBase;
    down = {kPadKeyBase + 12};  // A alone
    lua.update();
    down.clear();
    lua.update();
    down = {kPadKeyBase + 5, kPadKeyBase + 12};
    lua.update();
    CHECK(host.printed.size() == 1);
    CHECK(host.printed.back().second == "pad");
}

TEST_CASE("Lua hotkeys fire while the game has focus (or anywhere, if asked)") {
    TestHost host;
    LuaEngine lua(host);
    std::set<int> down;
    bool focused = false;
    lua.setInputForTests([&](int key) { return down.contains(key); }, [&] { return focused; });
    REQUIRE(lua.run("createHotkey('Ctrl+F5', function() print('game key') end)\n"
                    "createHotkey(function() print('any key') end, 'F6', {anywhere = true})", "Keys").ok);
    auto press = [&](std::set<int> keys) {
        down = std::move(keys);
        lua.update();
        down.clear();
        lua.update();
    };
    auto count = [&](const std::string& text) {
        return std::count_if(host.printed.begin(), host.printed.end(), [&](const auto& p) { return p.second == text; });
    };
    press({VK_CONTROL, VK_F5});  // another window has the focus
    CHECK(count("game key") == 0);
    press({VK_F6});
    CHECK(count("any key") == 1);
    focused = true;
    press({VK_F5});  // not the whole combination
    CHECK(count("game key") == 0);
    press({VK_CONTROL, VK_F5});
    CHECK(count("game key") == 1);
    // Held down: fires once.
    down = {VK_CONTROL, VK_F5};
    for (int i = 0; i < 5; ++i) lua.update();
    CHECK(count("game key") == 2);
    // isKeyDown: held keys, only while the game is in front.
    down = {VK_SPACE};
    REQUIRE(lua.run("print(isKeyDown('Space'), isKeyDown('Ctrl'), isKeyDown('Ctrl+Space'))", "Held").ok);
    CHECK(host.printed.back().second == "true\tfalse\tfalse");
    focused = false;
    REQUIRE(lua.run("print(isKeyDown('Space'))", "Held").ok);
    CHECK(host.printed.back().second == "false");
}

TEST_CASE("Lua scripts can't use more memory than their budget") {
    TestHost host;
    LuaEngine lua(host);
    lua.setMemoryLimit(std::size_t{32} << 20);
    auto r = lua.run("local t = {}\nfor i = 1, 1e8 do t[i] = string.rep('x', 100) .. i end", "Hog");
    CHECK_FALSE(r.ok);
    CHECK_THAT(r.error, ContainsSubstring("32 MB"));
    r = lua.run("local s = string.rep('x', 1e9)", "Huge");
    CHECK_FALSE(r.ok);
    CHECK_THAT(r.error, ContainsSubstring("memory"));
    // The memory comes back, and scripts still run.
    CHECK(lua.memoryUsed() < (std::size_t{8} << 20));
    r = lua.run("local t = {} for i = 1, 1000 do t[i] = i end print(#t)", "After");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"1000"});
}

TEST_CASE("Lua hotkeys parse key names") {
    using mmod::scripting::parse_hotkey;
    CHECK(parse_hotkey("F5") == std::vector<int>{VK_F5});
    CHECK(parse_hotkey("Ctrl+Shift+H") == std::vector<int>{VK_CONTROL, VK_SHIFT, 'H'});
    CHECK(parse_hotkey("numpad1") == std::vector<int>{VK_NUMPAD1});
    // Controller buttons: codes above every key, written back as they're named.
    using mmod::scripting::kPadKeyBase;
    const auto pad = parse_hotkey("Pad Back+pad a");
    CHECK(pad == std::vector<int>{kPadKeyBase + 5, kPadKeyBase + 12});
    CHECK(mmod::scripting::hotkey_name(pad) == "Pad Back+Pad A");
    CHECK(parse_hotkey("PadView+PadLT") == std::vector<int>{kPadKeyBase + 5, kPadKeyBase + 16});
    CHECK(mmod::scripting::hotkey_name(parse_hotkey("Shift+Pad RB")) == "Shift+Pad RB");
    CHECK(mmod::scripting::is_pad_key(kPadKeyBase + 17));
    CHECK_FALSE(mmod::scripting::is_pad_key(VK_F5));
    std::string error;
    CHECK(parse_hotkey("Ctrl+Banana", &error).empty());
    CHECK_THAT(error, ContainsSubstring("Banana"));
    TestHost host;
    LuaEngine lua(host);
    REQUIRE(lua.run("local h = createHotkey('Ctrl+Alt+F12', function() end)\nh:stop()", "Keys").ok);
    CHECK_FALSE(lua.isActive("Keys"));
    CHECK_FALSE(lua.run("createHotkey('Hyper+Q', function() end)", "Keys").ok);
}

TEST_CASE("Lua reads and writes the game's memory, and undo puts it back") {
    TestTarget target;
    const Address health = target.address("health");
    const Address stamina = target.address("stamina");
    const Address name = target.address("name");
    REQUIRE(health != 0);
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules(process.modules());
    TestHost host;
    LuaEngine lua(host);

    // Not attached yet.
    auto r = lua.run("readInteger(0x1000)", "NoGame");
    CHECK_FALSE(r.ok);
    CHECK_THAT(r.error, ContainsSubstring("Not attached"));

    auto assembler = std::make_shared<mmod::AutoAssembler>(process);
    assembler->set_modules(modules);
    lua.setTarget(&process, modules, nullptr, assembler);
    const std::string h = std::to_string(health);
    r = lua.run("print(isAttached(), getProcessId() > 0, getProcessName())\n"
                "print(readInteger(" + h + "), readFloat(" + std::to_string(stamina) + "))\n"
                "print(readString(" + std::to_string(name) + "))\n"
                "print(readValue(" + h + ", 'int32'), readInteger(0))\n"
                "local main = getModules()[1]\n"
                "print(getModule(main.name).base == main.base, readBytes(main.base, 2)[1], readBytes(main.base, 2)[2])\n"
                "print(getAddress(main.name .. '+0') == main.base, getAddress('\"' .. main.name .. '\"+10') == main.base + 16)\n"
                "print(getAddress('nonsense'))\n",
                "Reads");
    REQUIRE(r.ok);
    REQUIRE(r.output.size() == 7);
    CHECK(r.output[0] == "true\ttrue\tMMOD-TestTarget.exe");
    CHECK(r.output[1] == "100\t75.5");
    CHECK(r.output[2] == "MMOD_TEST_PLAYER");
    CHECK(r.output[3] == "100\tnil");
    CHECK(r.output[4] == "true\t77\t90");  // "MZ"
    CHECK(r.output[5] == "true\ttrue");
    CHECK_THAT(r.output[6], ContainsSubstring("nil"));

    // Writes, through functions and the memory() helper, then undo.
    r = lua.run("writeInteger(" + h + ", 555)\n"
                "local m = memory(" + h + ")\n"
                "m:setFloat(4, 12.25)\n"
                "print(m:int32(), m:float(4), m.address == " + h + ")\n"
                "writeInteger(" + h + ", 777)\n"
                "writeString(" + std::to_string(name) + ", 'LUA')\n",
                "Writer");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"555\t12.25\ttrue"});
    CHECK(process.read<std::int32_t>(health) == 777);
    CHECK(lua.changedPlaces("Writer") == 3);
    const std::string summary = lua.undo("Writer");
    CHECK_THAT(summary, ContainsSubstring("put back 3"));
    CHECK(process.read<std::int32_t>(health) == 100);  // the oldest value, not 555
    CHECK(process.read<float>(stamina) == 75.5f);
    char text[17]{};
    process.read(name, text, 16);
    CHECK(std::string(text) == "MMOD_TEST_PLAYER");

    // Memory a script freed itself isn't freed again by undo.
    r = lua.run("local p = allocateMemory(4096)\nwriteInteger(p, 1)\nprint(freeMemory(p))", "Allocator");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"true"});
    const std::string undone = lua.undo("Allocator");
    CHECK_THAT(undone, !ContainsSubstring("freed") && !ContainsSubstring("put back"));

    // A timer's writes count too.
    REQUIRE(lua.run("createTimer(10, function() writeInteger(" + h + ", 1) end)", "Freezer").ok);
    pump(lua, std::chrono::milliseconds(80));
    CHECK(process.read<std::int32_t>(health) == 1);
    lua.undo("Freezer");
    CHECK_FALSE(lua.isActive("Freezer"));
    CHECK(process.read<std::int32_t>(health) == 100);

    // Structs from the Dissect tab, the address list.
    r = lua.run("local p = readStruct(" + h + ", 'Player')\nprint(p.health, p.stamina, p.gold)\n"
                "local i = addressList.add(" + h + ", 'int32', 'Health')\n"
                "addressList.setFrozen('health', true)\n"
                "print(i, addressList.count(), addressList.get(1).description, addressList.get('Health').frozen)",
                "Structs");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"100\t75.5\t1234.5", "1\t1\tHealth\ttrue"});

    // Scanning: the int32 100 at `health` is among the results.
    r = lua.run("local n = scan.first('int32', 'exact', 100)\n"
                "local found = false\n"
                "for _, a in ipairs(scan.results(100000)) do if a == " + h + " then found = true end end\n"
                "print(n > 0, found, scan.count() == n)",
                "Scanner");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"true\ttrue\ttrue"});
}

TEST_CASE("Lua finds code by bytes, assembles, disassembles and runs Auto Assembler scripts") {
    TestTarget target;
    const Address code = target.address("hunger", true);
    REQUIRE(code != 0);
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules(process.modules());
    auto assembler = std::make_shared<mmod::AutoAssembler>(process);
    assembler->set_modules(modules);
    TestHost host;
    LuaEngine lua(host);
    lua.setTarget(&process, modules, nullptr, assembler);

    const std::string c = std::to_string(code);
    auto r = lua.run("local text, len = disassemble(" + c + ")\nprint(type(text), len > 0)\n"
                     "print(#disassemble(" + c + ", 3))\n"
                     "local bytes = assemble('nop\\nret')\nprint(bytes[1], bytes[2])\n"
                     "print(assemble('not an instruction'))\n"
                     "local main = getModules()[1]\n"
                     "local hits = aobScan('4D 5A', main.name)\nprint(hits[1] == main.base)\n"
                     "print(#aobScanModule(main.name, '4D 5A ?? 00') >= 1)\n",
                     "Code");
    REQUIRE(r.ok);
    REQUIRE(r.output.size() == 6);
    CHECK(r.output[0] == "string\ttrue");
    CHECK(r.output[1] == "3");
    CHECK(r.output[2] == "144\t195");
    CHECK_THAT(r.output[3], ContainsSubstring("nil"));
    CHECK(r.output[4] == "true");
    CHECK(r.output[5] == "true");

    // An Auto Assembler script from Lua: allocate memory and register a symbol; undo disables it.
    const std::string script = "[ENABLE]\nalloc(luamem, 100)\nregistersymbol(luamem)\nluamem:\n  dd #1234\n"
                               "[DISABLE]\nunregistersymbol(luamem)\ndealloc(luamem)\n";
    r = lua.run("local ok, problem = autoAssemble([[" + script + "]])\nprint(ok, problem)\n"
                "print(readInteger(getAddress('luamem')))\n"
                "print(autoAssemble('[ENABLE]\\nnot_a_directive(1)'))",
                "AA");
    REQUIRE(r.ok);
    REQUIRE(r.output.size() == 3);
    CHECK(r.output[0] == "true\tnil");
    CHECK_THAT(r.output[2], ContainsSubstring("false\tline 2"));
    CHECK(assembler->symbol("luamem").has_value());
    lua.undo("AA");
    CHECK_FALSE(assembler->symbol("luamem").has_value());
}

TEST_CASE("Lua reads and changes Unreal fields by path and through objects") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    std::shared_ptr<mmod::unreal::Reader> reader = attachUnreal(process, &modules);
    TestHost host;
    LuaEngine lua(host);
    lua.setTarget(&process, modules, reader, nullptr);

    auto r = lua.run(R"(
        print(unreal.isUnreal(), unreal.read('player.Health'))
        local p = unreal.object('player')
        print(p.Health, p.bGodMode, p.Speeds.Crawling, #p.Speeds)
        p.Health = 42.5
        p.bGodMode = true
        print(unreal.read('player.Health'), p.bGodMode)
        print(tostring(p):find('BP_TestCharacter_C_0') ~= nil)
        print(unreal.address('player.Health') == getAddress('player.Health'))
        local found = unreal.find('BP_TestCharacter_C_0')
        print(#found >= 1, found[1].class, unreal.object(found[1].path).Health)
        local names = {}
        for _, f in ipairs(unreal.fields(p)) do names[f.name] = f.type end
        print(names.Health, names.bGodMode)
        print(unreal.gameSpeed())
        unreal.setGameSpeed(3)
        print(unreal.gameSpeed())
        print(pcall(function() return p.NoSuchField end))
    )", "Unreal");
    REQUIRE(r.ok);
    REQUIRE(r.output.size() == 10);
    CHECK(r.output[0] == "true\t87.5");  // the fake character's health
    CHECK_THAT(r.output[1], ContainsSubstring("87.5\tfalse\t"));
    CHECK(r.output[2] == "42.5\ttrue");
    CHECK(r.output[3] == "true");
    CHECK(r.output[4] == "true");
    CHECK(r.output[5] == "true\tBP_TestCharacter_C\t42.5");
    CHECK(r.output[6] == "FloatProperty\tBoolProperty");
    CHECK(r.output[7] == "1.0");
    CHECK(r.output[8] == "3.0");
    CHECK_THAT(r.output[9], ContainsSubstring("false"));

    // Undo puts the fields and the game speed back.
    lua.undo("Unreal");
    r = lua.run("print(unreal.read('player.Health'), unreal.read('player.bGodMode'), unreal.gameSpeed())", "Check");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"87.5\tfalse\t1.0"});

    // The character's own speed: set, read back, put back by undo.
    r = lua.run("print(unreal.characterSpeed()) print(unreal.setCharacterSpeed(2)) "
                "print(unreal.characterSpeed(), unreal.read('player.CustomTimeDilation'))",
                "Character");
    REQUIRE(r.ok);
    CHECK(r.output == std::vector<std::string>{"1.0", "true", "2.0\t2.0"});
    lua.undo("Character");
    r = lua.run("print(unreal.characterSpeed())", "Check");
    CHECK(r.output == std::vector<std::string>{"1.0"});

    // Not an Unreal path.
    r = lua.run("unreal.read('player.Nope')", "Bad");
    CHECK_FALSE(r.ok);
}

TEST_CASE("Lua reads and changes a Unity game's fields (Mono and IL2CPP)") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    TestTarget target(runtime);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto client = mmod::mono::Client::attach(process, modules, MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(client);
    struct MonoHost final : LuaHost {
        mmod::mono::Client* client = nullptr;
        std::vector<std::string> printed;
        void print(const std::string&, const std::string& text) override { printed.push_back(text); }
        mmod::mono::Client* monoClient(std::string*) override { return client; }
    } host;
    host.client = client.get();
    LuaEngine lua(host);
    lua.setTarget(&process, modules, nullptr, nullptr);

    auto r = lua.run(R"(
        print(mono.isMono(), mono.read('Game.GameManager.instance.player.health'))
        local c = mono.find('PlayerStats')
        print(c.name, c.parent, #c.fields, #c.methods, c.fields[1].name, c.fields[1].offset)
        print(mono.read('mono:Game.GameManager.instance.player.name'), mono.read('Game.GameManager.instance.player.alive'))
        mono.write('Game.GameManager.instance.player.gold', 1234)
        print(mono.read('Game.GameManager.instance.player.gold'))
        print(#mono.instances('Game.PlayerStats'), #mono.classes('Game'))
        local at = mono.method('Game.PlayerStats:TakeDamage')
        print(mono.methodAt(at) , getAddress('mono:Game.PlayerStats:TakeDamage') == nil)
        print(mono.address('Game.GameManager.instance.player.health') == mono.instances('PlayerStats')[1] + 0x10
              or mono.address('Game.GameManager.instance.player.health') == mono.instances('PlayerStats')[2] + 0x10)
        print(pcall(mono.read, 'Game.GameManager.player'))
    )", "Mono");
    INFO(r.error);
    REQUIRE(r.ok);
    REQUIRE(host.printed.size() == 8);
    CHECK(host.printed[0] == "true\t100.0");
    CHECK(host.printed[1] == "Game.PlayerStats\tSystem.Object\t7\t2\thealth\t16");
    CHECK(host.printed[2] == "Gnome\ttrue");
    CHECK(host.printed[3] == "1234");
    // The 6 Game classes, and UnityEngine.GameObject (the fake Mono game has it in both its mscorlibs).
    CHECK(host.printed[4] == (runtime == L"--mono" ? "2\t8" : "2\t7"));
    CHECK_THAT(host.printed[5], ContainsSubstring("Game.PlayerStats.TakeDamage"));
    CHECK(host.printed[6] == "true");
    CHECK_THAT(host.printed[7], ContainsSubstring("false") && ContainsSubstring("isn't static"));
    // Undo puts the gold back.
    lua.undo("Mono");
    CHECK(process.read<std::int32_t>(target.address("mono player") + 0x14) == 250);

    // Calling the game's static methods.
    r = lua.run(R"(
        print(mono.call('Game.GameManager:Greet', 'Gnome'))
        print(mono.call('Game.GameManager:AddGold', 5))
        print(mono.read('Game.GameManager.instance.player.gold'))
        print(mono.call('Game.GameManager:Fail'))
        local hp = mono.read('Game.GameManager.instance.player.health')
        mono.callOn('mono:Game.GameManager.instance.player', 'Game.PlayerStats:TakeDamage', 1.5)
        print(hp - mono.read('Game.GameManager.instance.player.health'))
    )", "Calls");
    INFO(r.error);
    REQUIRE(r.ok);
    REQUIRE(host.printed.size() == 13);
    CHECK(host.printed[8] == "Hello Gnome");
    CHECK(host.printed[9].empty());
    CHECK(host.printed[10] == "255");
    CHECK_THAT(host.printed[11], ContainsSubstring("nil") && ContainsSubstring("InvalidOperationException"));
    CHECK(host.printed[12] == "1.5");
    client->helper().unload(process, nullptr);
}

TEST_CASE("Lua finds strings and the code that uses them") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    TestHost host;
    LuaEngine lua(host);
    lua.setTarget(&process, modules, nullptr, nullptr);
    auto r = lua.run(R"(
        local found = findStrings("MMOD test target")
        local title
        for _, s in ipairs(found) do if s.wide then title = s end end
        print(title.text)
        local users = findReferences(title.address)
        print(#users >= 1, users[1].kind)
        print(pcall(findStrings, "x", "NoSuchModule.dll"))
    )", "Strings");
    INFO(r.error);
    REQUIRE(r.ok);
    CHECK(host.saw("MMOD test target"));
    CHECK(host.saw("true\taddress"));
    CHECK(std::any_of(host.printed.begin(), host.printed.end(),
                      [](const auto& p) { return p.second.find("no module called NoSuchModule.dll") != std::string::npos; }));
}

TEST_CASE("Lua calls Unreal functions: console, call, position, teleport and fly") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    std::shared_ptr<mmod::unreal::Reader> reader = attachUnreal(process, &modules);
    TestHost host;
    LuaEngine lua(host);
    lua.setTarget(&process, modules, reader, nullptr);
    auto r = lua.run(R"(
        print(unreal.console('stat fps'))
        print(unreal.call('player', 'AddHealth', 2.5))
        print(unreal.read('player.Health'))
        print(unreal.position())
        print(unreal.teleport(10, 20, 30))
        print(unreal.moveBy(0, 0, 5))
        print(unreal.position())
        print(unreal.fly(true, true), unreal.read('player.CharacterMovement.MovementMode'))
        print(unreal.flyVertical(1), unreal.read('player.CharacterMovement.Velocity.Z'))
        print(unreal.fly(false), unreal.read('player.CharacterMovement.MovementMode'))
        print(#unreal.functions('player') >= 3)
        print(unreal.console('open 1.2.3.4'))
        print(pcall(unreal.call, 'player', 'NoSuchFunction'))
    )", "Unreal calls");
    INFO(r.error);
    REQUIRE(r.ok);
    REQUIRE(host.printed.size() == 13);
    CHECK(host.printed[0].second == "true");
    CHECK(host.printed[1].second == "ReturnValue = 90");  // 87.5 + 2.5
    CHECK(host.printed[2].second == "90.0");
    CHECK(host.printed[3].second == "100.0\t200.0\t300.0");
    CHECK(host.printed[4].second == "true");
    CHECK(host.printed[5].second == "true");
    CHECK(host.printed[6].second == "10.0\t20.0\t35.0");
    CHECK(host.printed[7].second == "true\t5");
    CHECK_THAT(host.printed[8].second, ContainsSubstring("true\t") && ContainsSubstring("800"));  // up at MaxFlySpeed
    CHECK(host.printed[9].second == "true\t1");
    CHECK(host.printed[10].second == "true");
    CHECK_THAT(host.printed[11].second, ContainsSubstring("single-player"));
    CHECK_THAT(host.printed[12].second, ContainsSubstring("no function NoSuchFunction"));
}

TEST_CASE("Lua reads and changes a Unity game's scene (IL2CPP)") {
    TestTarget target(L"--il2cpp");
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::string error;
    auto client = mmod::mono::Client::attach(process, modules, MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(client);
    struct UnityHost final : LuaHost {
        mmod::mono::Client* client = nullptr;
        std::vector<std::string> printed;
        void print(const std::string&, const std::string& text) override { printed.push_back(text); }
        mmod::mono::Client* monoClient(std::string*) override { return client; }
    } host;
    host.client = client.get();
    LuaEngine lua(host);
    lua.setTarget(&process, modules, nullptr, nullptr);
    const auto r = lua.run(R"(
        local s = unity.scene()
        print(#s, s[1].scene, s[1].name, s[1].children, s[3].active)
        print(unity.children(s[1].id)[1].name)
        print(unity.position(s[1].id))
        print(unity.setPosition(s[1].id, 4, 5, 6), unity.position(s[1].id))
        print(unity.setActive(s[3].id, true), unity.scene()[3].active)
    )", "Unity scene");
    INFO(r.error);
    REQUIRE(r.ok);
    REQUIRE(host.printed.size() == 5);
    CHECK(host.printed[0] == "3\tFakeLevel\tPlayer\t1\tfalse");
    CHECK(host.printed[1] == "Hat");
    CHECK(host.printed[2] == "1.5\t0.0\t-2.0");
    CHECK(host.printed[3] == "true\t4.0\t5.0\t6.0");
    CHECK(host.printed[4] == "true\ttrue");

    // What the cheat library's Unity cheats use: the player, the game's speed and its gravity.
    host.printed.clear();
    const auto cheats = lua.run(R"(
        print(unity.player().name)
        print(mono.call('UnityEngine.Time:get_timeScale'))
        mono.call('UnityEngine.Time:set_timeScale', 0.5)
        print(mono.call('UnityEngine.Time:get_timeScale'))
        local now = mono.call('UnityEngine.Physics:get_gravity')
        print(now)
        local x, y, z = now:match('([-%d.]+)[^-%d.]+([-%d.]+)[^-%d.]+([-%d.]+)')
        mono.call('UnityEngine.Physics:set_gravity', (x / 3) .. ',' .. (y / 3) .. ',' .. (z / 3))
        print(mono.call('UnityEngine.Physics:get_gravity'))
    )", "Unity cheats");
    INFO(cheats.error);
    REQUIRE(cheats.ok);
    REQUIRE(host.printed.size() == 5);
    CHECK(host.printed[0] == "Player");
    CHECK(host.printed[1] == "1");
    CHECK(host.printed[2] == "0.5");
    CHECK(host.printed[3] == "(0.00, -9.81, 0.00)");
    CHECK(host.printed[4] == "(0.00, -3.27, 0.00)");
}
