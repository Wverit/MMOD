// The Godot reader, against the fake Godot 4.1 game in MMOD-TestTarget.exe --godot.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/godot.hpp>
#include <mmod/core/pointer.hpp>

#include <algorithm>
#include <chrono>
#include <thread>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;
using mmod::Address;

namespace {

std::unique_ptr<mmod::godot::Reader> attach(const mmod::Process& process) {
    std::string error;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (auto reader = mmod::godot::Reader::attach(process, mmod::ModuleMap(process.modules()), &error)) return reader;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    FAIL("attach failed: " << error);
    return nullptr;
}

}  // namespace

TEST_CASE("a game without Godot isn't taken for one") {
    TestTarget target;  // no --godot
    auto process = mmod::Process::open(target.pid());
    std::string error;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK_FALSE(mmod::godot::is_godot(process, mmod::ModuleMap(process.modules())));
    CHECK_FALSE(mmod::godot::Reader::attach(process, mmod::ModuleMap(process.modules()), &error));
    CHECK_THAT(error, ContainsSubstring("Not a Godot game"));
}

TEST_CASE("the Godot reader walks the scene tree and reads GDScript variables") {
    TestTarget target(L"--godot");
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    auto reader = attach(process);
    CHECK(reader->engine_name() == "Godot 4.1.1");
    CHECK(reader->object_count() >= 8);

    // The tree: names (a run-time one included), classes, parents, paths.
    const Address root = reader->root();
    CHECK(reader->node_name(root) == "root");
    CHECK(reader->class_name(root) == "Window");
    CHECK(reader->class_name(reader->tree()) == "SceneTree");
    std::vector<std::string> names;
    for (const Address child : reader->children(root)) names.push_back(reader->node_name(child));
    CHECK(names == std::vector<std::string>{"Globals", "main"});
    const Address player = reader->find_node("main/Player");
    REQUIRE(player);
    CHECK(reader->find_node("/root/main/Player") == player);
    CHECK(reader->class_name(player) == "Node3D");
    CHECK(reader->node_path(player) == "main/Player");
    CHECK(reader->node_name(reader->parent(player)) == "main");
    CHECK(reader->find_node("main/game manager"));
    CHECK_FALSE(reader->find_node("main/Nobody"));
    CHECK(reader->find_nodes("play", 10) == std::vector<Address>{player});

    // The script's variables, by index, with their values.
    const auto vars = reader->variables(player);
    REQUIRE(vars.size() == 4);
    CHECK(vars[0].name == "health");
    CHECK(vars[0].type == mmod::godot::Int);
    CHECK(reader->format_variant(vars[0].variant) == "100");
    CHECK(reader->format_variant(vars[1].variant) == "2.5");
    CHECK(reader->format_variant(vars[2].variant) == "true");
    CHECK(reader->format_variant(vars[3].variant) == "\"Hero\"");
    CHECK(reader->variables(reader->find_node("main/Enemy")).empty());

    // Paths: a pointer chain from SceneTree::singleton to the value, with its type.
    std::string error;
    const auto health = mmod::godot::resolve_path(*reader, "godot:main/Player.health", &error);
    INFO(error);
    REQUIRE(health);
    REQUIRE(health->value_type);
    CHECK(health->value_type->first == mmod::ValueType::Int64);
    const auto at = mmod::resolve(process, modules, health->path);
    REQUIRE(at);
    CHECK(process.read<std::int64_t>(*at) == 100);
    REQUIRE(process.write<std::int64_t>(*at, 250));
    CHECK(reader->format_variant(vars[0].variant) == "250");
    const auto speed = mmod::godot::resolve_path(*reader, "godot:main/Player.speed");
    REQUIRE(speed);
    CHECK(process.read<double>(*mmod::resolve(process, modules, speed->path)) == 2.5);
    const auto title = mmod::godot::resolve_path(*reader, "godot:main/Player.title");
    REQUIRE(title);
    CHECK_FALSE(title->value_type);  // a String: not a number
    const auto node = mmod::godot::resolve_path(*reader, "godot:main/game manager");
    REQUIRE(node);
    CHECK(mmod::resolve(process, modules, node->path) == reader->find_node("main/game manager"));
    CHECK_FALSE(mmod::godot::resolve_path(*reader, "godot:main/Player.mana", &error));
    CHECK_THAT(error, ContainsSubstring("no variable mana"));
}
