// Scanner tests. They scan the test runner's own memory, with known values in a heap object.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/scanner.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

using mmod::Address;
using mmod::Process;
using mmod::ScanOptions;
using mmod::Scanner;
using mmod::ScanRequest;
using mmod::ScanType;
using mmod::ValueType;

namespace {

#pragma pack(push, 1)
struct Target {
    std::int32_t health = 1'357'911;
    float stamina = 75.4f;
    double gold = 1234.5;
    std::int64_t xp = 9'000'000'000;
    char name[24] = "MMOD_SCANNER_TEST_NAME";
    wchar_t wide[20] = L"MMOD_WIDE_TEST";
    std::uint8_t magic[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x13, 0x37};
    std::uint8_t pad = 0;
    std::int32_t unaligned = 24'681'357;  // at an odd offset because of the packing
};
#pragma pack(pop)

Address address_of(const void* p) {
    return reinterpret_cast<Address>(p);
}

bool contains(const Scanner& scanner, const void* p) {
    const auto hits = scanner.results(10'000'000);
    return std::any_of(hits.begin(), hits.end(),
                       [&](const auto& h) { return h.address == address_of(p); });
}

// Limits a scan to the target object, so "unknown value" scans stay small and fast.
ScanOptions around(const Target& t) {
    ScanOptions options;
    options.start = address_of(&t);
    options.end = address_of(&t) + sizeof(Target);
    return options;
}

ScanRequest request(ScanType scan, std::string value = {}, std::string value2 = {}) {
    return {scan, std::move(value), std::move(value2)};
}

}  // namespace

TEST_CASE("exact int32 scan finds a value and next scans follow it") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    Scanner scanner(process);

    auto stats = scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "1357911"));
    REQUIRE(stats.matches >= 1);
    REQUIRE(stats.bytes_scanned > 0);
    REQUIRE(contains(scanner, &t->health));

    t->health -= 7;
    scanner.next_scan(request(ScanType::Decreased));
    REQUIRE(contains(scanner, &t->health));

    scanner.next_scan(request(ScanType::Exact, "1357904"));
    REQUIRE(contains(scanner, &t->health));

    t->health += 5;
    scanner.next_scan(request(ScanType::IncreasedBy, "5"));
    REQUIRE(contains(scanner, &t->health));

    t->health -= 3;
    scanner.next_scan(request(ScanType::DecreasedBy, "3"));
    REQUIRE(contains(scanner, &t->health));

    scanner.next_scan(request(ScanType::Unchanged));
    REQUIRE(contains(scanner, &t->health));

    scanner.next_scan(request(ScanType::Increased));  // it didn't increase
    REQUIRE_FALSE(contains(scanner, &t->health));
}

TEST_CASE("float exact scans use the typed decimals as tolerance") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    Scanner scanner(process);
    const auto options = around(*t);

    scanner.first_scan(ValueType::Float, request(ScanType::Exact, "75.4"), options);
    CHECK(contains(scanner, &t->stamina));
    scanner.first_scan(ValueType::Float, request(ScanType::Exact, "75"), options);
    CHECK(contains(scanner, &t->stamina));
    scanner.first_scan(ValueType::Float, request(ScanType::Exact, "76"), options);
    CHECK_FALSE(contains(scanner, &t->stamina));
    scanner.first_scan(ValueType::Double, request(ScanType::Exact, "1234.5"), options);
    CHECK(contains(scanner, &t->gold));
}

TEST_CASE("bigger, smaller and between") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    t->health = 500;
    Scanner scanner(process);
    const auto options = around(*t);

    scanner.first_scan(ValueType::Int32, request(ScanType::Between, "400", "600"), options);
    CHECK(contains(scanner, &t->health));
    scanner.first_scan(ValueType::Int32, request(ScanType::Between, "600", "400"), options);
    CHECK(contains(scanner, &t->health));  // reversed bounds are swapped
    scanner.first_scan(ValueType::Int32, request(ScanType::Bigger, "499"), options);
    CHECK(contains(scanner, &t->health));
    scanner.first_scan(ValueType::Int32, request(ScanType::Smaller, "500"), options);
    CHECK_FALSE(contains(scanner, &t->health));
}

TEST_CASE("unknown initial value, then changed and unchanged") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    Scanner scanner(process);

    auto stats = scanner.first_scan(ValueType::Int64, request(ScanType::Unknown), around(*t));
    // Every 4-aligned offset where 8 bytes fit is a candidate.
    CHECK(stats.matches == (sizeof(Target) - 8) / 4 + 1);
    CHECK(contains(scanner, &t->xp));

    t->xp += 1;
    scanner.next_scan(request(ScanType::Changed));
    CHECK(contains(scanner, &t->xp));
    CHECK_FALSE(contains(scanner, &t->health));

    scanner.next_scan(request(ScanType::Unchanged));
    CHECK(contains(scanner, &t->xp));

    const auto hits = scanner.results(100);
    const auto hit = std::find_if(hits.begin(), hits.end(),
                                  [&](const auto& h) { return h.address == address_of(&t->xp); });
    REQUIRE(hit != hits.end());
    std::int64_t previous = 0;
    std::memcpy(&previous, hit->previous.data(), sizeof(previous));
    CHECK(previous == 9'000'000'001);
}

TEST_CASE("true/false: unknown, then changed, then exact") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    Scanner scanner(process);
    CHECK_FALSE(mmod::allowed_for_type(ValueType::Bool, ScanType::Bigger));
    CHECK(mmod::allowed_for_type(ValueType::Bool, ScanType::Changed));

    scanner.first_scan(ValueType::Bool, request(ScanType::Unknown), around(*t));
    CHECK(contains(scanner, &t->pad));
    t->pad = 1;  // switched on
    scanner.next_scan(request(ScanType::Changed));
    CHECK(contains(scanner, &t->pad));
    scanner.next_scan(request(ScanType::Exact, "true"));
    CHECK(contains(scanner, &t->pad));
    scanner.next_scan(request(ScanType::Exact, "false"));
    CHECK_FALSE(contains(scanner, &t->pad));
}

TEST_CASE("unknown initial value over a big buffer narrows correctly") {
    auto process = Process::open(GetCurrentProcessId());
    // 40 MB spans several 16 MB chunks; a handful of values change.
    std::vector<std::int32_t> buffer(10'000'000, 7);
    Scanner scanner(process);
    ScanOptions options;
    options.start = address_of(buffer.data());
    options.end = address_of(buffer.data() + buffer.size());

    auto stats = scanner.first_scan(ValueType::Int32, request(ScanType::Unknown), options);
    CHECK(stats.matches == buffer.size());

    for (std::size_t i : {std::size_t{0}, std::size_t{4'194'303}, std::size_t{4'194'304},
                          std::size_t{9'999'999}}) {
        buffer[i] = 8;
    }
    stats = scanner.next_scan(request(ScanType::Increased));
    CHECK(stats.matches == 4);
    CHECK(contains(scanner, &buffer[0]));
    CHECK(contains(scanner, &buffer[4'194'303]));  // last value of the first chunk
    CHECK(contains(scanner, &buffer[4'194'304]));  // first value of the second chunk
    CHECK(contains(scanner, &buffer[9'999'999]));

    stats = scanner.next_scan(request(ScanType::Exact, "8"));
    CHECK(stats.matches == 4);
}

TEST_CASE("text, UTF-16 text and byte patterns") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    Scanner scanner(process);
    const auto options = around(*t);

    scanner.first_scan(ValueType::Text, request(ScanType::Exact, "MMOD_SCANNER_TEST_NAME"), options);
    CHECK(contains(scanner, t->name));
    scanner.first_scan(ValueType::Text16, request(ScanType::Exact, "MMOD_WIDE_TEST"), options);
    CHECK(contains(scanner, t->wide));
    scanner.first_scan(ValueType::Bytes, request(ScanType::Exact, "DE AD ?? EF 13 37"), options);
    CHECK(contains(scanner, t->magic));
    CHECK(scanner.value_size() == 6);

    t->magic[2] = 0x00;  // still matches because of the wildcard
    scanner.next_scan(request(ScanType::Exact, "DEAD??EF1337"));
    CHECK(contains(scanner, t->magic));

    scanner.next_scan(request(ScanType::Unchanged));
    CHECK(contains(scanner, t->magic));
    t->magic[2] = 0x11;
    scanner.next_scan(request(ScanType::Changed));
    CHECK(contains(scanner, t->magic));
}

TEST_CASE("fast scan skips unaligned values; a full scan finds them") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    REQUIRE(address_of(&t->unaligned) % 4 != 0);
    Scanner scanner(process);
    auto options = around(*t);

    scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "24681357"), options);
    CHECK_FALSE(contains(scanner, &t->unaligned));
    options.aligned = false;
    scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "24681357"), options);
    CHECK(contains(scanner, &t->unaligned));
}

TEST_CASE("results page through in address order") {
    auto process = Process::open(GetCurrentProcessId());
    std::vector<std::int32_t> buffer(1000, 42);
    Scanner scanner(process);
    ScanOptions options;
    options.start = address_of(buffer.data());
    options.end = address_of(buffer.data() + buffer.size());
    scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "42"), options);
    REQUIRE(scanner.count() == 1000);

    const auto first = scanner.results(10);
    const auto later = scanner.results(10, 990);
    REQUIRE(first.size() == 10);
    REQUIRE(later.size() == 10);
    CHECK(first.front().address == address_of(&buffer[0]));
    CHECK(later.back().address == address_of(&buffer[999]));
    CHECK(scanner.results(10, 1000).empty());
}

TEST_CASE("bad input is rejected with a message") {
    auto process = Process::open(GetCurrentProcessId());
    Scanner scanner(process);
    CHECK_THROWS_AS(scanner.next_scan(request(ScanType::Changed)), std::invalid_argument);
    CHECK_THROWS_AS(scanner.first_scan(ValueType::Int32, request(ScanType::Exact)), std::invalid_argument);
    CHECK_THROWS_AS(scanner.first_scan(ValueType::Int32, request(ScanType::Increased)),
                    std::invalid_argument);
    CHECK_THROWS_AS(scanner.first_scan(ValueType::Text, request(ScanType::Unknown)),
                    std::invalid_argument);
    CHECK_THROWS_AS(scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "ten")),
                    std::invalid_argument);
    CHECK_FALSE(scanner.has_results());
}

TEST_CASE("a cancelled first scan leaves no results; a cancelled next scan keeps them") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    Scanner scanner(process);
    mmod::ScanProgress progress;

    progress.cancel = true;
    auto stats = scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "1357911"), {}, &progress);
    CHECK(stats.cancelled);
    CHECK_FALSE(scanner.has_results());

    progress.cancel = false;
    scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "1357911"), around(*t), &progress);
    const auto before = scanner.count();
    REQUIRE(before >= 1);
    CHECK(progress.done == progress.total);

    progress.cancel = true;
    stats = scanner.next_scan(request(ScanType::Exact, "0"), &progress);
    CHECK(stats.cancelled);
    CHECK(scanner.count() == before);
}

// Not run by default. Run: mmod_core_tests "[benchmark]"
TEST_CASE("scan speed over 1 GB", "[.][benchmark]") {
    auto process = Process::open(GetCurrentProcessId());
    std::vector<std::int32_t> buffer(256'000'000, 1);  // 1 GB
    buffer[123'456'789] = 987'654'321;
    Scanner scanner(process);
    ScanOptions options;
    options.start = address_of(buffer.data());
    options.end = address_of(buffer.data() + buffer.size());

    const auto exact = scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "987654321"), options);
    WARN("exact int32 first scan: " << exact.bytes_scanned / 1e9 / exact.seconds << " GB/s, "
                                    << exact.seconds << " s, " << exact.matches << " matches");
    CHECK(contains(scanner, &buffer[123'456'789]));

    const auto unknown = scanner.first_scan(ValueType::Int32, request(ScanType::Unknown), options);
    WARN("unknown first scan: " << unknown.bytes_scanned / 1e9 / unknown.seconds << " GB/s");
    buffer[5] = 2;
    const auto next = scanner.next_scan(request(ScanType::Changed));
    WARN("changed next scan over 1 GB: " << next.bytes_scanned / 1e9 / next.seconds << " GB/s, "
                                         << next.matches << " matches");
    CHECK(next.matches == 1);
}

TEST_CASE("group scan finds values that sit near each other") {
    auto process = Process::open(GetCurrentProcessId());
    auto t = std::make_unique<Target>();
    // A decoy: the same health on its own, with no stamina nearby.
    auto decoy = std::make_unique<std::array<std::int32_t, 512>>();
    decoy->fill(0);
    (*decoy)[256] = t->health;
    Scanner scanner(process);

    // Health, stamina and gold, in any order, within 64 bytes: only the target matches.
    ScanOptions options;
    options.aligned = false;  // the packed struct has unaligned fields
    auto stats = scanner.group_scan("4:1357911 f:75.4 d:1234.5", 64, options);
    CHECK(contains(scanner, &t->health));
    CHECK_FALSE(contains(scanner, &(*decoy)[256]));
    CHECK(scanner.value_type() == ValueType::Int32);
    CHECK(stats.matches >= 1);
    CHECK(scanner.group_scan("d:1234.5 4:1357911", 64, options).matches >= 1);  // order doesn't matter
    CHECK(contains(scanner, &t->gold));

    // Too far apart for an 8-byte window: health and xp are 16 bytes apart.
    scanner.group_scan("4:1357911 8:9000000000", 8, options);
    CHECK_FALSE(contains(scanner, &t->health));
    scanner.group_scan("4:1357911 8:9000000000", 16, options);
    CHECK(contains(scanner, &t->health));

    // Next scans follow the first value.
    t->health = 1'357'000;
    scanner.next_scan(request(ScanType::Decreased));
    CHECK(contains(scanner, &t->health));

    CHECK_THROWS_AS(scanner.group_scan("4:100", 64), std::invalid_argument);
    CHECK_THROWS_AS(scanner.group_scan("x:1 4:2", 64), std::invalid_argument);
    CHECK_THROWS_AS(scanner.group_scan("4:1 4:2", 1'000'000), std::invalid_argument);
}

// Memory given back between scans (a heap shrinking): only the values on the pages that went are
// lost, not every result read with them in one block.
TEST_CASE("next scans keep values next to memory that was given back") {
    auto process = Process::open(GetCurrentProcessId());
    constexpr std::size_t kPage = 4096;
    auto* base = static_cast<std::byte*>(VirtualAlloc(nullptr, 3 * kPage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    REQUIRE(base != nullptr);
    auto* first = reinterpret_cast<std::int32_t*>(base + 16);
    auto* middle = reinterpret_cast<std::int32_t*>(base + kPage + 16);
    auto* last = reinterpret_cast<std::int32_t*>(base + 2 * kPage + 16);
    *first = *middle = *last = 864'213'579;
    ScanOptions options;
    options.start = address_of(base);
    options.end = address_of(base) + 3 * kPage;
    Scanner scanner(process);
    scanner.first_scan(ValueType::Int32, request(ScanType::Exact, "864213579"), options);
    REQUIRE(contains(scanner, first));
    REQUIRE(contains(scanner, middle));
    REQUIRE(contains(scanner, last));

    REQUIRE(VirtualFree(base + kPage, kPage, MEM_DECOMMIT));
    *first -= 1;
    *last -= 1;
    scanner.next_scan(request(ScanType::Decreased));
    CHECK(contains(scanner, first));
    CHECK(contains(scanner, last));
    CHECK_FALSE(contains(scanner, middle));
    VirtualFree(base, 0, MEM_RELEASE);
}
