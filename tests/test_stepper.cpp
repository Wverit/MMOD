// Stepping through the practice program's code: a breakpoint on the code that drains hunger
// pauses the game; steps go one instruction at a time (over calls too); run goes round to the
// breakpoint again; stopping leaves the game running.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/disasm.hpp>
#include <mmod/core/stepper.hpp>

#include <chrono>
#include <filesystem>
#include <set>
#include <thread>

#include "test_target_process.hpp"

using namespace std::chrono_literals;
using mmod::Address;

namespace {

// Waits for the stepper to stop for the `n`th time.
bool waitForPause(const mmod::CodeStepper& stepper, std::uint64_t n, std::chrono::milliseconds timeout = 5000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto s = stepper.state();
        if (s.paused && s.pauses >= n) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

void stepping(const std::wstring& exe) {
    TestTarget target(L"", exe);
    const Address code = target.address("hunger", true);
    const Address hunger = target.address("hunger");
    REQUIRE(code != 0);
    auto process = mmod::Process::open(target.pid());
    std::string error;
    auto stepper = mmod::CodeStepper::start(target.pid(), code, &error);
    INFO(error);
    REQUIRE(stepper);

    REQUIRE(waitForPause(*stepper, 1));
    auto s = stepper->state();
    CHECK(s.why == "breakpoint");
    CHECK(s.ip == code);
    CHECK(s.registers.rip == code);

    // Paused: the game doesn't drain hunger.
    const auto before = process.read<std::int32_t>(hunger);
    std::this_thread::sleep_for(200ms);
    CHECK(process.read<std::int32_t>(hunger) == before);

    // One instruction at a time.
    const auto first = mmod::disassemble(process, code, 1);
    REQUIRE(first.size() == 1);
    stepper->step_into();
    REQUIRE(waitForPause(*stepper, 2));
    s = stepper->state();
    CHECK(s.why == "step");
    if (!first.front().is_branch) CHECK(s.ip == code + first.front().length);

    // Step until a call comes up (the program's loop sleeps between drains), then over it.
    std::uint64_t pauses = 2;
    bool overCall = false;
    for (int i = 0; i < 200 && !overCall; ++i) {
        s = stepper->state();
        const auto here = mmod::disassemble(process, s.ip, 1);
        REQUIRE(here.size() == 1);
        if (here.front().text.rfind("call", 0) == 0) {
            stepper->step_over();
            REQUIRE(waitForPause(*stepper, ++pauses));
            const auto after = stepper->state();
            // Over: the next instruction in this function, or the breakpoint (if the call reached it).
            CHECK((after.ip == s.ip + here.front().length || after.ip == code));
            overCall = true;
        } else {
            stepper->step_into();
            REQUIRE(waitForPause(*stepper, ++pauses));
        }
    }
    CHECK(overCall);

    // Run: round the loop to the breakpoint again.
    stepper->run();
    REQUIRE(waitForPause(*stepper, ++pauses));
    CHECK(stepper->state().ip == code);

    // Moving the breakpoint away from code that runs: running doesn't stop again.
    stepper->set_breakpoint(code + 0x100000);
    stepper->run();
    std::this_thread::sleep_for(300ms);
    CHECK_FALSE(stepper->state().paused);
    const auto draining = process.read<std::int32_t>(hunger);
    std::this_thread::sleep_for(200ms);
    CHECK(process.read<std::int32_t>(hunger) != draining);  // the game is running again
    stepper->set_breakpoint(code);
    REQUIRE(waitForPause(*stepper, ++pauses));

    // Stopping while paused lets the game carry on.
    stepper->stop();
    CHECK_FALSE(stepper->running());
    std::this_thread::sleep_for(300ms);
    CHECK(target.running());
    const auto later = process.read<std::int32_t>(hunger);
    std::this_thread::sleep_for(200ms);
    CHECK(process.read<std::int32_t>(hunger) != later);

    // And it can be debugged again.
    auto again = mmod::CodeStepper::start(target.pid(), code, &error);
    REQUIRE(again);
    CHECK(waitForPause(*again, 1));
    again.reset();
    std::this_thread::sleep_for(200ms);
    CHECK(target.running());
}

}  // namespace

TEST_CASE("stepping through a game's code") {
    stepping(MMOD_TEST_TARGET_PATH_W);
}

TEST_CASE("stepping through a 32-bit game's code") {
    const std::wstring exe32 = MMOD_TEST_TARGET32_PATH_W;
    if (!std::filesystem::exists(exe32)) SKIP("the 32-bit practice program isn't built");
    stepping(exe32);
}

TEST_CASE("stepping while other threads reach the breakpoint doesn't hurt the game") {
    // Four threads run the drain code: while one steps, others stop at the breakpoint first, and
    // the step finishes later. Every step must end in a stop, never be handed to the game.
    TestTarget target(L"--threads");
    const Address code = target.address("hunger", true);
    std::string error;
    auto stepper = mmod::CodeStepper::start(target.pid(), code, &error);
    INFO(error);
    REQUIRE(stepper);
    std::uint64_t pauses = 1;
    REQUIRE(waitForPause(*stepper, pauses));
    std::set<std::uint32_t> threads;
    for (int i = 0; i < 60; ++i) {
        threads.insert(stepper->state().thread);
        if (i % 3 == 2) {
            stepper->run();
        } else if (i % 3 == 1) {
            stepper->step_over();
        } else {
            stepper->step_into();
        }
        REQUIRE(waitForPause(*stepper, ++pauses));
        REQUIRE(target.running());
    }
    CHECK(threads.size() >= 2);
    stepper->stop();
    std::this_thread::sleep_for(300ms);
    CHECK(target.running());
}
