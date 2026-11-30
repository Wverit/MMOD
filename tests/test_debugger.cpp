// Disassembly and "what writes / accesses this address", against MMOD-TestTarget.exe, whose hunger
// value is decremented by drain_hunger() 50 times a second.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/debugger.hpp>
#include <mmod/core/disasm.hpp>
#include <mmod/core/unreal.hpp>

#include <chrono>
#include <memory>
#include <filesystem>
#include <cstdint>
#include <string>
#include <thread>

#include "test_target_process.hpp"

using mmod::Address;
using namespace std::chrono_literals;

TEST_CASE("decode turns bytes into instructions with absolute targets") {
    const std::uint8_t mov[] = {0x89, 0x81, 0xE8, 0x09, 0x00, 0x00};  // mov [rcx+0x9E8], eax
    auto a = mmod::decode(mov, 0x140001000);
    REQUIRE(a);
    CHECK(a->length == 6);
    CHECK(a->text == "mov dword ptr [rcx+0x9E8], eax");
    CHECK(a->writes_memory);
    CHECK_FALSE(a->reads_memory);
    CHECK_FALSE(a->is_branch);

    const std::uint8_t call[] = {0xE8, 0x10, 0x00, 0x00, 0x00};  // call +0x10
    auto b = mmod::decode(call, 0x140001000);
    REQUIRE(b);
    CHECK(b->is_branch);
    CHECK(b->target == Address{0x140001015});

    const std::uint8_t lea[] = {0x48, 0x8D, 0x05, 0x00, 0x01, 0x00, 0x00};  // lea rax, [rip+0x100]
    auto c = mmod::decode(lea, 0x140001000);
    REQUIRE(c);
    INFO(c->text);
    CHECK(c->text.find("0x140001107") != std::string::npos);  // RIP-relative shown as an absolute address

    const std::uint8_t ret[] = {0xC3};
    CHECK(mmod::decode(ret, 0)->is_branch);
    const std::uint8_t bad[] = {0x0F, 0xFF};
    CHECK_FALSE(mmod::decode(bad, 0).has_value());
}

TEST_CASE("disassemble and instruction_before agree in a running program") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const Address code = target.address("hunger", true);
    REQUIRE(code != 0);

    const auto instructions = mmod::disassemble(process, code, 20);
    REQUIRE(instructions.size() >= 5);
    for (std::size_t i = 1; i < instructions.size(); ++i) {
        CHECK(instructions[i].address == instructions[i - 1].address + instructions[i - 1].length);
        CHECK_FALSE(instructions[i].text.empty());
    }
    const auto before = mmod::instruction_before(process, instructions[4].address);
    REQUIRE(before);
    CHECK(before->address == instructions[3].address);
}

TEST_CASE("watching writes finds the instruction that drains hunger") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    REQUIRE(hunger != 0);

    std::string error;
    auto watcher = mmod::AccessWatcher::start(target.pid(), hunger, 4, mmod::WatchKind::Writes, &error);
    INFO(error);
    REQUIRE(watcher);
    CHECK(watcher->running());
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (watcher->total() < 5 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
    REQUIRE(watcher->total() >= 5);

    const auto hits = watcher->hits();
    REQUIRE(hits.size() == 1);  // one instruction writes it
    CHECK(hits[0].count >= 5);
    CHECK(hits[0].text.find("dword ptr") != std::string::npos);
    INFO(hits[0].text);

    // The writing instruction really writes memory, and decodes the same way on its own.
    auto process = mmod::Process::open(target.pid());
    const auto again = mmod::disassemble(process, hits[0].instruction, 1);
    REQUIRE(again.size() == 1);
    CHECK(again[0].writes_memory);

    // It knows who called the writing function: the hunger thread, right after a call instruction,
    // every time from the same place.
    const mmod::ModuleMap modules(process.modules());
    REQUIRE_FALSE(hits[0].callers.empty());
    CHECK(hits[0].callers.size() == 1);
    CHECK(hits[0].callers[0].second == hits[0].count);
    const Address caller = hits[0].callers[0].first;
    REQUIRE(modules.find(caller));
    CHECK(modules.find(caller)->name == L"MMOD-TestTarget.exe");
    const auto call = mmod::instruction_before(process, caller);
    REQUIRE(call);
    CHECK(call->text.rfind("call", 0) == 0);
    REQUIRE_FALSE(hits[0].stack.empty());
    CHECK(hits[0].stack.front() == caller);

    // Stopping detaches cleanly: the game keeps running and hunger keeps draining.
    watcher->stop();
    CHECK_FALSE(watcher->running());
    const auto before = process.read<std::int32_t>(hunger).value_or(0);
    std::this_thread::sleep_for(200ms);
    CHECK(target.running());
    CHECK(process.read<std::int32_t>(hunger).value_or(0) < before);
}

TEST_CASE("watching accesses also sees reads; watching code sees it run") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    const Address code = target.address("hunger", true);
    std::string error;

    {
        auto watcher = mmod::AccessWatcher::start(target.pid(), hunger, 4, mmod::WatchKind::Accesses, &error);
        INFO(error);
        REQUIRE(watcher);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (watcher->hits().size() < 2 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
        CHECK(watcher->hits().size() >= 2);  // the read and the write of "hunger = hunger - 1"
    }  // destroying the watcher stops it

    auto watcher = mmod::AccessWatcher::start(target.pid(), code, 1, mmod::WatchKind::Executes, &error);
    INFO(error);
    REQUIRE(watcher);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (watcher->total() < 3 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
    REQUIRE(watcher->total() >= 3);
    REQUIRE(watcher->hits().size() == 1);
    CHECK(watcher->hits()[0].instruction == code);
    CHECK(watcher->hits()[0].registers.rip == code);
    watcher->stop();
    std::this_thread::sleep_for(100ms);
    CHECK(target.running());
}

TEST_CASE("watching code on its own") {
    TestTarget target;
    const Address code = target.address("hunger", true);
    std::string error;
    auto watcher = mmod::AccessWatcher::start(target.pid(), code, 1, mmod::WatchKind::Executes, &error);
    INFO(error);
    REQUIRE(watcher);
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (watcher->total() < 3 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
    INFO("problem: " << watcher->problem() << ", target running: " << target.running());
    CHECK(watcher->total() >= 3);
}

TEST_CASE("watching the same game again after stopping") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    for (int round = 0; round < 3; ++round) {
        std::string error;
        auto watcher = mmod::AccessWatcher::start(target.pid(), hunger, 4, mmod::WatchKind::Writes, &error);
        INFO("round " << round << ": " << error);
        REQUIRE(watcher);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (watcher->total() < 3 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
        CHECK(watcher->total() >= 3);
        watcher->stop();
        CHECK(target.running());
    }
}

TEST_CASE("after any kind of watch the game keeps running and can be watched again") {
    // Regression test: detaching right after a hit once left the game stuck, then crashed it.
    using K = mmod::WatchKind;
    for (const auto [a, b] : {std::pair{K::Accesses, K::Writes}, std::pair{K::Accesses, K::Executes},
                              std::pair{K::Writes, K::Executes}, std::pair{K::Executes, K::Accesses}}) {
        TestTarget target;
        auto addr = [&](K k) { return k == K::Executes ? target.address("hunger", true) : target.address("hunger"); };
        INFO(to_string(a) << " then " << to_string(b));
        std::string error;
        {
            auto w = mmod::AccessWatcher::start(target.pid(), addr(a), 4, a, &error);
            REQUIRE(w);
            std::this_thread::sleep_for(300ms);
            CHECK(w->total() > 0);
        }
        auto process = mmod::Process::open(target.pid());
        const auto before = process.read<std::int32_t>(target.address("hunger")).value_or(0);
        std::this_thread::sleep_for(200ms);
        CHECK(process.read<std::int32_t>(target.address("hunger")).value_or(0) < before);  // still draining
        {
            auto w = mmod::AccessWatcher::start(target.pid(), addr(b), 4, b, &error);
            REQUIRE(w);
            std::this_thread::sleep_for(300ms);
            CHECK(w->total() > 0);
        }
        std::this_thread::sleep_for(100ms);
        CHECK(target.running());
    }
}

TEST_CASE("only one watcher per game; a second one explains why it can't start") {
    TestTarget target;
    std::string error;
    auto first = mmod::AccessWatcher::start(target.pid(), target.address("hunger"), 4, mmod::WatchKind::Writes, &error);
    REQUIRE(first);
    auto second = mmod::AccessWatcher::start(target.pid(), target.address("hunger"), 4, mmod::WatchKind::Writes, &error);
    CHECK_FALSE(second);
    CHECK(error.find("debugger") != std::string::npos);
}

TEST_CASE("shared system code is recognised so it's never disabled") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    bool sawKernel = false;
    for (const auto& m : modules.modules()) {
        INFO(std::filesystem::path(m.name).string());
        if (m.name == L"MMOD-TestTarget.exe") CHECK_FALSE(mmod::is_shared_system_module(m));
        if (_wcsicmp(m.name.c_str(), L"kernel32.dll") == 0 || _wcsicmp(m.name.c_str(), L"ntdll.dll") == 0) {
            CHECK(mmod::is_shared_system_module(m));
            sawKernel = true;
        }
    }
    CHECK(sawKernel);
    CHECK(mmod::is_shared_system_module({L"VCRUNTIME140.dll", L"D:/Games/X/VCRUNTIME140.dll", 0, 0}));
    CHECK_FALSE(mmod::is_shared_system_module({L"Game-Win64-Shipping.exe", L"D:/Games/X/Game-Win64-Shipping.exe", 0, 0}));
}

TEST_CASE("watching a value changed by Blueprint script names the Blueprint function") {
    TestTarget target;
    const Address thirst = target.address("thirst");
    const Address hunger = target.address("hunger");
    REQUIRE(thirst != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    std::unique_ptr<mmod::unreal::Reader> reader;
    for (int i = 0; i < 50 && !reader; ++i) {
        std::string error;
        reader = mmod::unreal::Reader::attach(process, modules, &error);
        if (!reader) std::this_thread::sleep_for(100ms);
    }
    REQUIRE(reader);
    const mmod::HitAnnotator blueprint = [&](const mmod::Process&, Address sp) { return reader->script_frames_text(sp); };

    std::string error;
    auto watcher = mmod::AccessWatcher::start(target.pid(), thirst, 8, mmod::WatchKind::Writes, &error, blueprint);
    INFO(error);
    REQUIRE(watcher);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (watcher->total() < 5 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
    watcher->stop();
    const auto hits = watcher->hits();
    REQUIRE(hits.size() == 1);
    REQUIRE_FALSE(hits[0].notes.empty());
    CHECK(hits[0].notes[0].first == "BP_Survival_C.UpdateThirst");
    CHECK(hits[0].notes[0].second == hits[0].count);

    // Plain C++ code (hunger) has no Blueprint frame on its stack.
    watcher = mmod::AccessWatcher::start(target.pid(), hunger, 4, mmod::WatchKind::Writes, &error, blueprint);
    REQUIRE(watcher);
    const auto until = std::chrono::steady_clock::now() + 5s;
    while (watcher->total() < 5 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(20ms);
    watcher->stop();
    REQUIRE_FALSE(watcher->hits().empty());
    CHECK(watcher->hits()[0].notes.empty());
}

// 32-bit games: the watch uses the threads' 32-bit registers, and the instruction is decoded as
// 32-bit code.
TEST_CASE("watching writes works in 32-bit games") {
    TestTarget target(L"", MMOD_TEST_TARGET32_PATH_W);
    const Address hunger = target.address("hunger");
    REQUIRE(hunger != 0);
    std::string error;
    auto watcher = mmod::AccessWatcher::start(target.pid(), hunger, 4, mmod::WatchKind::Writes, &error);
    INFO(error);
    REQUIRE(watcher);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (watcher->total() < 5 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(20ms);
    REQUIRE(watcher->total() >= 5);
    const auto hits = watcher->hits();
    REQUIRE(hits.size() == 1);
    INFO(hits[0].text);
    CHECK(hits[0].text.find("dword ptr") != std::string::npos);
    CHECK(hits[0].instruction < 0x100000000ull);
    CHECK(hits[0].registers.rip > hits[0].instruction);  // (EIP: just after it)
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    REQUIRE(modules.find(hits[0].instruction));
    CHECK(modules.find(hits[0].instruction)->name == L"MMOD-TestTarget.exe");
    const auto again = mmod::disassemble(process, hits[0].instruction, 1);
    REQUIRE(again.size() == 1);
    CHECK(again[0].writes_memory);
    REQUIRE_FALSE(hits[0].callers.empty());
    const auto call = mmod::instruction_before(process, hits[0].callers[0].first);
    REQUIRE(call);
    CHECK(call->text.rfind("call", 0) == 0);
    watcher->stop();

    // And code being run: the function that drains hunger.
    const Address code = target.address("hunger", true);
    REQUIRE(code != 0);
    auto runs = mmod::AccessWatcher::start(target.pid(), code, 1, mmod::WatchKind::Executes, &error);
    REQUIRE(runs);
    const auto until = std::chrono::steady_clock::now() + 5s;
    while (runs->total() < 5 && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(20ms);
    CHECK(runs->total() >= 5);
    runs->stop();
    // Let go cleanly: the game keeps running and hunger keeps draining.
    const auto a = process.read<std::int32_t>(hunger).value_or(0);
    std::this_thread::sleep_for(200ms);
    CHECK(target.running());
    CHECK(process.read<std::int32_t>(hunger).value_or(0) < a);
}