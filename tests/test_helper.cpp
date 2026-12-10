// The anti-cheat check, MMOD-Helper.dll (loaded into MMOD-TestTarget.exe, pinged, unloaded) and
// the practice program's clocks.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/helper.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <vector>

#include "test_target_process.hpp"

using Catch::Matchers::ContainsSubstring;
using mmod::Address;

namespace {

mmod::ModuleMap withModule(const mmod::ModuleMap& real, const wchar_t* name) {
    auto list = real.modules();
    list.push_back({name, std::wstring(L"C:\\Game\\") + name, 0x7FF000000000, 0x10000});
    return mmod::ModuleMap(list);
}

}  // namespace

TEST_CASE("anti-cheat is recognised by its modules and its files") {
    const mmod::ModuleMap none({{L"Game.exe", L"C:\\Game\\Game.exe", 0x140000000, 0x1000000}});
    CHECK(mmod::detect_anti_cheat_modules(none).empty());
    CHECK(mmod::describe_anti_cheat({}) == "None found.");

    const auto eac = mmod::detect_anti_cheat_modules(withModule(none, L"EasyAntiCheat_x64.dll"));
    REQUIRE(eac.size() == 1);
    CHECK(eac[0].name == "Easy Anti-Cheat");
    CHECK(eac[0].running);
    CHECK(mmod::anti_cheat_running(eac));
    CHECK_THAT(mmod::describe_anti_cheat(eac), ContainsSubstring("won't load"));
    const auto be = mmod::detect_anti_cheat_modules(withModule(none, L"BEClient_x64.dll"));
    REQUIRE(be.size() == 1);
    CHECK(be[0].name == "BattlEye");

    // Files: an Unreal-style folder with EasyAntiCheat at the top, the EXE three levels down.
    const auto root = std::filesystem::temp_directory_path() / ("mmod-ac-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(root / "EasyAntiCheat");
    std::filesystem::create_directories(root / "Game" / "Binaries" / "Win64");
    const auto exe = root / "Game" / "Binaries" / "Win64" / "Game-Win64-Shipping.exe";
    std::ofstream(exe) << "x";
    const auto files = mmod::detect_anti_cheat_files(exe);
    REQUIRE(files.size() == 1);
    CHECK(files[0].name == "Easy Anti-Cheat");
    CHECK_FALSE(files[0].running);
    CHECK_FALSE(mmod::anti_cheat_running(files));
    CHECK_THAT(mmod::describe_anti_cheat(files), ContainsSubstring("isn't running"));
    std::filesystem::remove_all(root);
    CHECK(mmod::detect_anti_cheat_files(exe).empty());
}

TEST_CASE("the helper loads into a game, answers, and unloads cleanly") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    REQUIRE(hunger != 0);
    auto process = mmod::Process::open(target.pid());
    const std::filesystem::path dll = MMOD_HELPER_PATH_W;
    CHECK(mmod::detect_anti_cheat(process, mmod::ModuleMap(process.modules())).empty());
    CHECK_FALSE(mmod::helper_loaded(process));

    std::string error;
    {
        auto helper = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), dll, &error);
        INFO(error);
        REQUIRE(helper);
        CHECK(mmod::helper_loaded(process));
        // The game loaded a copy: MMOD's own DLL stays free to be rebuilt or updated.
        // (Other tests running at the same time may be copying it this moment: try a few times.)
        HANDLE file = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 20 && file == INVALID_HANDLE_VALUE; ++attempt) {
            file = CreateFileW(dll.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (file == INVALID_HANDLE_VALUE) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CHECK(file != INVALID_HANDLE_VALUE);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        const auto pong = helper->ping(&error);
        REQUIRE(pong);
        CHECK(*pong == "pong " + std::to_string(mmod::kHelperProtocol) + " " + std::to_string(target.pid()));
        const auto unknown = helper->request("make coffee", &error);
        REQUIRE(unknown);
        CHECK_THAT(*unknown, ContainsSubstring("unknown command"));
    }
    // Closing the connection leaves it loaded; loading again connects to it.
    CHECK(mmod::helper_loaded(process));
    auto again = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), dll, &error);
    INFO(error);
    REQUIRE(again);
    REQUIRE(again->ping(&error));
    INFO(error);
    REQUIRE(again->unload(process, &error));
    CHECK_FALSE(mmod::helper_loaded(process));

    // The game carried on throughout.
    CHECK(target.running());
    const auto a = process.read<std::int32_t>(hunger).value_or(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(process.read<std::int32_t>(hunger).value_or(0) < a);

    // And it can be loaded again after unloading.
    auto third = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), dll, &error);
    INFO(error);
    REQUIRE(third);
    CHECK(third->unload(process, &error));
    CHECK_FALSE(mmod::helper_loaded(process));
}

TEST_CASE("the helper loaded from several connections at once still unloads") {
    // Each load checks whether the helper is in the game before loading it: two at once must not
    // both load it (Windows would then count it loaded twice, and it would stay after unloading).
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const std::filesystem::path dll = MMOD_HELPER_PATH_W;
    for (int round = 0; round < 3; ++round) {
        std::array<std::unique_ptr<mmod::HelperConnection>, 6> helpers;
        std::array<std::string, 6> errors;
        std::vector<std::thread> threads;
        for (std::size_t i = 0; i < helpers.size(); ++i) {
            threads.emplace_back([&, i] {
                helpers[i] = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), dll, &errors[i]);
            });
        }
        for (auto& t : threads) t.join();
        for (std::size_t i = 0; i < helpers.size(); ++i) {
            INFO("connection " << i << ": " << errors[i]);
            REQUIRE(helpers[i]);
        }
        std::string error;
        INFO("round " << round);
        CHECK(helpers[0]->unload(process, &error));
        INFO(error);
        CHECK_FALSE(mmod::helper_loaded(process));
    }
    CHECK(target.running());
}

TEST_CASE("the helper isn't loaded where anti-cheat runs, or without its DLL") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap real(process.modules());
    std::string error;
    CHECK_FALSE(mmod::HelperConnection::load(process, withModule(real, L"EasyAntiCheat_x64.dll"), MMOD_HELPER_PATH_W, &error));
    CHECK_THAT(error, ContainsSubstring("Easy Anti-Cheat"));
    CHECK_THAT(error, ContainsSubstring("single-player"));
    CHECK_FALSE(mmod::helper_loaded(process));

    CHECK_FALSE(mmod::HelperConnection::load(process, real, L"C:\\nowhere\\MMOD-Helper.dll", &error));
    CHECK_THAT(error, ContainsSubstring("missing"));
    CHECK_FALSE(mmod::HelperConnection::connect(target.pid(), &error));
}

TEST_CASE("the speedhack speeds up and slows down the game's clocks, smoothly, and comes out cleanly") {
    TestTarget target;
    const Address clocks = target.address("clocks");
    const Address hunger = target.address("hunger");
    REQUIRE(clocks != 0);
    auto process = mmod::Process::open(target.pid());
    auto read = [&] {
        std::array<double, 4> v{};
        process.read(clocks, v.data(), sizeof(v));
        return v;
    };
    // The functions in the game before: put back exactly when the helper leaves.
    auto* qpc = reinterpret_cast<std::uint8_t*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlQueryPerformanceCounter"));
    std::array<std::uint8_t, 12> original{};
    process.read(reinterpret_cast<Address>(qpc), original.data(), original.size());

    std::string error;
    auto helper = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(helper);
    auto status = helper->clock_speed(&error);
    REQUIRE(status);
    CHECK_FALSE(status->hooked);  // nothing is hooked until a speed is set

    // Measures each clock's speed over `ms`, checking it never goes backwards meanwhile.
    auto measure = [&](int ms) {
        const auto start = std::chrono::steady_clock::now();
        const auto first = read();
        auto last = first;
        bool backwards = false;
        while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(ms)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            const auto now = read();
            for (int i = 0; i < 4; ++i) backwards = backwards || now[i] < last[i];
            last = now;
        }
        const double real = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK_FALSE(backwards);
        std::array<double, 4> rate{};
        for (int i = 0; i < 4; ++i) rate[i] = (last[i] - first[i]) / real;
        return rate;
    };
    auto about = [](double value, double expected) { return value > expected * 0.8 && value < expected * 1.2; };

    REQUIRE(helper->set_clock_speed(2.0, &error));
    status = helper->clock_speed(&error);
    REQUIRE(status);
    CHECK(status->hooked);
    CHECK(status->speed == 2.0);
    CHECK_THAT(status->functions, ContainsSubstring("QueryPerformanceCounter") && ContainsSubstring("GetTickCount64") &&
                                      ContainsSubstring("timeGetTime"));
    CHECK(status->skipped.empty());
    auto rate = measure(800);
    CHECK(about(rate[0], 2.0));  // QueryPerformanceCounter
    CHECK(about(rate[1], 2.0));  // GetTickCount64
    CHECK(about(rate[2], 2.0));  // timeGetTime
    // The wall clock (GetSystemTimePreciseAsFileTime) isn't hooked, but on some Windows versions
    // (Windows Server 2022, so probably Windows 10) it's built on the performance counter and
    // follows the game's speed; on Windows 11 it stays at real time.
    CHECK((about(rate[3], 1.0) || about(rate[3], 2.0)));
    CHECK(helper->clock_speed()->ahead_ms > 300);

    REQUIRE(helper->set_clock_speed(0.5, &error));
    rate = measure(800);
    CHECK(about(rate[0], 0.5));
    CHECK(about(rate[1], 0.5));
    CHECK(about(rate[2], 0.5));
    CHECK((about(rate[3], 1.0) || about(rate[3], 0.5)));

    // Out-of-range speeds are clamped; 1 is normal again (the clocks stay where they got to).
    REQUIRE(helper->set_clock_speed(500, &error));
    CHECK(helper->clock_speed()->speed == mmod::kMaxClockSpeed);
    REQUIRE(helper->set_clock_speed(0.25, &error));
    rate = measure(1600);  // fall behind real time, so leaving can only jump the clocks forward
    REQUIRE(helper->set_clock_speed(1.0, &error));
    rate = measure(500);
    CHECK(about(rate[0], 1.0));
    CHECK(helper->clock_speed()->ahead_ms < 0);

    // Leaving: the functions are exactly as they were, and the game carries on.
    REQUIRE(helper->unload(process, &error));
    CHECK_FALSE(mmod::helper_loaded(process));
    std::array<std::uint8_t, 12> after{};
    process.read(reinterpret_cast<Address>(qpc), after.data(), after.size());
    CHECK(after == original);
    CHECK(target.running());
    rate = measure(400);
    CHECK(about(rate[0], 1.0));
    const auto h = process.read<std::int32_t>(hunger).value_or(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK(process.read<std::int32_t>(hunger).value_or(0) < h);
}

TEST_CASE("the practice program's clocks keep pace with real time") {
    TestTarget target;
    const Address clocks = target.address("clocks");
    REQUIRE(clocks != 0);
    auto process = mmod::Process::open(target.pid());
    auto read = [&] {
        std::array<double, 4> v{};
        process.read(clocks, v.data(), sizeof(v));
        return v;
    };
    const auto before = read();
    const auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const auto after = read();
    const double real = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    for (int i = 0; i < 4; ++i) {
        INFO("clock " << i);
        const double passed = after[i] - before[i];
        CHECK(passed > real * 0.7);
        CHECK(passed < real * 1.3);
    }
}

TEST_CASE("32-bit games get the 32-bit helper: it answers, runs the speedhack and leaves cleanly") {
    TestTarget target(L"", MMOD_TEST_TARGET32_PATH_W);
    const Address clocks = target.address("clocks");
    REQUIRE(clocks != 0);
    auto process = mmod::Process::open(target.pid());
    REQUIRE(process.pointer_size() == 4);
    CHECK(mmod::helper32_path(L"C:\\MMOD\\MMOD-Helper.dll") == std::filesystem::path(L"C:\\MMOD\\x86\\MMOD-Helper32.dll"));

    std::string error;
    auto helper = mmod::HelperConnection::load(process, mmod::ModuleMap(process.modules()), MMOD_HELPER_PATH_W, &error);
    INFO(error);
    REQUIRE(helper);
    CHECK(mmod::helper_loaded(process));
    const auto pong = helper->ping(&error);
    REQUIRE(pong);
    CHECK(*pong == "pong " + std::to_string(mmod::kHelperProtocol) + " " + std::to_string(target.pid()));

    // The speedhack: QueryPerformanceCounter time runs twice as fast.
    auto counter = [&] { return process.read<double>(clocks).value_or(0); };
    REQUIRE(helper->set_clock_speed(2.0, &error));
    const auto status = helper->clock_speed(&error);
    REQUIRE(status);
    CHECK(status->hooked);
    CHECK_THAT(status->functions, ContainsSubstring("QueryPerformanceCounter"));
    const double before = counter();
    const auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    const double rate = (counter() - before) / std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(rate > 1.6);
    CHECK(rate < 2.4);
    REQUIRE(helper->set_clock_speed(1.0, &error));

    REQUIRE(helper->unload(process, &error));
    CHECK_FALSE(mmod::helper_loaded(process));
    CHECK(target.running());
}