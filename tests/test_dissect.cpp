// The data dissector, against the fake Unreal character in MMOD-TestTarget.exe:
// Health float at +0x400, Stamina double at +0x408, Ammo int32 at +0x410, Speeds map (a heap
// pointer first) at +0x440.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/dissect.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/core/unreal_path.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>

#include "test_target_process.hpp"

using mmod::Address;
using mmod::ValueType;

namespace {

const mmod::StructField* at(const std::vector<mmod::StructField>& fields, std::int32_t offset) {
    const auto it = std::find_if(fields.begin(), fields.end(), [&](const auto& f) { return f.offset == offset; });
    return it == fields.end() ? nullptr : &*it;
}

}  // namespace

TEST_CASE("the dissector guesses floats, doubles, integers and pointers") {
    TestTarget target;
    const Address health = target.address("unreal health");
    REQUIRE(health != 0);
    const Address pawn = health - 0x400;
    auto process = mmod::Process::open(target.pid());

    const auto fields = mmod::guess_fields(process, pawn + 0x400, 0x48);
    const auto* f0 = at(fields, 0x0);
    const auto* f8 = at(fields, 0x8);
    const auto* f10 = at(fields, 0x10);
    const auto* f40 = at(fields, 0x40);
    REQUIRE(f0);
    REQUIRE(f8);
    REQUIRE(f10);
    REQUIRE(f40);
    CHECK(f0->type == ValueType::Float);
    CHECK(f8->type == ValueType::Double);
    CHECK(f10->type == ValueType::Int32);
    CHECK(f40->pointer);
    CHECK(f0->name == "field_0x0");
    // Fields are in order and don't overlap.
    for (std::size_t i = 1; i < fields.size(); ++i) CHECK(fields[i].offset >= fields[i - 1].end());

    const auto snap = mmod::take_snapshot(process, pawn + 0x400, 0x48);
    CHECK(mmod::format_field(*f0, snap.field_bytes(*f0)) == "87.5");
    CHECK(mmod::format_field(*f8, snap.field_bytes(*f8)) == "64.25");
    CHECK(mmod::format_field(*f10, snap.field_bytes(*f10)) == "30");
    CHECK(mmod::format_field(*f40, snap.field_bytes(*f40)).rfind("0x0000", 0) == 0);
}

TEST_CASE("snapshots show which fields changed") {
    TestTarget target;
    const Address health = target.address("unreal health");
    auto process = mmod::Process::open(target.pid());
    const Address base = health - 0x10;

    const auto a = mmod::take_snapshot(process, base, 0x30);
    REQUIRE(process.write<float>(health, 12.0f));
    const auto b = mmod::take_snapshot(process, base, 0x30);
    REQUIRE(process.write<float>(health, 87.5f));

    CHECK(mmod::changed_offsets(a, b) == std::vector<std::int32_t>{0x10});
    mmod::StructField healthField;
    healthField.offset = 0x10;
    healthField.type = ValueType::Float;
    mmod::StructField ammoField;
    ammoField.offset = 0x20;
    CHECK(mmod::field_changed(healthField, a, b));
    CHECK_FALSE(mmod::field_changed(ammoField, a, b));

    // Unreadable memory is never "changed".
    const auto none = mmod::take_snapshot(process, 0x10, 0x20);
    CHECK(none.field_bytes(healthField).empty());
    CHECK_FALSE(mmod::field_changed(healthField, none, b));
}

TEST_CASE("an Unreal class becomes a named, typed layout") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::unique_ptr<mmod::unreal::Reader> reader;
    for (int i = 0; i < 50 && !reader; ++i) {
        std::string error;
        reader = mmod::unreal::Reader::attach(process, modules, &error);
        if (!reader) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    REQUIRE(reader);
    const Address pawn = reader->player_pawn();
    REQUIRE(pawn);
    const auto fields = mmod::unreal::struct_fields(*reader, reader->class_of(pawn));
    auto named = [&](const std::string& name) {
        const auto it = std::find_if(fields.begin(), fields.end(), [&](const auto& f) { return f.name == name; });
        REQUIRE(it != fields.end());
        return *it;
    };
    CHECK(named("Health").offset == 0x400);
    CHECK(named("Health").type == ValueType::Float);
    CHECK(named("Ammo").type == ValueType::Int32);
    CHECK(named("RootComponent").pointer);      // inherited from Actor
    CHECK(named("Speeds").type == ValueType::Bytes);
    CHECK(named("Speeds").length == 0x50);
    CHECK(named("bGodMode").type == ValueType::Int8);
    CHECK(named("Health").note == "FloatProperty");
    CHECK(named("Health").source != 0);
}
