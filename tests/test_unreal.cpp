// The Unreal reader, tested against the fake Unreal Engine 5.4 layout in MMOD-TestTarget.exe.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/pointer.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/core/unreal_path.hpp>
#include <mmod/core/unreal_usmap.hpp>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

using mmod::Address;
using mmod::unreal::Reader;

namespace {

// Starts MMOD-TestTarget.exe (no window) for the duration of a test.
class TestTarget {
public:
    explicit TestTarget(const std::wstring& arguments = L"") {
        std::wstring command = L"\"" + std::wstring(MMOD_TEST_TARGET_PATH_W) + L"\"" + (arguments.empty() ? L"" : L" " + arguments);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                            nullptr, &startup, &info_)) {
            FAIL("could not start MMOD-TestTarget.exe");
        }
    }
    ~TestTarget() {
        TerminateProcess(info_.hProcess, 0);
        WaitForSingleObject(info_.hProcess, 5000);
        CloseHandle(info_.hThread);
        CloseHandle(info_.hProcess);
    }
    std::uint32_t pid() const { return info_.dwProcessId; }

private:
    PROCESS_INFORMATION info_{};
};

// The target builds its fake engine at startup; retry until it is there.
std::unique_ptr<Reader> attach(const mmod::Process& process, mmod::ModuleMap* modules) {
    std::string error;
    for (int attempt = 0; attempt < 50; ++attempt) {
        *modules = mmod::ModuleMap(process.modules());
        if (auto reader = Reader::attach(process, *modules, &error)) return reader;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    FAIL("attach failed: " << error);
    return nullptr;
}

}  // namespace

TEST_CASE("the Unreal reader finds names, objects, classes and GWorld") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);

    CHECK(reader->name(0) == "None");
    CHECK(reader->layout().item_size == 24);
    CHECK(reader->layout().property_extra == 0x70);
    CHECK(reader->object_count() > 15);
    CHECK(reader->object_name(reader->object_at(0)) == "/Script/CoreUObject");
    CHECK(reader->gworld() != 0);

    const Address world = reader->world();
    CHECK(reader->object_name(world) == "TestMap");
    CHECK(reader->class_name(world) == "World");
    CHECK(reader->path_name(world) == "/Game/Maps/TestMap.TestMap");

    const Address character = reader->find_class("BP_TestCharacter_C");
    REQUIRE(character != 0);
    CHECK(reader->object_name(reader->super_of(character)) == "Pawn");
    CHECK(reader->struct_size(character) == 0x500);
    CHECK(reader->is_object(character));
    CHECK_FALSE(reader->is_object(character + 8));

    const auto found = reader->find_objects("testchar", 10);
    REQUIRE(found.size() == 2);  // the class and the instance
    CHECK(std::any_of(found.begin(), found.end(), [](const auto& o) { return o.name == "BP_TestCharacter_C_0"; }));

    // Objects of a class or one made from it: the character is a Pawn, and both are Actors.
    const auto pawns = reader->instances_of("Pawn", 100);
    CHECK(std::any_of(pawns.begin(), pawns.end(), [](const auto& o) { return o.name == "BP_TestCharacter_C_0"; }));
    const auto actors = reader->instances_of("Actor", 100);
    CHECK(std::any_of(actors.begin(), actors.end(), [](const auto& o) { return o.class_name == "PlayerController"; }));
    CHECK(std::any_of(actors.begin(), actors.end(), [](const auto& o) { return o.name == "BP_TestCharacter_C_0"; }));
    CHECK(std::none_of(actors.begin(), actors.end(), [](const auto& o) { return o.name.rfind("Default__", 0) == 0; }));
    CHECK(reader->instances_of("NoSuchClass", 100).empty());
    CHECK(reader->instances_of("Actor", 1).size() == 1);
}

TEST_CASE("a mappings file (.usmap) lists the game's classes, structs and enums") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);

    mmod::unreal::UsmapSummary summary;
    const auto bytes = mmod::unreal::make_usmap(*reader, &summary);
    REQUIRE_FALSE(bytes.empty());
    CHECK(bytes[0] == 0xC4);
    CHECK(bytes[1] == 0x30);
    mmod::unreal::UsmapContents usmap;
    std::string error;
    REQUIRE(mmod::unreal::read_usmap(bytes, &usmap, &error));
    CHECK(usmap.structs.size() == summary.structs);
    CHECK(usmap.enums.size() == summary.enums);
    // ETestSpeed's values skip (1, 2, 5), so each entry carries its value (version 4).
    CHECK(usmap.version == 4);
    const auto speed = std::find_if(usmap.enums.begin(), usmap.enums.end(), [](const auto& e) { return e.name == "ETestSpeed"; });
    REQUIRE(speed != usmap.enums.end());
    CHECK(speed->entries == std::vector<std::pair<std::int64_t, std::string>>{{1, "Walking"}, {2, "Running"}, {5, "Crawling"}});

    auto find = [&](const char* name) {
        const auto it = std::find_if(usmap.structs.begin(), usmap.structs.end(), [&](const auto& s) { return s.name == name; });
        REQUIRE(it != usmap.structs.end());
        return *it;
    };
    auto typeOf = [](const mmod::unreal::UsmapContents::Struct& s, const char* name) {
        for (const auto& p : s.properties) {
            if (p.name == name) return p.type;
        }
        return std::string("(missing)");
    };
    const auto character = find("BP_TestCharacter_C");
    CHECK(character.super == "Pawn");
    CHECK(typeOf(character, "Health") == "FloatProperty");
    CHECK(typeOf(character, "Stats") == "StructProperty<TestStats>");
    CHECK(typeOf(character, "Speeds") == "MapProperty<EnumProperty<ETestSpeed:ByteProperty>,DoubleProperty>");
    CHECK(typeOf(character, "Debug Items") == "ArrayProperty<IntProperty>");
    CHECK(typeOf(character, "Target") == "ObjectProperty");
    // Each property's index counts the ones before it, in the struct's own order.
    for (std::size_t i = 0; i < character.properties.size(); ++i) CHECK(character.properties[i].index == i);
    CHECK(character.property_count == character.properties.size());
    const auto stats = find("TestStats");
    CHECK(stats.super.empty());
    CHECK(typeOf(stats, "XP") == "FloatProperty");
    // Functions aren't structs here.
    CHECK(std::none_of(usmap.structs.begin(), usmap.structs.end(), [](const auto& s) { return s.name == "UpdateThirst"; }));
}

TEST_CASE("the Unreal reader also reads Unreal Engine 4 (4.25-4.27) games") {
    TestTarget target(L"--ue4");
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    CHECK(reader->unreal4());
    CHECK(reader->engine_name() == "Unreal Engine 4");
    CHECK(reader->layout().field_name == 0x28);
    CHECK(reader->layout().property_extra == 0x78);
    const Address pawn = reader->player_pawn();
    REQUIRE(pawn != 0);
    CHECK(reader->object_name(pawn) == "BP_TestCharacter_C_0");
    std::string error;
    const auto health = mmod::unreal::resolve_path(*reader, process, modules, "player.Health", &error);
    INFO(error);
    REQUIRE(health);
    CHECK(process.read<float>(*mmod::resolve(process, modules, health->path)) == 87.5f);
    const auto speeds = mmod::unreal::resolve_path(*reader, process, modules, "player.Speeds[Crawling]", &error);
    CHECK(speeds);
    CHECK(mmod::unreal::character_speed(*reader, process, modules) == 1.0f);
}

TEST_CASE("the Unreal reader also reads Unreal Engine 5.7's object list") {
    TestTarget target(L"--ue57");
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    CHECK(reader->layout().item_object == 8);
    const Address pawn = reader->player_pawn();
    REQUIRE(pawn != 0);
    CHECK(reader->object_name(pawn) == "BP_TestCharacter_C_0");
    CHECK(reader->object_name(reader->object_at(0)) == "/Script/CoreUObject");
}

TEST_CASE("the Unreal reader also reads Unreal Engine 4 before 4.23") {
    TestTarget target(L"--ue4old");
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    CHECK(reader->unreal4());
    CHECK(reader->name(1) == "ByteProperty");
    CHECK(reader->layout().struct_super == 0x30);
    CHECK(reader->layout().struct_properties == 0x38);
    CHECK(reader->layout().property_offset == 0x4C);
    CHECK(reader->object_count() > 50);
    const Address pawn = reader->player_pawn();
    REQUIRE(pawn != 0);
    CHECK(reader->object_name(pawn) == "BP_TestCharacter_C_0");
    std::string error;
    const auto health = mmod::unreal::resolve_path(*reader, process, modules, "player.Health", &error);
    INFO(error);
    REQUIRE(health);
    CHECK(process.read<float>(*mmod::resolve(process, modules, health->path)) == 87.5f);
    CHECK(mmod::unreal::resolve_path(*reader, process, modules, "player.Speeds[Crawling]", &error));
    CHECK(mmod::unreal::resolve_path(*reader, process, modules, "player.bGodMode", &error));
    // A class's fields are its properties only (its functions are in the same list).
    const auto props = reader->properties(reader->class_of(pawn));
    CHECK(std::none_of(props.begin(), props.end(), [](const auto& p) { return p.type == "Function"; }));
}

TEST_CASE("the Unreal reader follows GWorld to the player and reads its fields") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);

    std::vector<std::int64_t> offsets;
    const Address pawn = reader->player_pawn(&offsets);
    REQUIRE(pawn != 0);
    CHECK(reader->object_name(pawn) == "BP_TestCharacter_C_0");
    CHECK(reader->is_a(pawn, "Actor"));
    CHECK_FALSE(reader->is_a(pawn, "World"));
    CHECK(offsets == std::vector<std::int64_t>{0x1D8, 0x38, 0, 0x30, 0x338, 0});

    // The offsets form a pointer path from GWorld that leads to the pawn.
    const mmod::PointerPath path{reader->main_module().name, reader->gworld() - reader->main_module().base, offsets};
    CHECK(mmod::resolve(process, modules, path) == pawn);

    const auto props = reader->properties(reader->class_of(pawn));
    auto get = [&](const std::string& name) {
        const auto it = std::find_if(props.begin(), props.end(), [&](const auto& p) { return p.name == name; });
        REQUIRE(it != props.end());
        return *it;
    };
    const auto health = get("Health");
    CHECK(health.type == "FloatProperty");
    CHECK(health.offset == 0x400);
    CHECK(reader->format_value(pawn, health) == "87.5");
    CHECK(reader->format_value(pawn, get("Stamina")) == "64.25");
    CHECK(reader->format_value(pawn, get("Ammo")) == "30");
    CHECK(reader->format_value(pawn, get("bGodMode")) == "false");
    CHECK(get("bGodMode").bool_mask == 2);
    CHECK(reader->format_value(pawn, get("PlayerName")) == "\"Tester\"");
    CHECK(reader->format_value(pawn, get("RootComponent")).starts_with("CollisionCylinder"));  // inherited from Actor
    CHECK(reader->format_value(pawn, get("Target")) == "null");

    const auto stats = get("Stats");
    REQUIRE(stats.is_struct());
    CHECK(reader->object_name(stats.struct_type) == "TestStats");
    const auto inner = reader->properties(stats.struct_type);
    REQUIRE(inner.size() == 2);
    CHECK(reader->format_value(pawn + stats.offset, inner[0]) == "7");
    CHECK(reader->format_value(pawn + stats.offset, inner[1]) == "1234.5");

    // FText (non-ASCII comes out as UTF-8).
    CHECK(reader->format_value(pawn, get("Title")) == "\"Wanderer \xC3\x9C\"");

    // TMap<uint8, double> with a freed slot: 3 entries, in slots 0, 1 and 3.
    const auto speeds = get("Speeds");
    REQUIRE(speeds.is_map());
    CHECK(reader->read_property(speeds.map_key).type == "ByteProperty");
    CHECK(reader->read_property(speeds.map_value).type == "DoubleProperty");
    CHECK(speeds.map_value_offset == 8);
    CHECK(speeds.map_stride == 0x18);
    CHECK(reader->format_value(pawn, speeds) == "3 items");
    CHECK(reader->used_slots(pawn + speeds.offset, 100) == std::vector<std::int32_t>{0, 1, 3});
    CHECK(reader->used_slots(pawn + speeds.offset, 2) == std::vector<std::int32_t>{0, 1});
    const auto key = reader->read_property(speeds.map_key);
    REQUIRE(key.enum_type != 0);
    CHECK(reader->enum_name(key.enum_type, 2) == "Running");
    CHECK(reader->enum_name(key.enum_type, 5) == "Crawling");
    CHECK(reader->enum_name(key.enum_type, 3).empty());

    CHECK(std::is_sorted(props.begin(), props.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; }));
}

TEST_CASE("what changed: snapshots of the player's numbers, and the ones that changed") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    const Address pawn = reader->player_pawn();
    REQUIRE(pawn != 0);
    const auto before = mmod::unreal::snapshot_fields(*reader, process, pawn, "player");
    auto has = [](const std::vector<mmod::unreal::FieldValue>& v, const std::string& path) {
        return std::any_of(v.begin(), v.end(), [&](const auto& f) { return f.path == path; });
    };
    CHECK(has(before, "player.Health"));
    CHECK(has(before, "player.CharacterMovement.MovementMode"));  // a component, one step on
    // Something happens in the game: health goes down.
    REQUIRE(process.write<float>(pawn + 0x400, 50.0f));
    const auto changes = mmod::unreal::compare_fields(before, mmod::unreal::snapshot_fields(*reader, process, pawn, "player"));
    REQUIRE(changes.size() == 1);
    CHECK(changes[0].path == "player.Health");
    CHECK(changes[0].before == "87.5");
    CHECK(changes[0].after == "50");
    REQUIRE(process.write<float>(pawn + 0x400, 87.5f));
}

TEST_CASE("Unreal paths resolve fields, structs, objects and errors") {
    using mmod::unreal::resolve_path;
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    const Address pawn = reader->player_pawn();
    REQUIRE(pawn != 0);

    std::string error;
    auto player = resolve_path(*reader, process, modules, "player", &error);
    REQUIRE(player);
    CHECK(player->is_object);
    CHECK(player->object == pawn);
    CHECK(player->path.module == reader->main_module().name);  // stable: from GWorld

    auto health = resolve_path(*reader, process, modules, "player.Health", &error);
    REQUIRE(health);
    CHECK_FALSE(health->is_object);
    CHECK(health->property.type == "FloatProperty");
    CHECK(health->description == "player.Health");
    CHECK(mmod::resolve(process, modules, health->path) == pawn + 0x400);
    CHECK(mmod::unreal::value_type_of(health->property) == std::pair{mmod::ValueType::Float, 4});

    // Case-insensitive names, struct fields.
    auto level = resolve_path(*reader, process, modules, "Player.stats.level", &error);
    REQUIRE(level);
    CHECK(level->description == "Player.Stats.Level");
    CHECK(mmod::resolve(process, modules, level->path) == pawn + 0x430);

    // Map entries by key (enum keys by name, any case); missing keys list the ones there are.
    auto crawling = resolve_path(*reader, process, modules, "player.Speeds[crawling]", &error);
    INFO(error);
    REQUIRE(crawling);
    CHECK(crawling->property.type == "DoubleProperty");
    CHECK(crawling->description == "player.Speeds[Crawling]");
    const auto entries = process.read<Address>(pawn + 0x440).value_or(0);
    CHECK(mmod::resolve(process, modules, crawling->path) == entries + 3 * 0x18 + 8);  // slot 3
    CHECK(process.read<double>(*mmod::resolve(process, modules, crawling->path)) == 100.0);
    CHECK_FALSE(resolve_path(*reader, process, modules, "player.Speeds[Flying]", &error));
    CHECK(error.find("Keys: Walking, Running, Crawling") != std::string::npos);
    CHECK_FALSE(resolve_path(*reader, process, modules, "player.Health[Walking]", &error));

    // Bools: the value path points at the byte holding the bit.
    auto god = resolve_path(*reader, process, modules, "player.bGodMode", &error);
    REQUIRE(god);
    CHECK(mmod::resolve(process, modules, mmod::unreal::value_path(*god)) == pawn + 0x414);
    // A true/false, in one bit of that byte.
    REQUIRE(mmod::unreal::value_type_of(god->property));
    CHECK(mmod::unreal::value_type_of(god->property)->first == mmod::ValueType::Bool);
    CHECK(god->property.bool_mask == 2);

    // Following object pointers and array elements from the world.
    auto world_pawn = resolve_path(*reader, process, modules,
                                   "world.OwningGameInstance.LocalPlayers[0].PlayerController.AcknowledgedPawn", &error);
    REQUIRE(world_pawn);
    const auto field = mmod::resolve(process, modules, world_pawn->path);
    REQUIRE(field);
    CHECK(process.read<Address>(*field) == pawn);
    auto world_health = resolve_path(*reader, process, modules,
                                     "world.OwningGameInstance.LocalPlayers[0].PlayerController.AcknowledgedPawn.Health", &error);
    REQUIRE(world_health);
    CHECK(mmod::resolve(process, modules, world_health->path) == pawn + 0x400);

    // By object number (absolute).
    const auto found = reader->find_objects("BP_TestCharacter_C_0", 1);
    REQUIRE(found.size() == 1);
    auto by_index = resolve_path(*reader, process, modules, "object:" + std::to_string(found[0].index) + ".Ammo", &error);
    REQUIRE(by_index);
    CHECK(by_index->path.module.empty());
    CHECK(mmod::resolve(process, modules, by_index->path) == pawn + 0x410);

    // Errors explain themselves.
    CHECK_FALSE(resolve_path(*reader, process, modules, "player.Nope", &error));
    CHECK(error.find("No field 'Nope'") != std::string::npos);
    CHECK_FALSE(resolve_path(*reader, process, modules, "enemy.Health", &error));
    CHECK(error.find("start with player") != std::string::npos);
    CHECK_FALSE(resolve_path(*reader, process, modules, "player.Health.Value", &error));
    CHECK_FALSE(resolve_path(*reader, process, modules, "world.OwningGameInstance.LocalPlayers[5]", &error));
    CHECK(error.find("has 1 items") != std::string::npos);
    // An array whose element property comes after Unreal 5's array flags, and a name with a space.
    const auto item = resolve_path(*reader, process, modules, "player.Debug Items[1]", &error);
    INFO(error);
    REQUIRE(item);
    CHECK(item->property.type == "IntProperty");
    CHECK(process.read<std::int32_t>(*resolve(process, modules, item->path)).value_or(0) == 22);
    CHECK_FALSE(resolve_path(*reader, process, modules, "player.Debug Items[3]", &error));
    CHECK(error.find("has 3 items") != std::string::npos);
    CHECK_FALSE(resolve_path(*reader, process, modules, "player.Target.Anything", &error));
    CHECK(error.find("null") != std::string::npos);
}

TEST_CASE("the game speed is the world's time dilation") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    std::string error;
    REQUIRE(mmod::unreal::game_speed(*reader, process, modules, &error) == 1.0f);
    REQUIRE(mmod::unreal::set_game_speed(*reader, process, modules, 2.5f, &error));
    CHECK(mmod::unreal::game_speed(*reader, process, modules) == 2.5f);
    // Out of range: clamped to MMOD's limits.
    REQUIRE(mmod::unreal::set_game_speed(*reader, process, modules, 50.0f, &error));
    CHECK(mmod::unreal::game_speed(*reader, process, modules) == mmod::unreal::kMaxGameSpeed);
    REQUIRE(mmod::unreal::set_game_speed(*reader, process, modules, 0.0f, &error));
    CHECK(mmod::unreal::game_speed(*reader, process, modules) == mmod::unreal::kMinGameSpeed);
    // The engine's own limit is widened when it would clamp the new speed.
    const auto max = mmod::unreal::resolve_path(*reader, process, modules, "world.PersistentLevel.WorldSettings.MaxGlobalTimeDilation");
    REQUIRE(max);
    const Address maxAt = *mmod::resolve(process, modules, max->path);
    REQUIRE(process.write<float>(maxAt, 4.0f));
    REQUIRE(mmod::unreal::set_game_speed(*reader, process, modules, 8.0f, &error));
    CHECK(process.read<float>(maxAt) == 8.0f);
    REQUIRE(mmod::unreal::set_game_speed(*reader, process, modules, 1.0f, &error));
}

TEST_CASE("the character's speed is the player's own time dilation") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::ModuleMap modules;
    auto reader = attach(process, &modules);
    std::string error;
    REQUIRE(mmod::unreal::character_speed(*reader, process, modules, &error) == 1.0f);
    REQUIRE(mmod::unreal::set_character_speed(*reader, process, modules, 2.0f, &error));
    CHECK(mmod::unreal::character_speed(*reader, process, modules) == 2.0f);
    CHECK(mmod::unreal::game_speed(*reader, process, modules) == 1.0f);  // the world's is its own
    REQUIRE(mmod::unreal::set_character_speed(*reader, process, modules, 100.0f, &error));
    CHECK(mmod::unreal::character_speed(*reader, process, modules) == mmod::unreal::kMaxGameSpeed);
    REQUIRE(mmod::unreal::set_character_speed(*reader, process, modules, 1.0f, &error));
}
