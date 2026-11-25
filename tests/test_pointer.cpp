// Pointer paths and the pointer scanner, tested on a pointer chain inside the test runner itself.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/pointer.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <memory>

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
