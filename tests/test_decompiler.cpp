// Ghidra's decompiler through MMOD's wrapper: functions of this test program, read from its own
// memory like MMOD reads a game's.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/disasm.hpp>
#include <mmod/decompiler/decompiler.hpp>

#include <windows.h>

#include <filesystem>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;

namespace {

struct Health {
    int current;
    int maximum;
};

// What a game does with a value; the decompiler should show the same logic.
extern "C" __declspec(noinline) int take_damage_for_test(Health* h, int amount) {
    h->current -= amount;
    if (h->current < 0) h->current = 0;
    return h->current * 100 / h->maximum;
}

// A call through a pointer stored in memory, like a call to an imported function.
extern "C" void (*volatile g_imported_for_test)(int) = nullptr;
extern "C" __declspec(noinline) void call_import_for_test(int x) {
    g_imported_for_test(x + 1);
}

std::filesystem::path languages() {
    return std::filesystem::path(MMOD_GHIDRA_DIR_W);
}

}  // namespace

TEST_CASE("the decompiler turns a function's machine code into C") {
    auto self = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(self.modules());
    std::string error;
    auto decompiler = mmod::decompiler::Decompiler::create(mmod::decompiler::process_source(self, modules), languages(), &error);
    INFO(error);
    REQUIRE(decompiler);
    const auto entry = reinterpret_cast<mmod::Address>(&take_damage_for_test);
    const auto r = decompiler->decompile(entry, "take_damage");
    INFO(r.error);
    REQUIRE(r.ok);
    INFO(r.code);
    CHECK_THAT(r.code, ContainsSubstring("take_damage("));
    CHECK_THAT(r.code, ContainsSubstring("100"));
    CHECK_THAT(r.code, ContainsSubstring("return"));
    CHECK_THAT(r.code, ContainsSubstring("if"));
    // Again (a second run of the same function), and an unnamed one gets a name from the source.
    CHECK(decompiler->decompile(entry).ok);
    const auto unnamed = decompiler->decompile(reinterpret_cast<mmod::Address>(&GetCurrentProcessId));
    INFO(unnamed.error);
    CHECK(unnamed.ok);
    // Unreadable memory is an error, not a crash.
    const auto nothing = decompiler->decompile(0x10);
    CHECK_FALSE(nothing.ok);
    CHECK_FALSE(nothing.error.empty());
}

TEST_CASE("calls through a named pointer read by name") {
    auto self = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(self.modules());
    std::string error;
    auto decompiler = mmod::decompiler::Decompiler::create(mmod::decompiler::process_source(self, modules), languages(), &error);
    REQUIRE(decompiler);
    decompiler->name_code_pointer(reinterpret_cast<mmod::Address>(&g_imported_for_test), "KERNEL32.dll!Beep");
    const auto r = decompiler->decompile(reinterpret_cast<mmod::Address>(&call_import_for_test), "call_import");
    INFO(r.error);
    REQUIRE(r.ok);
    INFO(r.code);
    CHECK_THAT(r.code, ContainsSubstring("Beep"));
}

TEST_CASE("structs and signatures turn offsets into field names") {
    auto self = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(self.modules());
    std::string error;
    auto decompiler = mmod::decompiler::Decompiler::create(mmod::decompiler::process_source(self, modules), languages(), &error);
    REQUIRE(decompiler);
    CHECK_FALSE(decompiler->has_struct("Game.Health"));
    decompiler->define_struct("Game.Health", 8, {{"maximum", 4, "int"}, {"current", 0, "int"}});
    CHECK(decompiler->has_struct("Game.Health"));
    decompiler->define_struct("Game.Health", 8, {});  // already defined: unchanged
    const auto entry = reinterpret_cast<mmod::Address>(&take_damage_for_test);
    decompiler->set_signature(entry, "Game.Health.TakeDamage", "int", {{"ptr:Game.Health", "this"}, {"int", "amount"}});
    const auto r = decompiler->decompile(entry);
    INFO(r.error);
    REQUIRE(r.ok);
    INFO(r.code);
    CHECK_THAT(r.code, ContainsSubstring("Game_Health *this"));
    CHECK_THAT(r.code, ContainsSubstring("int amount"));
    CHECK_THAT(r.code, ContainsSubstring("this->current"));
    CHECK_THAT(r.code, ContainsSubstring("this->maximum"));
}

TEST_CASE("types written in C, and a prototype, turn offsets into field names") {
    auto self = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(self.modules());
    std::string error;
    auto decompiler = mmod::decompiler::Decompiler::create(mmod::decompiler::process_source(self, modules), languages(), &error);
    REQUIRE(decompiler);
    // Natural layout, an enum, C spellings, and a struct placed by offset comments.
    const std::string types = R"(
        /* What a game keeps for its player. */
        enum State { Idle, Running = 5, Dead };
        struct Stats {
            unsigned int level;
            DWORD flags;
        };
        struct Health {
            int current;   // 0x0
            int maximum;   // 0x4
        };
        struct Player {
            Player* next;           // 0x8
            struct Health health;   // 0x40
            enum State state;       // 0x48
        };
    )";
    const bool defined = decompiler->define_types(types, &error);
    INFO(error);
    REQUIRE(defined);
    CHECK(decompiler->has_struct("Stats"));
    CHECK(decompiler->has_struct("Player"));
    const auto entry = reinterpret_cast<mmod::Address>(&take_damage_for_test);
    REQUIRE(decompiler->set_prototype(entry, "int TakeDamage(Health *this, int amount);", &error));
    const auto r = decompiler->decompile(entry);
    INFO(r.error);
    REQUIRE(r.ok);
    INFO(r.code);
    CHECK_THAT(r.code, ContainsSubstring("int TakeDamage(Health *this,int amount)"));
    CHECK_THAT(r.code, ContainsSubstring("this->current"));
    CHECK_THAT(r.code, ContainsSubstring("this->maximum"));

    // The usual C ways of writing a struct: typedef'd, and declared before it's defined.
    const bool more = decompiler->define_types(R"(
        struct Node;
        typedef struct Item { int count; Node *owner; } Item;
        typedef struct { float x; float y; } Vector2;
        struct Node { Node *next; Item item; Vector2 at; };
    )", &error);
    INFO(error);
    CHECK(more);
    CHECK(decompiler->has_struct("Item"));
    CHECK(decompiler->has_struct("Vector2"));
    CHECK(decompiler->has_struct("Node"));

    // Mistakes say where.
    CHECK_FALSE(decompiler->define_types("struct Broken { NoSuchType x; };", &error));
    CHECK_THAT(error, ContainsSubstring("struct Broken"));
    CHECK_FALSE(decompiler->define_types("struct Overlap { int a; // 0x8\n int b; // 0x4\n };", &error));
    CHECK_THAT(error, ContainsSubstring("overlaps"));
    CHECK_FALSE(decompiler->set_prototype(entry, "int (", &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("the decompiler says what's missing") {
    std::string error;
    CHECK_FALSE(mmod::decompiler::Decompiler::create({}, "C:\nowhere", &error));
    CHECK_THAT(error, ContainsSubstring("x86-64 language file is missing"));
}

// 32-bit games: their code is decompiled as 32-bit x86 (the 32-bit practice program's hunger code).
TEST_CASE("the decompiler reads 32-bit code") {
    TestTarget target(L"", MMOD_TEST_TARGET32_PATH_W);
    mmod::Address code = target.address("hunger", true);
    REQUIRE(code != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    // (An incremental-link thunk first: jmp to the function itself.)
    const auto first = mmod::disassemble(process, code, 1);
    REQUIRE(first.size() == 1);
    if (first[0].text.rfind("jmp", 0) == 0 && first[0].target) code = *first[0].target;
    std::string error;
    auto decompiler = mmod::decompiler::Decompiler::create(mmod::decompiler::process_source(process, modules), languages(), &error, true);
    INFO(error);
    REQUIRE(decompiler);
    const auto r = decompiler->decompile(code, "drain_hunger");
    INFO(r.error);
    REQUIRE(r.ok);
    INFO(r.code);
    CHECK_THAT(r.code, ContainsSubstring("drain_hunger("));
    CHECK_THAT(r.code, ContainsSubstring("param_1"));
    CHECK((r.code.find("+ -1") != std::string::npos || r.code.find("- 1") != std::string::npos));
}