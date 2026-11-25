// The Unreal reader, tested against the fake Unreal Engine 5.4 layout in MMOD-TestTarget.exe.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/pointer.hpp>
#include <mmod/core/unreal.hpp>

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
    TestTarget() {
        std::wstring command = L"\"" + std::wstring(MMOD_TEST_TARGET_PATH_W) + L"\"";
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
    CHECK(reader->format_value(pawn, get("RootComponent")) == "null");  // inherited from Actor

    const auto stats = get("Stats");
    REQUIRE(stats.is_struct());
    CHECK(reader->object_name(stats.struct_type) == "TestStats");
    const auto inner = reader->properties(stats.struct_type);
    REQUIRE(inner.size() == 2);
    CHECK(reader->format_value(pawn + stats.offset, inner[0]) == "7");
    CHECK(reader->format_value(pawn + stats.offset, inner[1]) == "1234.5");

    CHECK(std::is_sorted(props.begin(), props.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; }));
}
