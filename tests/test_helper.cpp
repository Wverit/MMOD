// The anti-cheat check, MMOD-Helper.dll (loaded into MMOD-TestTarget.exe, pinged, unloaded) and
// the practice program's clocks.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <mmod/core/helper.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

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
        const auto pong = helper->ping(&error);
        REQUIRE(pong);
        CHECK(*pong == "pong 1 " + std::to_string(target.pid()));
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
