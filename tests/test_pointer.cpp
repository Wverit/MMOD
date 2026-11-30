// Pointer paths and the pointer scanner, tested on a pointer chain inside the test runner itself.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <mmod/core/pointer.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>

#include "test_target_process.hpp"

using mmod::Address;
using mmod::PointerPath;

namespace {

struct Inner {
    std::uint8_t padding[0x18];
    std::int32_t value = 4242;
};

struct Outer {
    std::uint8_t padding[0x40];
    Inner* inner = nullptr;
};

// Static: lives in this EXE's data section. g_root -> Outer, Outer+0x40 -> Inner, Inner+0x18 = value
Outer* g_root = nullptr;

std::wstring exe_name() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    return s.substr(s.find_last_of(L'\\') + 1);
}

Address address_of(const void* p) {
    return reinterpret_cast<Address>(p);
}

}  // namespace

TEST_CASE("pointer paths resolve step by step") {
    auto process = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(process.modules());
    auto inner = std::make_unique<Inner>();
    auto outer = std::make_unique<Outer>();
    outer->inner = inner.get();
    g_root = outer.get();

    const auto exe_base = reinterpret_cast<Address>(GetModuleHandleW(nullptr));
    const PointerPath path{exe_name(), address_of(&g_root) - exe_base, {0x40, 0x18}};
    REQUIRE(path.is_pointer());
    REQUIRE(mmod::resolve(process, modules, path) == address_of(&inner->value));

    // No offsets: a plain (module-relative or absolute) address.
    CHECK(mmod::resolve(process, modules, {exe_name(), 0x10, {}}) == exe_base + 0x10);
    CHECK(mmod::resolve(process, modules, {L"", 0x1234, {}}) == Address{0x1234});

    // A null pointer along the way, or a module that isn't loaded, can't be resolved.
    outer->inner = nullptr;
    CHECK_FALSE(mmod::resolve(process, modules, path).has_value());
    CHECK_FALSE(mmod::resolve(process, modules, {L"not_loaded.dll", 0, {}}).has_value());
    g_root = nullptr;
}

TEST_CASE("a value with backup chains is where most of its chains agree") {
    auto process = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(process.modules());
    auto inner = std::make_unique<Inner>();
    auto other = std::make_unique<Inner>();
    auto outer = std::make_unique<Outer>();
    outer->inner = inner.get();
    g_root = outer.get();
    const auto exe_base = reinterpret_cast<Address>(GetModuleHandleW(nullptr));
    const PointerPath good{exe_name(), address_of(&g_root) - exe_base, {0x40, 0x18}};
    const PointerPath elsewhere{L"", address_of(&other->value), {}};  // leads somewhere else
    const PointerPath broken{L"not_loaded.dll", 0, {0x10}};
    const Address value = address_of(&inner->value);
    int agreeing = 0;

    // Two against one: the majority wins, even over the main chain.
    CHECK(mmod::resolve_agreed(process, modules, elsewhere, {good, good}, &agreeing) == value);
    CHECK(agreeing == 2);
    // A tie: the main chain's address.
    CHECK(mmod::resolve_agreed(process, modules, elsewhere, {good}) == address_of(&other->value));
    // Chains that can't be followed don't count; with none left, nothing.
    CHECK(mmod::resolve_agreed(process, modules, broken, {good}, &agreeing) == value);
    CHECK(agreeing == 1);
    CHECK_FALSE(mmod::resolve_agreed(process, modules, broken, {broken}).has_value());
    CHECK(mmod::resolve_agreed(process, modules, good, {}) == value);
    g_root = nullptr;
}

TEST_CASE("pointer scanner finds a static path and rescan keeps it after the value moves") {
    auto process = mmod::Process::open(GetCurrentProcessId());
    const mmod::ModuleMap modules(process.modules());
    auto inner = std::make_unique<Inner>();
    auto outer = std::make_unique<Outer>();
    outer->inner = inner.get();
    g_root = outer.get();

    mmod::PointerScanner scanner(process);
    mmod::PointerScanOptions options;
    options.max_depth = 3;
    options.max_offset = 0x100;
    mmod::ScanProgress progress;
    const auto stats = scanner.scan(address_of(&inner->value), options, &progress);
    INFO("pointers indexed: " << stats.pointers_indexed << ", results: " << stats.results);
    REQUIRE(stats.results >= 1);
    CHECK(progress.done == progress.total);

    const auto exe_base = reinterpret_cast<Address>(GetModuleHandleW(nullptr));
    const PointerPath expected{exe_name(), address_of(&g_root) - exe_base, {0x40, 0x18}};
    const auto& results = scanner.results();
    REQUIRE(std::find(results.begin(), results.end(), expected) != results.end());
    CHECK(mmod::resolve(process, modules, expected) == address_of(&inner->value));
    // Other chains may run through memory that changes while this process keeps working (that's
    // what Rescan is for), so only their shape is checked here.
    for (const auto& path : results) CHECK(path.offsets.size() <= 3);
    // Shortest paths come first.
    CHECK(std::is_sorted(results.begin(), results.end(), [](const auto& a, const auto& b) {
        return a.offsets.size() < b.offsets.size();
    }));

    // "Restart": the value moves to a new object, reachable through the same chain.
    auto moved = std::make_unique<Inner>();
    outer->inner = moved.get();
    const auto rescan = scanner.rescan(address_of(&moved->value));
    CHECK(rescan.results >= 1);
    const auto& kept = scanner.results();
    CHECK(std::find(kept.begin(), kept.end(), expected) != kept.end());
    g_root = nullptr;
}

TEST_CASE("a cancelled pointer scan reports it") {
    auto process = mmod::Process::open(GetCurrentProcessId());
    mmod::PointerScanner scanner(process);
    mmod::ScanProgress progress;
    progress.cancel = true;
    const auto stats = scanner.scan(0x1000, {}, &progress);
    CHECK(stats.cancelled);
    CHECK(scanner.results().empty());
}

TEST_CASE("pointer scan results save to a file and load back") {
    const auto file = std::filesystem::temp_directory_path() / "mmod-test-pointers.mmodptr";
    mmod::PointerFile data;
    data.target = 0x1F2A3B4C5D0;
    data.value_type = "double";
    data.paths = {{L"MyGame-Win64-Shipping.exe", 0x7F3E2A0, {0x1D8, 0x38, 0, 0x30, 0x338, 0x8E0, 0x9E8}},
                  {L"My Game.exe", 0x10, {-0x20, 8}},
                  {L"", 0x7FF600001000, {}}};
    std::string error;
    REQUIRE(mmod::save_pointer_file(file, data, &error));
    const auto loaded = mmod::load_pointer_file(file, &error);
    INFO(error);
    REQUIRE(loaded);
    CHECK(loaded->paths == data.paths);
    CHECK(loaded->target == data.target);
    CHECK(loaded->value_type == "double");

    // Not a pointer file, or a damaged line: a clear error, no results.
    {
        std::ofstream(file) << "hello\n";
    }
    CHECK_FALSE(mmod::load_pointer_file(file, &error));
    CHECK(error.find("isn't an MMOD pointer scan file") != std::string::npos);
    {
        std::ofstream(file) << "# MMOD pointer scan results v1\nGame.exe+10 1D8 zz\n";
    }
    CHECK_FALSE(mmod::load_pointer_file(file, &error));
    CHECK(error.find("Line 2") != std::string::npos);
    std::filesystem::remove(file);
}

// 32-bit games keep 4-byte pointers: chains follow them, and the scanner finds chains through them.
TEST_CASE("pointer chains and the pointer scanner work in 32-bit programs") {
    TestTarget target(L"", MMOD_TEST_TARGET32_PATH_W);
    const Address health = target.address("health  \\(int32\\)");
    REQUIRE(health != 0);
    auto process = mmod::Process::open(target.pid());
    CHECK(process.pointer_size() == 4);
    const mmod::ModuleMap modules(process.modules());

    mmod::PointerScanner scanner(process);
    mmod::PointerScanOptions options;
    options.max_depth = 2;
    options.max_offset = 0x100;
    const auto stats = scanner.scan(health, options);
    INFO("pointers indexed: " << stats.pointers_indexed << ", results: " << stats.results);
    REQUIRE(stats.results >= 1);
    // The practice program's player is on the heap, reached from a global pointer in the EXE.
    bool fromExe = false;
    for (const auto& path : scanner.results()) {
        CHECK(mmod::resolve(process, modules, path) == health);
        if (path.module == L"MMOD-TestTarget.exe" && path.offsets == std::vector<std::int64_t>{0}) fromExe = true;
    }
    CHECK(fromExe);
    CHECK(process.read<std::int32_t>(health) == 100);
}
// A chain's start found again by the code that uses it, after an "update" moved it (here: its
// module offset made wrong on purpose). 64-bit and 32-bit games.
TEST_CASE("a chain with a code signature finds its start again after the game changes") {
    const bool x86 = GENERATE(false, true);
    TestTarget target(L"", x86 ? MMOD_TEST_TARGET32_PATH_W : MMOD_TEST_TARGET_PATH_W);
    const Address health = target.address("health  \\(int32\\)");
    REQUIRE(health != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());

    // The practice program's global player pointer, from a pointer scan.
    mmod::PointerScanner scanner(process);
    mmod::PointerScanOptions options;
    options.max_depth = 1;
    options.max_offset = 0x10;
    scanner.scan(health, options);
    PointerPath chain;
    for (const auto& path : scanner.results()) {
        if (path.module == L"MMOD-TestTarget.exe") chain = path;
    }
    REQUIRE_FALSE(chain.module.empty());
    const Address slot = *modules.base_of(chain.module) + chain.base;

    std::string error;
    const auto signature = mmod::make_signature(process, modules, slot, &error);
    INFO(error);
    REQUIRE(signature);
    INFO(*signature);
    CHECK(signature->find("** ** ** **") != std::string::npos);
    CHECK(mmod::find_signature(process, modules, chain.module, *signature) == slot);

    // "Updated": the offset no longer leads there, the signature still does.
    PointerPath moved = chain;
    moved.base += 0x40;
    CHECK(mmod::resolve(process, modules, moved) != health);
    moved.signature = *signature;
    CHECK(mmod::resolve(process, modules, moved) == health);
    // A signature that isn't there: module+base, as before.
    PointerPath missing = chain;
    missing.signature = "DE AD BE EF ** ** ** ** | 90";
    CHECK(mmod::resolve(process, modules, missing) == health);
}