// Unity (Mono): MMOD's helper asks the game's Mono runtime about its classes. These tests run
// MMOD-TestTarget.exe --mono, which loads a fake Mono runtime (tools/fake_mono) with a small
// made-up game: Game.GameManager (static instance, difficulty) -> player (Game.PlayerStats:
// health 100, gold 250, speed 1.5, name "Gnome", inventory -> coins 42).

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/free_look.hpp>
#include <mmod/core/mono.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <thread>

#include "test_target_process.hpp"

#include <tlhelp32.h>

#include <cstdio>
#include <string>

using Catch::Matchers::ContainsSubstring;
using mmod::Address;

namespace {

// The practice program with a fake C# runtime: "--mono" (mono-2.0-bdwgc.dll) or "--il2cpp"
// (GameAssembly.dll). Both play the same made-up game.
struct MonoGame {
    explicit MonoGame(const std::wstring& runtime = L"--mono", const std::wstring& exe = MMOD_TEST_TARGET_PATH_W)
        : target(runtime, exe) {
        connect();
    }
    TestTarget target;
    mmod::Process process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules{process.modules()};
    std::unique_ptr<mmod::mono::Client> client;

    void connect() {
        std::string error;
        client = mmod::mono::Client::attach(process, modules, MMOD_HELPER_PATH_W, &error);
        INFO(error);
        REQUIRE(client);
    }
    ~MonoGame() {
        if (client) client->helper().unload(process, nullptr);
    }
    template <class T>
    T read(const std::string& path) {
        std::string error;
        const auto target = mmod::mono::resolve_path(*client, process, path, &error);
        INFO(path << ": " << error);
        REQUIRE(target);
        const auto at = mmod::resolve(process, mmod::ModuleMap(), target->path);
        REQUIRE(at);
        const auto value = process.read<T>(*at);
        REQUIRE(value);
        return *value;
    }
};

}  // namespace

TEST_CASE("a game without Mono isn't taken for a Unity game") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    CHECK_FALSE(mmod::mono::present(modules));
    CHECK_FALSE(mmod::mono::is_il2cpp(modules));
    std::string error;
    CHECK_FALSE(mmod::mono::Client::attach(process, modules, MMOD_HELPER_PATH_W, &error));
    CHECK_THAT(error, ContainsSubstring("isn't a Unity game"));
    CHECK_FALSE(mmod::helper_loaded(process));  // nothing was loaded into it
}

TEST_CASE("Unity (Mono and IL2CPP): assemblies, classes, fields and methods") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    const bool il2cpp = runtime == L"--il2cpp";
    MonoGame game(runtime);
    CHECK(mmod::mono::supported(game.modules));
    CHECK(mmod::mono::present(game.modules) == !il2cpp);
    CHECK(mmod::mono::is_il2cpp(game.modules) == il2cpp);
    CHECK(game.client->runtime() == (il2cpp ? "GameAssembly.dll" : "mono-2.0-bdwgc.dll"));
    CHECK(game.client->il2cpp() == il2cpp);
    CHECK(game.client->prefix() == (il2cpp ? "il2cpp:" : "mono:"));

    std::string error;
    const auto assemblies = game.client->assemblies(&error);
    REQUIRE(assemblies);
    // The fake IL2CPP game also has UnityEngine.CoreModule; the fake Mono game two mscorlibs.
    REQUIRE(assemblies->size() == 3u);
    CHECK((*assemblies)[0].name == "Assembly-CSharp");  // the game's own code first
    if (!il2cpp) {
        // Two of one name (as when BepInEx loads its patched UnityEngine.CoreModule beside the
        // file's): the one the game's code uses first, though Mono lists the other first; its
        // classes are the ones found (the other's GameObject would fail every cast; the scene
        // tests below use it).
        CHECK((*assemblies)[1].file == "C:\\FakeGame\\Game_Data\\Managed\\mscorlib.dll");
        CHECK((*assemblies)[2].file == "C:\\FakeGame\\Game_Data\\Managed\\unused\\mscorlib.dll");
    }
    const auto types = game.client->types((*assemblies)[0].image, &error);
    REQUIRE(types);
    std::vector<std::string> names;
    for (const auto& t : *types) names.push_back(t.full_name);
    CHECK(names == std::vector<std::string>{"Game.PlayerStats", "Game.Inventory", "Game.GameManager", "Game.Difficulty",
                                            "Game.GameManager+Settings", "Ns_PJCZG692.Class_SDM0EEAA", "Game.Vec2"});

    const auto manager = game.client->find("Game.GameManager", &error);
    INFO(error);
    REQUIRE(manager);
    CHECK(manager->assembly == "Assembly-CSharp");
    CHECK(manager->vtable != 0);
    CHECK(manager->static_data != 0);
    const auto instance = game.client->field(*manager, "instance");
    REQUIRE(instance);
    CHECK(instance->is_static());
    CHECK(instance->is_reference());
    const auto maxPlayers = game.client->field(*manager, "MaxPlayers");
    REQUIRE(maxPlayers);
    CHECK(maxPlayers->is_const());
    // An enum field is read as its number type.
    const auto difficulty = game.client->field(*manager, "difficulty");
    REQUIRE(difficulty);
    CHECK(mmod::mono::value_type_of(*difficulty) == std::pair{mmod::ValueType::Int32, 4});
    CHECK(mmod::mono::describe_field(*difficulty) == "difficulty: Game.Difficulty (static +0x8)");

    // By its name alone, and nested classes as Outer+Inner.
    const auto player = game.client->find("PlayerStats", &error);
    REQUIRE(player);
    CHECK(player->full_name == "Game.PlayerStats");
    const auto settings = game.client->find("Game.GameManager+Settings", &error);
    INFO(error);
    REQUIRE(settings);
    CHECK(settings->full_name == "Game.GameManager+Settings");
    CHECK_FALSE(game.client->find("Game.Nothing", &error));
    CHECK_THAT(error, ContainsSubstring("no class called Game.Nothing"));

    // Inherited fields come first (System.Object has none here), then the class's own.
    const auto fields = game.client->all_fields(*player);
    REQUIRE(fields.size() == 7);
    CHECK(fields[0].name == "health");
    CHECK(mmod::mono::value_type_of(fields[0]) == std::pair{mmod::ValueType::Float, 4});
    CHECK(fields[0].offset == 0x10);

    const auto search = game.client->search("player");
    REQUIRE(search.size() == 1);
    CHECK(search[0].second.full_name == "Game.PlayerStats");

    // Methods: compiled code, and back from an address to the method.
    const auto take = game.client->method_address("Game.PlayerStats:TakeDamage", &error);
    INFO(error);
    REQUIRE(take);
    const auto at = game.client->method_at(*take + 2, &error);
    REQUIRE(at);
    CHECK(at->name == "Game.PlayerStats.TakeDamage");
    CHECK(at->code == *take);
    CHECK(game.client->method_address("mono:Game.PlayerStats.get_Health", &error));
    CHECK_FALSE(game.client->method_address("Game.PlayerStats:Fly", &error));
    CHECK_THAT(error, ContainsSubstring("no method Fly"));
    CHECK_FALSE(game.client->method_at(0x1000, &error));
}

TEST_CASE("IL2CPP code shared by several C# methods is reported as shared") {
    MonoGame game(L"--il2cpp");
    std::string error;
    const auto health = game.client->method_address("Game.PlayerStats:get_Health", &error);
    const auto take = game.client->method_address("Game.PlayerStats:TakeDamage", &error);
    REQUIRE(health);
    REQUIRE(take);
    // The game's methods are indexed in the background; until then the count isn't known.
    std::optional<mmod::mono::MethodAt> shared;
    for (int i = 0; i < 100; ++i) {
        shared = game.client->method_at(*health, &error);
        if (shared && shared->others) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    INFO(error);
    REQUIRE(shared);
    REQUIRE(shared->others);
    CHECK(*shared->others == 1);  // Game.Inventory.get_Weight has the same code
    CHECK(shared->shared());
    CHECK_THAT(shared->label(), ContainsSubstring("shared with 1+ other method)"));
    const auto alone = game.client->method_at(*take, &error);
    REQUIRE(alone);
    REQUIRE(alone->others);
    CHECK(*alone->others == 0);
    CHECK(alone->label() == "Game.PlayerStats.TakeDamage");
    // Asked for by name: that method, whichever one the code index lists.
    const auto weight = game.client->method_named("il2cpp:Game.Inventory:get_Weight", &error);
    REQUIRE(weight);
    CHECK(weight->name == "Game.Inventory.get_Weight");
    CHECK(weight->code == *health);
}

TEST_CASE("Unity paths (Mono and IL2CPP) lead from a static field through the game's objects") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    MonoGame game(runtime);
    if (runtime == L"--il2cpp") CHECK(game.read<float>("il2cpp:Game.GameManager.instance.player.health") == 100.0f);
    const Address player = game.target.address("mono player");
    REQUIRE(player != 0);

    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == 100.0f);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold") == 250);
    CHECK(game.read<double>("mono:Game.GameManager.instance.player.speed") == 1.5);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.inventory.coins") == 42);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.difficulty") == 2);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.level") == 3);
    CHECK(game.read<std::int32_t>("mono:PlayerStats.count") == 2);  // a class by its name alone

    // It's a plain pointer chain from the static field.
    std::string error;
    auto target = mmod::mono::resolve_path(*game.client, game.process, "mono:Game.GameManager.instance.player.health", &error);
    REQUIRE(target);
    CHECK(target->path.offsets == std::vector<std::int64_t>{0x10, 0x10});
    CHECK(target->owner == "Game.PlayerStats");
    CHECK(target->description == "Game.GameManager.instance.player.health");
    CHECK(mmod::resolve(game.process, mmod::ModuleMap(), target->path) == player + 0x10);

    // Writing through it changes the game.
    const auto at = mmod::resolve(game.process, mmod::ModuleMap(), target->path);
    REQUIRE(game.process.write<float>(*at, 250.0f));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == 250.0f);

    // Strings.
    target = mmod::mono::resolve_path(*game.client, game.process, "mono:Game.GameManager.instance.player.name", &error);
    REQUIRE(target);
    const auto name = game.process.read<Address>(*mmod::resolve(game.process, mmod::ModuleMap(), target->path));
    REQUIRE(name);
    CHECK(mmod::mono::read_string(game.process, *name) == "Gnome");

    // Objects found in memory, and paths from them.
    const auto stats = game.client->find("Game.PlayerStats", &error);
    REQUIRE(stats);
    CHECK(mmod::mono::find_instances(game.process, *stats).size() >= 3);  // with stray copies of the vtable
    const auto statsFields = game.client->all_fields(*stats);
    const auto objects = mmod::mono::find_instances(game.process, *stats, 1000, &statsFields);
    CHECK(objects.size() == 2);  // only real objects
    CHECK(std::find(objects.begin(), objects.end(), player) != objects.end());
    char object[64];
    std::snprintf(object, sizeof(object), "mono:object:%llX.gold", static_cast<unsigned long long>(player));
    CHECK(game.read<std::int32_t>(object) == 250);
    const auto real = game.client->object_class(player, &error);
    REQUIRE(real);
    CHECK(real->full_name == "Game.PlayerStats");
    CHECK_FALSE(game.client->object_class(0x10000, &error));

    // Mistakes are explained.
    auto fails = [&](const std::string& path, const std::string& expected) {
        std::string why;
        INFO(path);
        CHECK_FALSE(mmod::mono::resolve_path(*game.client, game.process, path, &why));
        CHECK_THAT(why, ContainsSubstring(expected));
    };
    fails("mono:Game.GameManager.player", "isn't static");
    fails("mono:Game.GameManager.MaxPlayers", "constant");
    fails("mono:Game.GameManager.instance.player.mana", "no field mana");
    fails("mono:Game.GameManager.instance.level.x", "has no fields");
    fails("mono:Game.GameManager", "name one of its static fields");
    fails("mono:Nowhere.Thing.x", "No class");
    fails("mono:Game.GameManager.instance.level[2]", "isn't an array");
    CHECK_FALSE(mmod::mono::is_path("Game.exe+10"));
    CHECK(mmod::mono::is_path(" MONO:Game.GameManager.instance"));
    CHECK(mmod::mono::is_path("il2cpp:Game.GameManager.instance"));
    CHECK(mmod::mono::path_body(" il2cpp:Game.X.y ") == "Game.X.y");
    CHECK(mmod::mono::is_method_path("mono:Game.PlayerStats:TakeDamage"));
    CHECK(mmod::mono::is_method_path("il2cpp:Game.PlayerStats:TakeDamage"));
    CHECK_FALSE(mmod::mono::is_method_path("mono:object:1234.health"));
    CHECK_FALSE(mmod::mono::is_method_path("mono:Game.GameManager.instance"));
    CHECK(mmod::mono::is_object_path("il2cpp:object:1234.health"));
}

TEST_CASE("obfuscated names get stand-ins that stay the same") {
    using namespace mmod::mono;
    // Pinned: a stand-in in a saved script or project must mean the same name forever.
    CHECK(name_code("\xE0\xB4\xA0\xE0\xB4\xA1") == "PJCZG692");
    CHECK(stand_in("\xE0\xB4\xA0\xE0\xB4\xA1", NameKind::Namespace) == "Ns_PJCZG692");
    CHECK(stand_in("health", NameKind::Field, "System.Single") == "health");  // not obfuscated
    CHECK(stand_in("\xE0\xB4\xA4", NameKind::Field, "System.Single") == "float_" + name_code("\xE0\xB4\xA4"));
    CHECK(stand_in("\xE0\xB4\xA4", NameKind::Field, "Ns_X.Class_ABCDEFGH") == "obj_" + name_code("\xE0\xB4\xA4"));
    CHECK(stand_in("\xE0\xB4\xA4", NameKind::Field, "System.Collections.Generic.List<System.Int32>") ==
          "list_" + name_code("\xE0\xB4\xA4"));
    CHECK(stand_in("<\xE0\xB4\xA7>k__BackingField", NameKind::Field, "System.Int32") ==
          "<int_" + name_code("\xE0\xB4\xA7") + ">k__BackingField");
    CHECK(readable_type("\xE0\xB4\xA0\xE0\xB4\xA1.\xE0\xB4\xA2\xE0\xB4\xA3[]") ==
          "Ns_PJCZG692.Class_" + name_code("\xE0\xB4\xA2\xE0\xB4\xA3") + "[]");
    CHECK(readable_type("System.Collections.Generic.Dictionary<System.String,\xE0\xB4\xA2\xE0\xB4\xA3>") ==
          "System.Collections.Generic.Dictionary<System.String,Class_" + name_code("\xE0\xB4\xA2\xE0\xB4\xA3") + ">");
    CHECK_FALSE(is_obfuscated("List`1"));
    CHECK(is_obfuscated("has space"));

    // Real names in another language: kept when other alphabets are switched off.
    NameRules local;
    local.other_alphabets = false;
    CHECK_FALSE(is_obfuscated("\xE7\x8E\xA9\xE5\xAE\xB6", local));  // 玩家 (player)
    CHECK(stand_in("\xE7\x8E\xA9\xE5\xAE\xB6", NameKind::Class, {}, local) == "\xE7\x8E\xA9\xE5\xAE\xB6");
    CHECK(is_obfuscated("bad\tname", local));  // never a real name

    // ASCII gibberish: only for games mostly named like that.
    CHECK(looks_generated("EOFGNPLMDJK"));
    CHECK(looks_generated("a"));
    CHECK(looks_generated("bC"));
    CHECK_FALSE(looks_generated("T"));  // a generic parameter
    CHECK_FALSE(looks_generated("Player"));
    CHECK_FALSE(looks_generated("MAX_HEALTH"));
    CHECK_FALSE(looks_generated("ABCDEFG"));  // too short to tell
    CHECK_FALSE(is_obfuscated("EOFGNPLMDJK"));  // not without the rule
    NameRules ascii;
    ascii.ascii_gibberish = true;
    CHECK(is_obfuscated("EOFGNPLMDJK", ascii));
    CHECK(is_obfuscated("<a>k__BackingField", ascii));
    CHECK(stand_in("a", NameKind::Field, "System.Single", ascii) == "float_" + name_code("a"));
    CHECK(readable_type("Game.EOFGNPLMDJK", ascii) == "Game.Class_" + name_code("EOFGNPLMDJK"));
    std::vector<std::string> real = {"Player", "GameManager", "UIController"};
    std::vector<std::string> scrambled = real;
    for (int i = 0; i < 25; ++i) scrambled.push_back(std::string(11, static_cast<char>('A' + i)));
    for (int i = 0; i < 60; ++i) real.push_back("Class" + std::to_string(i));
    CHECK_FALSE(ascii_obfuscated(real));
    CHECK(ascii_obfuscated(scrambled));
}

TEST_CASE("Unity (Mono and IL2CPP): obfuscated classes, fields and methods by their stand-ins") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    MonoGame game(runtime);
    using mmod::mono::name_code;
    const std::string rawNs = "\xE0\xB4\xA0\xE0\xB4\xA1", rawClass = "\xE0\xB4\xA2\xE0\xB4\xA3";
    const std::string cls = "Ns_PJCZG692.Class_" + name_code(rawClass);
    const std::string value = "float_" + name_code("\xE0\xB4\xA4");
    const std::string instance = "obj_" + name_code("\xE0\xB4\xA5");
    const std::string method = "Method_" + name_code("\xE0\xB4\xA6");
    const std::string prop = "int_" + name_code("\xE0\xB4\xA7");

    // Listed and found by the stand-in (and by the raw name), with the raw name kept.
    const auto listed = game.client->search("Class_" + name_code(rawClass));
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].second.full_name == cls);
    CHECK(listed[0].second.raw_full_name == rawNs + "." + rawClass);
    std::string error;
    const auto klass = game.client->find(cls, &error);
    INFO(error);
    REQUIRE(klass);
    CHECK(klass->obfuscated());
    CHECK(klass->raw_full_name == rawNs + "." + rawClass);
    CHECK(game.client->find(rawNs + "." + rawClass, &error)->handle == klass->handle);
    const auto f = game.client->field(*klass, value);
    REQUIRE(f);
    CHECK(f->raw_name == "\xE0\xB4\xA4");
    CHECK(f->type_name == "System.Single");
    const auto self = game.client->field(*klass, "self");
    REQUIRE(self);
    CHECK(self->type_name == cls);  // a type name made readable too
    const auto m = game.client->method(*klass, method);
    REQUIRE(m);
    CHECK(m->param_names == std::vector<std::string>{"arg1"});

    // Paths with stand-ins: a static field, an instance field, a property by its name.
    CHECK(game.read<float>(game.client->prefix() + cls + "." + instance + "." + value) == 77.0f);
    CHECK(game.read<std::int32_t>(game.client->prefix() + cls + "." + instance + "." + prop) == 5);
    CHECK(game.read<float>(game.client->prefix() + cls + "." + instance + ".self." + value) == 77.0f);

    // A method by its stand-in, and back from its code.
    const auto at = game.client->method_named(cls + ":" + method, &error);
    INFO(error);
    REQUIRE(at);
    CHECK(at->name == cls + "." + method);
    CHECK(at->raw_name == rawNs + "." + rawClass + ".\xE0\xB4\xA6");
    const auto back = game.client->method_at(at->code, &error);
    REQUIRE(back);
    CHECK(back->name == cls + "." + method);

    // Free text (C# source) reads with the stand-ins; a new connection finds a stand-in it
    // hasn't shown yet (from a saved script, say).
    CHECK(game.client->readable_text("var x = " + rawClass + "." + "\xE0\xB4\xA5;") ==
          "var x = Class_" + name_code(rawClass) + "." + instance + ";");
    game.client->helper().unload(game.process, nullptr);
    game.connect();
    CHECK(game.read<float>(game.client->prefix() + cls + "." + instance + "." + value) == 77.0f);
}

TEST_CASE("Unity (Mono and IL2CPP): renaming obfuscated classes, fields and methods") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    MonoGame game(runtime);
    auto& client = *game.client;
    using mmod::mono::name_code;
    const std::string classStand = "Class_" + name_code("\xE0\xB4\xA2\xE0\xB4\xA3");
    const std::string cls = "Ns_PJCZG692." + classStand;
    const std::string value = "float_" + name_code("\xE0\xB4\xA4");
    const std::string instance = "obj_" + name_code("\xE0\xB4\xA5");
    const std::string method = "Method_" + name_code("\xE0\xB4\xA6");
    std::string error;

    // What a rename would change, and what's refused.
    const auto classTarget = client.rename_target(cls, &error);
    INFO(error);
    REQUIRE(classTarget);
    CHECK(classTarget->key == cls);
    const auto fieldTarget = client.rename_target(cls + "." + value, &error);
    REQUIRE(fieldTarget);
    CHECK(fieldTarget->key == cls + "." + value);
    const auto methodTarget = client.rename_target(cls + ":" + method, &error);
    REQUIRE(methodTarget);
    CHECK(methodTarget->key == cls + "." + method);
    CHECK_FALSE(client.rename_target("Game.PlayerStats", &error));  // a real name
    CHECK_THAT(error, ContainsSubstring("isn't obfuscated"));
    CHECK_FALSE(client.check_new_name(*classTarget, "PlayerStats", &error));  // taken
    CHECK_FALSE(client.check_new_name(*fieldTarget, "self", &error));         // another field's
    CHECK_FALSE(client.check_new_name(*fieldTarget, "2fast", &error));
    CHECK_FALSE(client.check_new_name(*fieldTarget, "Class_ABCDEFGH", &error));
    CHECK(client.check_new_name(*fieldTarget, "speed", &error));

    client.set_renames({{cls, "Ghost"}, {cls + "." + value, "speed"}, {cls + "." + instance, "Instance"},
                        {cls + "." + method, "Double"}});
    // Shown with the new names everywhere, the raw names and stand-ins still kept.
    const auto klass = client.find("Ns_PJCZG692.Ghost", &error);
    REQUIRE(klass);
    CHECK(klass->full_name == "Ns_PJCZG692.Ghost");
    CHECK(klass->key == cls);
    CHECK(client.field(*klass, "self")->type_name == "Ns_PJCZG692.Ghost");
    CHECK(client.search("Ghost").size() == 1);
    // Paths by the new names, the stand-ins, or a mix.
    CHECK(game.read<float>(game.client->prefix() + "Ns_PJCZG692.Ghost.Instance.speed") == 77.0f);
    CHECK(game.read<float>(game.client->prefix() + cls + "." + instance + "." + value) == 77.0f);
    CHECK(game.read<float>(game.client->prefix() + "Ghost.Instance.self." + value) == 77.0f);
    const auto at = client.method_named("Ghost:Double", &error);
    REQUIRE(at);
    CHECK(at->name == "Ns_PJCZG692.Ghost.Double");
    CHECK(client.method_at(at->code)->name == "Ns_PJCZG692.Ghost.Double");
    CHECK(client.readable_text("\xE0\xB4\xA2\xE0\xB4\xA3.\xE0\xB4\xA5") == "Ghost.Instance");
    CHECK(client.readable_text("\xE0\xB4\xA2\xE0\xB4\xA3.\xE0\xB4\xA5 = \xE0\xB4\xA4;", *klass) == "Ghost.Instance = speed;");

    // A name given again elsewhere: the old one no longer leads anywhere.
    client.set_renames({{cls, "Spirit"}});
    CHECK_FALSE(client.find("Ghost", &error));
    CHECK(client.find("Spirit", &error)->key == cls);
    // Back to the stand-ins.
    client.set_renames({});
    CHECK(client.find(cls, &error)->full_name == cls);
    CHECK_FALSE(client.find("Spirit", &error));

    // Suggestions: the class from GameManager.ghost (a real name), the singleton field.
    const auto suggestions = mmod::mono::suggest_names(client, *client.find(cls));
    REQUIRE(suggestions.size() == 2);
    CHECK(suggestions[0].target == cls);
    CHECK(suggestions[0].name == "Ghost");
    CHECK_THAT(suggestions[0].why, ContainsSubstring("Game.GameManager.ghost"));
    CHECK(suggestions[1].target == cls + "." + instance);
    CHECK(suggestions[1].name == "Instance");
    CHECK(mmod::mono::suggest_names(client, *client.find(cls), false).size() == 1);  // without the slow part
}

namespace {

// The practice program's main thread (its first): where its window is, so where calls must run.
std::uint32_t mainThreadOf(std::uint32_t pid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{sizeof entry};
    std::uint32_t first = 0;
    ULONGLONG earliest = ~0ull;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != pid) continue;
        HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
        FILETIME created{}, exited{}, kernel{}, user{};
        if (thread && GetThreadTimes(thread, &created, &exited, &kernel, &user)) {
            const ULONGLONG t = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            if (t < earliest) {
                earliest = t;
                first = entry.th32ThreadID;
            }
        }
        if (thread) CloseHandle(thread);
    }
    CloseHandle(snapshot);
    return first;
}

}  // namespace

TEST_CASE("Unity (Mono and IL2CPP): static C# methods run on the game's main thread, with arguments") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    MonoGame game(runtime);
    // How each runtime writes the parameters (as MMOD shows them for that game).
    const std::string heal = runtime == L"--mono" ? "Game.GameManager:Heal(Game.PlayerStats,single)"
                                                  : "Game.GameManager:Heal(Game.PlayerStats,System.Single)";
    auto& client = *game.client;
    std::string error;

    // On the game's main thread (the one with its window), not the helper's.
    const auto thread = client.call("Game.GameManager:ThreadId", {}, &error);
    INFO(error);
    REQUIRE(thread);
    CHECK(std::stoul(*thread) == mainThreadOf(game.target.pid()));

    // A number; void returns "".
    const auto gold = game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold");
    const auto added = client.call("Game.GameManager:AddGold", {"0x10"}, &error);
    INFO(error);
    REQUIRE(added);
    CHECK(added->empty());
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold") == gold + 16);

    // A string in, a string out.
    std::string returned;
    const auto hello = client.call("Game.GameManager:Greet", {"Gnome"}, &error, &returned);
    REQUIRE(hello);
    CHECK(*hello == "Hello Gnome");
    CHECK(returned.empty());  // text, not an object to use next
    // An object comes back with where it is, to call on or pass next: here the player, whose
    // health a method on it then changes.
    REQUIRE(client.call("Game.GameManager:Player", {}, &error, &returned));
    REQUIRE(returned.starts_with("object:"));
    {
        const float before = game.read<float>("mono:Game.GameManager.instance.player.health");
        REQUIRE(client.call_on(game.process, returned, "Game.PlayerStats:TakeDamage", {"3"}, &error));
        CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == before - 3.0f);
    }
    std::string none = "x";
    REQUIRE(client.call("Game.GameManager:ThreadId", {}, &error, &none));
    CHECK(none.empty());  // a number isn't an object

    // An object by address, picking the overload by its parameters (as MMOD shows them).
    std::string why;
    const auto player = mmod::mono::resolve_path(client, game.process, "mono:Game.GameManager.instance.player", &why);
    INFO(why);
    REQUIRE(player);
    const auto playerAt = mmod::resolve(game.process, mmod::ModuleMap(), player->path);
    REQUIRE(playerAt);
    const auto object = game.process.read<Address>(*playerAt);
    REQUIRE(object);
    char address[32];
    std::snprintf(address, sizeof address, "object:%llX", static_cast<unsigned long long>(*object));
    const float health = game.read<float>("mono:Game.GameManager.instance.player.health");
    REQUIRE(client.call(heal, {address, "2.5"}, &error));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == health + 2.5f);
    // Full names (System.Single) work in Mono games too, as do short ones (PlayerStats).
    REQUIRE(client.call("Game.GameManager:Heal(Game.PlayerStats,System.Single)", {address, "1"}, &error));
    if (runtime == L"--mono") REQUIRE(client.call("Game.GameManager:Heal(PlayerStats,single)", {address, "1"}, &error));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == health + (runtime == L"--mono" ? 4.5f : 3.5f));

    // The game's exception, the first line of it.
    CHECK_FALSE(client.call("Game.GameManager:Fail", {}, &error));
    CHECK_THAT(error, ContainsSubstring("InvalidOperationException: nope"));
    CHECK_THAT(error, !ContainsSubstring("at Game"));

    // Refused before anything runs: wrong arguments, objects of another type, instance methods,
    // unknown methods.
    CHECK_FALSE(client.call("Game.GameManager:AddGold", {"lots"}, &error));
    CHECK_THAT(error, ContainsSubstring("isn't a"));
    CHECK_FALSE(client.call("Game.GameManager:AddGold", {}, &error));
    CHECK_THAT(error, ContainsSubstring("AddGold("));
    CHECK_FALSE(client.call(heal, {"object:10", "1"}, &error));
    CHECK_FALSE(client.call("Game.PlayerStats:TakeDamage", {"1"}, &error));
    CHECK_THAT(error, ContainsSubstring("belongs to an object"));
    CHECK_FALSE(client.call("Game.Nowhere:Thing", {}, &error));
    CHECK_THAT(error, ContainsSubstring("No class"));
    CHECK_FALSE(client.call("Game.GameManager:AddGold", {"1\t2"}, &error));
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold") == gold + 16);

    // Methods of an object: on the object a mono: path holds now, or on one at an address.
    const float before = game.read<float>("mono:Game.GameManager.instance.player.health");
    REQUIRE(client.call_on(game.process, "mono:Game.GameManager.instance.player", "Game.PlayerStats:TakeDamage", {"10"},
                           &error));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == before - 10);
    REQUIRE(client.call_on(game.process, address, "Game.PlayerStats:TakeDamage", {"-10"}, &error));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == before);
    // Refused: a static method on an object, a path that isn't an object, an object of another class.
    CHECK_FALSE(client.call_on(game.process, address, "Game.GameManager:AddGold", {"1"}, &error));
    CHECK_THAT(error, ContainsSubstring("is static"));
    CHECK_FALSE(client.call_on(game.process, "mono:Game.GameManager.instance.level", "Game.PlayerStats:TakeDamage", {"1"},
                               &error));
    CHECK_THAT(error, ContainsSubstring("isn't an object"));
    CHECK_FALSE(client.call_on(game.process, "mono:Game.GameManager.instance", "Game.PlayerStats:TakeDamage", {"1"}, &error));
    CHECK_THAT(error, ContainsSubstring("isn't a"));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == before);
}

TEST_CASE("the helper serves several connections and leaves cleanly with Mono attached") {
    MonoGame game;
    std::string error;
    REQUIRE(game.client->find("Game.GameManager", &error));
    // A second connection (e.g. the game clock) at the same time.
    auto second = mmod::HelperConnection::connect(game.target.pid(), &error);
    INFO(error);
    REQUIRE(second);
    REQUIRE(second->ping(&error));
    CHECK(second->protocol() == mmod::kHelperProtocol);
    auto third = mmod::HelperConnection::connect(game.target.pid(), &error);
    REQUIRE(third);
    const auto refused = third->request("mono types 0", &error);  // an image the helper never handed out
    REQUIRE(refused);
    CHECK(*refused == "error unknown assembly image");
    // Two unloads at once (from two connections): only one is accepted.
    std::optional<std::string> a, b;
    std::thread other([&] { b = third->request("unload", nullptr, std::chrono::seconds(5)); });
    a = second->request("unload", nullptr, std::chrono::seconds(5));
    other.join();
    const int byes = (a && *a == "bye" ? 1 : 0) + (b && *b == "bye" ? 1 : 0);
    CHECK(byes == 1);
    for (int i = 0; i < 50 && mmod::helper_loaded(game.process); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_FALSE(mmod::helper_loaded(game.process));
    CHECK(game.target.running());
    game.client.reset();
    auto fresh = mmod::mono::Client::attach(game.process, mmod::ModuleMap(game.process.modules()), MMOD_HELPER_PATH_W, &error);
    REQUIRE(fresh);
    second = mmod::HelperConnection::connect(game.target.pid(), &error);
    REQUIRE(second);
    game.client = std::move(fresh);
    // Unloading through one closes the others.
    const bool unloaded = game.client->helper().unload(game.process, &error);
    INFO("unload: " << error);
    REQUIRE(unloaded);
    CHECK_FALSE(mmod::helper_loaded(game.process));
    CHECK_FALSE(second->ping(&error));
    game.client.reset();
    CHECK(game.target.running());
    // And it comes back.
    auto again = mmod::mono::Client::attach(game.process, mmod::ModuleMap(game.process.modules()), MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(again);
    REQUIRE(again->find("Game.Inventory", &error));
    CHECK(again->helper().unload(game.process, &error));
}

// 32-bit Unity games: the 32-bit helper reads their classes, paths follow 4-byte pointers (strings,
// arrays and structs have smaller headers), objects are found, and game functions run.
TEST_CASE("Unity in 32-bit games (Mono and IL2CPP): classes, paths, objects and calls") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    MonoGame game(runtime, MMOD_TEST_TARGET32_PATH_W);
    REQUIRE(game.process.pointer_size() == 4);
    std::string error;
    const auto manager = game.client->find("Game.GameManager", &error);
    INFO(error);
    REQUIRE(manager);
    const auto player = game.client->find("Game.PlayerStats", &error);
    REQUIRE(player);
    const auto health = game.client->field(*player, "health");
    REQUIRE(health);
    CHECK(health->offset == 8);  // right after the 8-byte header

    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == 100.0f);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold") == 250);
    CHECK(game.read<double>("mono:Game.GameManager.instance.player.speed") == 1.5);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.inventory.coins") == 42);
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.difficulty") == 2);

    // A string field.
    const auto name = mmod::mono::resolve_path(*game.client, game.process, "mono:Game.GameManager.instance.player.name", &error);
    REQUIRE(name);
    const auto at = mmod::resolve(game.process, mmod::ModuleMap(), name->path);
    REQUIRE(at);
    const auto object = game.process.read_pointer(*at);
    REQUIRE(object);
    CHECK(mmod::mono::read_string(game.process, *object) == "Gnome");

    // Objects of a class, found in memory.
    const auto fields = game.client->all_fields(*player);
    const auto players = mmod::mono::find_instances(game.process, *player, 10, &fields);
    CHECK_FALSE(players.empty());

    // Game functions: a static one with an argument, one on an object, and what they return.
    const std::int32_t gold = game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold");
    REQUIRE(game.client->call("Game.GameManager:AddGold", {"5"}, &error));
    CHECK(game.read<std::int32_t>("mono:Game.GameManager.instance.player.gold") == gold + 5);
    REQUIRE(game.client->call_on(game.process, "mono:Game.GameManager.instance.player", "Game.PlayerStats:TakeDamage", {"10"},
                                 &error));
    CHECK(game.read<float>("mono:Game.GameManager.instance.player.health") == 90.0f);
    const auto thread = game.client->call("Game.GameManager:ThreadId", {}, &error);
    INFO(error);
    REQUIRE(thread);
    CHECK(std::stoul(*thread) != 0);
}
// A struct's methods: on a struct field where it is (changing it there), or on a copy given as numbers.
TEST_CASE("Unity (Mono and IL2CPP): game functions of structs") {
    const std::wstring runtime = GENERATE(std::wstring(L"--mono"), std::wstring(L"--il2cpp"));
    const bool x86 = GENERATE(false, true);
    MonoGame game(runtime, x86 ? MMOD_TEST_TARGET32_PATH_W : MMOD_TEST_TARGET_PATH_W);
    std::string error;
    CHECK(game.read<float>("mono:Game.GameManager.spawn.x") == 3.0f);
    const auto sum = game.client->call_on(game.process, "mono:Game.GameManager.spawn", "Game.Vec2:Sum", {}, &error);
    INFO(error);
    REQUIRE(sum);
    CHECK(*sum == "7");
    REQUIRE(game.client->call_on(game.process, "mono:Game.GameManager.spawn", "Game.Vec2:Scale", {"2"}, &error));
    CHECK(game.read<float>("mono:Game.GameManager.spawn.x") == 6.0f);
    CHECK(game.read<float>("mono:Game.GameManager.spawn.y") == 8.0f);
    // A copy, from numbers: the field stays as it is.
    CHECK(game.client->call_on(game.process, "10,5", "Game.Vec2:Sum", {}, &error) == "15");
    CHECK(game.read<float>("mono:Game.GameManager.spawn.x") == 6.0f);
    CHECK_FALSE(game.client->call_on(game.process, "1,2,3", "Game.Vec2:Sum", {}, &error));
    CHECK_THAT(error, ContainsSubstring("wrong number of fields"));
    // A field that's neither an object nor a struct.
    CHECK_FALSE(game.client->call_on(game.process, "mono:Game.GameManager.instance.level", "Game.Vec2:Sum", {}, &error));
    CHECK_THAT(error, ContainsSubstring("isn't an object or a struct"));
}
TEST_CASE("the free camera's looking and flying (Unity's rotations)") {
    using namespace mmod::free_look;
    // Quaternion.Euler(20, 30, 0), and back.
    const auto q = to_unity({30, 20});
    CHECK(q[0] == Catch::Approx(0.1677).margin(1e-3));
    CHECK(q[1] == Catch::Approx(0.2549).margin(1e-3));
    CHECK(q[2] == Catch::Approx(-0.0449).margin(1e-3));
    CHECK(q[3] == Catch::Approx(0.9513).margin(1e-3));
    const Look back = from_unity(q);
    CHECK(back.yaw == Catch::Approx(30));
    CHECK(back.pitch == Catch::Approx(20));
    // Turned right a quarter, flown forward a second at 5 m/s: along +X; never past straight down.
    const Look right = turned({0, 0}, 900, 0);
    CHECK(right.yaw == Catch::Approx(90));
    const auto at = flown({0, 2, -5}, right, 1, 0, 0, 5, 1);
    CHECK(at[0] == Catch::Approx(5));
    CHECK(at[1] == Catch::Approx(2));
    CHECK(at[2] == Catch::Approx(-5).margin(1e-9));
    CHECK(turned({0, 80}, 0, 500).pitch == Catch::Approx(89));
    const auto up = flown({0, 0, 0}, {0, 0}, 0, 0, 1, 5, 2);  // Space: straight up
    CHECK(up[1] == Catch::Approx(10));
}

TEST_CASE("Unity (IL2CPP): spawning copies of prefabs and scene objects where the camera looks") {
    MonoGame game(L"--il2cpp");
    std::string error;
    // The loaded prefabs: Crate, not its part Lid, and nothing that's in the scene.
    auto prefabs = game.client->scene_prefabs("", 100, &error);
    INFO(error);
    REQUIRE(prefabs);
    REQUIRE(prefabs->size() == 1);
    CHECK(prefabs->front().name == "Crate");
    CHECK(prefabs->front().id == -2001);
    CHECK(game.client->scene_prefabs("CRA", 100, &error)->size() == 1);  // by part of its name
    CHECK(game.client->scene_prefabs("player", 100, &error)->empty());   // the Player is in the scene
    // A copy 3 m where the camera (at 0,2,-5, looking along +z) looks, down on the floor (y = 0),
    // switched on although the prefab is kept off.
    auto copy = game.client->scene_spawn(-2001, 3, &error);
    INFO(error);
    REQUIRE(copy);
    CHECK(copy->name == "Crate(Clone)");
    CHECK(copy->active);
    CHECK(copy->position == "0,0,-2");
    auto again = game.client->scene_object(copy->id, &error);
    REQUIRE(again);
    // A scene object can be copied too.
    auto hat = game.client->scene_spawn(-1002, 5, &error);
    REQUIRE(hat);
    CHECK(hat->name == "Hat(Clone)");
    CHECK(hat->position == "0,0,0");
    // A prefab from the Resources folders, by its path (Resources.Load).
    const auto loaded = game.client->scene_load("props/crate", &error);
    REQUIRE(loaded);
    CHECK(loaded->id == -2001);
    CHECK_FALSE(game.client->scene_load("props/nothing", &error));
    CHECK(error.find("nothing at props/nothing") != std::string::npos);
    // Taken out again.
    REQUIRE(game.client->scene_destroy(copy->id, &error));
    CHECK_FALSE(game.client->scene_object(copy->id, &error));
    REQUIRE(game.client->scene_destroy(hat->id, &error));
    CHECK_FALSE(game.client->scene_spawn(12345, 3, &error));  // no such object
}

TEST_CASE("Unity (IL2CPP): the free camera, with the game's time stopped") {
    MonoGame game(L"--il2cpp");
    std::string error;
    auto camera = game.client->free_camera_start(true, &error);
    INFO(error);
    REQUIRE(camera);
    // Where the main camera is, looking where it looks.
    CHECK(camera->at == std::array<double, 3>{0, 2, -5});
    CHECK(camera->rotation == std::array<double, 4>{0, 0, 0, 1});
    CHECK(camera->time_scale == "1");
    auto node = game.client->scene_object(camera->object, &error);
    REQUIRE(node);
    CHECK(node->name == "MMOD free camera");
    CHECK(node->position == "0,2,-5");
    CHECK(game.client->call("UnityEngine.Time:get_timeScale", {}, &error).value_or("") == "0");
    // Turned right and flown forward.
    using namespace mmod::free_look;
    const Look look = turned(from_unity(camera->rotation), 900, 0);
    REQUIRE(game.client->free_camera_move(*camera, flown(camera->at, look, 1, 0, 0, 5, 1), to_unity(look), &error));
    node = game.client->scene_object(camera->object, &error);
    REQUIRE(node);
    CHECK(node->position == "5,2,-5");
    // Its view: the main camera's (copied), then narrower.
    CHECK(camera->camera != 0);
    CHECK(camera->fov == 60.0);
    REQUIRE(game.client->free_camera_fov(*camera, 35, &error));
    CHECK(game.client->call("UnityEngine.Object:FindObjectFromInstanceID", {std::to_string(camera->camera)}, &error).has_value());
    CHECK_FALSE(game.client->free_camera_fov(*camera, 500, &error));
    // The sun: read, turned, read back.
    const auto sun = game.client->sun_rotation(&error);
    REQUIRE(sun);
    CHECK(*sun == std::array<double, 4>{0, 0, 0, 1});
    const auto low = to_unity(Look{90, 10});
    REQUIRE(game.client->set_sun_rotation(low, &error));
    const auto turnedSun = game.client->sun_rotation(&error);
    REQUIRE(turnedSun);
    for (int i = 0; i < 4; ++i) CHECK(std::abs((*turnedSun)[i] - low[i]) < 1e-6);
    // Depth of field needs URP, which this made-up game doesn't have: said so, nothing changed.
    std::string urp;
    CHECK_FALSE(game.client->free_camera_match_pipeline(game.process, *camera, &urp));
    CHECK_FALSE(urp.empty());
    CHECK(camera->pipeline.empty());
    CHECK(game.client->free_camera_depth_of_field(game.process, *camera, 0, 2, &urp));  // off: nothing to do
    CHECK_FALSE(game.client->free_camera_depth_of_field(game.process, *camera, 3, 2, &urp));
    CHECK(urp.find("URP") != std::string::npos);
    CHECK(camera->dof.empty());
    // Off: the camera gone, the game's time going again.
    REQUIRE(game.client->free_camera_stop(*camera, &error));
    CHECK_FALSE(game.client->scene_object(camera->object, &error));
    CHECK(game.client->call("UnityEngine.Time:get_timeScale", {}, &error).value_or("") == "1");
    CHECK_FALSE(game.client->free_camera_move(*camera, camera->at, camera->rotation, &error));
}
