// Tests for mmod::Process. They attach to the test runner itself, so they need no other program.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/process.hpp>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>
#include <system_error>

using mmod::Address;
using mmod::Process;

namespace {

std::wstring lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

Process open_self() {
    return Process::open(GetCurrentProcessId());
}

}  // namespace

TEST_CASE("list_processes includes this process") {
    const auto processes = mmod::list_processes();
    const auto self = GetCurrentProcessId();
    REQUIRE(std::any_of(processes.begin(), processes.end(),
                        [&](const auto& p) { return p.pid == self && !p.name.empty(); }));
}

TEST_CASE("open throws for a process that doesn't exist") {
    REQUIRE_THROWS_AS(Process::open(0xFFFFFFF0u), std::system_error);
}

TEST_CASE("an opened process reports its name and is running") {
    const auto p = open_self();
    REQUIRE(p.is_open());
    REQUIRE(p.is_running());
    REQUIRE(p.pid() == GetCurrentProcessId());
    REQUIRE(lower(p.name()).find(L"mmod_core_tests") != std::wstring::npos);
}

TEST_CASE("read and write values") {
    auto p = open_self();
    volatile std::int32_t health = 100;  // volatile: we change it from "outside"
    volatile double gold = 1234.5;
    const auto health_at = reinterpret_cast<Address>(&health);
    const auto gold_at = reinterpret_cast<Address>(&gold);

    REQUIRE(p.read<std::int32_t>(health_at) == 100);
    REQUIRE(p.read<double>(gold_at) == 1234.5);

    REQUIRE(p.write<std::int32_t>(health_at, 999));
    REQUIRE(p.write<double>(gold_at, 1.0e6));
    REQUIRE(health == 999);
    REQUIRE(gold == 1.0e6);
}

TEST_CASE("unreadable addresses fail cleanly") {
    auto p = open_self();
    REQUIRE_FALSE(p.read<std::int32_t>(0).has_value());
    REQUIRE_FALSE(p.write<std::int32_t>(0, 1));
}

TEST_CASE("writing to a read-only page works and keeps it read-only") {
    auto p = open_self();
    auto* page = static_cast<std::int32_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    REQUIRE(page != nullptr);
    *page = 1;
    DWORD old = 0;
    REQUIRE(VirtualProtect(page, 4096, PAGE_READONLY, &old));

    REQUIRE(p.write<std::int32_t>(reinterpret_cast<Address>(page), 42));
    REQUIRE(*page == 42);

    MEMORY_BASIC_INFORMATION info{};
    REQUIRE(VirtualQuery(page, &info, sizeof(info)) == sizeof(info));
    REQUIRE(info.Protect == PAGE_READONLY);
    VirtualFree(page, 0, MEM_RELEASE);
}

TEST_CASE("regions include the stack, readable and writable") {
    const auto p = open_self();
    int local = 0;
    const auto at = reinterpret_cast<Address>(&local);
    const auto regions = p.regions();
    REQUIRE_FALSE(regions.empty());
    REQUIRE(std::is_sorted(regions.begin(), regions.end(),
                           [](const auto& a, const auto& b) { return a.base < b.base; }));
    const auto hit = std::find_if(regions.begin(), regions.end(), [&](const auto& r) {
        return at >= r.base && at < r.base + r.size;
    });
    REQUIRE(hit != regions.end());
    REQUIRE(hit->readable());
    REQUIRE(hit->writable());
    REQUIRE_FALSE(hit->executable());
}

TEST_CASE("modules list the executable first and include kernel32") {
    const auto p = open_self();
    const auto modules = p.modules();
    REQUIRE(modules.size() > 2);
    REQUIRE(lower(modules.front().name).find(L"mmod_core_tests") != std::wstring::npos);
    REQUIRE(std::any_of(modules.begin(), modules.end(),
                        [](const auto& m) { return lower(m.name) == L"kernel32.dll"; }));
    for (const auto& m : modules) {
        REQUIRE(m.base != 0);
        REQUIRE(m.size > 0);
    }
}

namespace {
std::int32_t g_static_value = 77;  // lives in this executable's data section
}

TEST_CASE("ModuleMap finds the module of an address and a module's base") {
    const auto p = open_self();
    const mmod::ModuleMap map(p.modules());
    REQUIRE_FALSE(map.empty());

    const auto* exe = map.find(reinterpret_cast<Address>(&g_static_value));
    REQUIRE(exe != nullptr);
    REQUIRE(lower(exe->name).find(L"mmod_core_tests") != std::wstring::npos);
    REQUIRE(map.base_of(exe->name) == exe->base);

    const auto kernel32 = map.base_of(L"KERNEL32.dll");  // case doesn't matter
    REQUIRE(kernel32.has_value());
    REQUIRE(*kernel32 == reinterpret_cast<Address>(GetModuleHandleW(L"kernel32.dll")));

    int on_stack = 0;
    REQUIRE(map.find(reinterpret_cast<Address>(&on_stack)) == nullptr);
    REQUIRE(map.find(0) == nullptr);
    REQUIRE_FALSE(map.base_of(L"not_loaded.dll").has_value());
}

TEST_CASE("a moved-from process is closed") {
    auto a = open_self();
    Process b = std::move(a);
    REQUIRE_FALSE(a.is_open());  // NOLINT(bugprone-use-after-move): checking the moved-from state
    REQUIRE(b.is_open());
    REQUIRE(b.read<std::int32_t>(0) == std::nullopt);
}
