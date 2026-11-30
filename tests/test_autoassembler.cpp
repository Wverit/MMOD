// Auto Assembler scripts against MMOD-TestTarget.exe, whose hunger value is decremented by
// drain_hunger() 50 times a second.

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/assembler.hpp>
#include <mmod/core/autoassembler.hpp>
#include <mmod/core/disasm.hpp>

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "test_target_process.hpp"

using mmod::Address;
using mmod::ScriptSection;
using namespace std::chrono_literals;

namespace {

std::string replace(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    REQUIRE(at != std::string::npos);
    return text.replace(at, from.size(), to);
}

bool drains(const mmod::Process& process, Address hunger) {
    const auto a = process.read<std::int32_t>(hunger).value_or(0);
    std::this_thread::sleep_for(150ms);
    return process.read<std::int32_t>(hunger).value_or(0) < a;
}

bool isFree(const mmod::Process& process, Address at) {
    for (const auto& r : process.regions()) {
        if (at >= r.base && at < r.base + r.size) return false;
    }
    return true;
}

}  // namespace

TEST_CASE("numbers are hex unless written #decimal, and symbols and modules work") {
    TestTarget target;
    auto process = mmod::Process::open(target.pid());
    mmod::AutoAssembler aa(process);
    const auto run = aa.run(R"(
        alloc(mem, 100)
        define(OFFSET, 9E8)
        mem:
          mov dword ptr [rcx+OFFSET], #100   // decimal 100 = 0x64
          mov eax, 10                        // hex 10 = 16
          db 'AB' 90
          dd (float)1.5
          dq mem
          nop 3
    )", ScriptSection::Enable, "numbers", true);
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    REQUIRE(run.writes.size() == 1);
    const auto& w = run.writes[0];
    const auto expected = mmod::assemble("mov dword ptr [rcx+0x9E8], 100\nmov eax, 0x10", w.address);
    REQUIRE(expected);
    REQUIRE(w.bytes.size() == expected->size() + 3 + 4 + 8 + 3);
    CHECK(std::equal(expected->begin(), expected->end(), w.bytes.begin()));
    std::size_t at = expected->size();
    CHECK(w.bytes[at] == 'A');
    CHECK(w.bytes[at + 1] == 'B');
    CHECK(w.bytes[at + 2] == 0x90);
    float f = 0;
    std::memcpy(&f, w.bytes.data() + at + 3, 4);
    CHECK(f == 1.5f);
    std::uint64_t q = 0;
    std::memcpy(&q, w.bytes.data() + at + 7, 8);
    CHECK(q == w.address);
    CHECK(w.bytes[at + 15] == 0x90);
    CHECK(w.bytes[at + 17] == 0x90);
    CHECK(aa.allocations("numbers").empty());  // a dry run allocates nothing
}

TEST_CASE("a code injection pins hunger, and disabling puts everything back") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    const Address code = target.address("hunger", true);
    REQUIRE(hunger != 0);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    mmod::AutoAssembler aa(process);

    std::string error;
    auto script = mmod::injection_template(process, modules, code, false, &error);
    INFO(error);
    REQUIRE(script);
    INFO(*script);
    CHECK(script->find("[ENABLE]") != std::string::npos);
    CHECK(script->find("\"MMOD-TestTarget.exe\"+") != std::string::npos);
    *script = replace(*script, "// Your code here: it runs before the original code.", "mov dword ptr [rcx], #123456");

    std::vector<std::uint8_t> original(16);
    REQUIRE(process.read(code, original.data(), original.size()) == original.size());
    REQUIRE(drains(process, hunger));

    // Check first (dry run): nothing changes.
    auto run = aa.run(*script, ScriptSection::Enable, "pin hunger", true);
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    REQUIRE(drains(process, hunger));

    run = aa.run(*script, ScriptSection::Enable, "pin hunger");
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    const auto allocs = aa.allocations("pin hunger");
    REQUIRE(allocs.count("newmem"));
    const Address newmem = allocs.at("newmem");
    const auto distance = static_cast<std::int64_t>(newmem) - static_cast<std::int64_t>(code);
    CHECK(std::abs(distance) < 0x7FFF0000);  // close enough for a 5-byte jump
    // The game's code now starts with a jump to our memory.
    const auto patched = mmod::disassemble(process, code, 1);
    REQUIRE(patched.size() == 1);
    CHECK(patched[0].text.rfind("jmp", 0) == 0);
    CHECK(patched[0].target == newmem);

    std::this_thread::sleep_for(100ms);
    CHECK(process.read<std::int32_t>(hunger).value_or(0) == 123455);  // set, then the original code's dec
    std::this_thread::sleep_for(100ms);
    CHECK(process.read<std::int32_t>(hunger).value_or(0) == 123455);
    CHECK(target.running());

    // Enabling twice is refused (the first enable's memory is still in use).
    CHECK_FALSE(aa.run(*script, ScriptSection::Enable, "pin hunger").ok);

    run = aa.run(*script, ScriptSection::Disable, "pin hunger");
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    std::vector<std::uint8_t> restored(16);
    REQUIRE(process.read(code, restored.data(), restored.size()) == restored.size());
    CHECK(restored == original);
    CHECK(aa.allocations("pin hunger").empty());
    CHECK(isFree(process, newmem));
    CHECK(drains(process, hunger));
    CHECK(target.running());
}

TEST_CASE("an AOB injection finds its place by bytes and registers a symbol") {
    TestTarget target;
    const Address hunger = target.address("hunger");
    const Address code = target.address("hunger", true);
    auto process = mmod::Process::open(target.pid());
    const mmod::ModuleMap modules(process.modules());
    mmod::AutoAssembler aa(process);

    std::string error;
    auto script = mmod::injection_template(process, modules, code, true, &error);
    INFO(error);
    REQUIRE(script);
    INFO(*script);
    CHECK(script->find("aobscanmodule(INJECT_") != std::string::npos);
    *script = replace(*script, "// Your code here: it runs before the original code.", "mov dword ptr [rcx], #5000");

    auto run = aa.run(*script, ScriptSection::Enable, "aob");
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    REQUIRE(aa.symbols().size() == 1);
    CHECK(aa.symbols().begin()->second == code);
    std::this_thread::sleep_for(100ms);
    CHECK(process.read<std::int32_t>(hunger).value_or(0) == 4999);

    // While enabled the bytes differ, so the pattern isn't found again: a second enable fails safely.
    CHECK_FALSE(aa.run(*script, ScriptSection::Enable, "aob 2").ok);

    run = aa.run(*script, ScriptSection::Disable, "aob");
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    CHECK(aa.symbols().empty());
    CHECK(drains(process, hunger));
}

TEST_CASE("script mistakes are reported with their line, and change nothing") {
    TestTarget target;
    const Address code = target.address("hunger", true);
    auto process = mmod::Process::open(target.pid());
    mmod::AutoAssembler aa(process);
    std::vector<std::uint8_t> before(8);
    REQUIRE(process.read(code, before.data(), before.size()) == before.size());

    auto run = aa.run("[ENABLE]\nalloc(mem, 100)\nmem:\n  jmp nowhere\n[DISABLE]\n", ScriptSection::Enable, "bad");
    CHECK_FALSE(run.ok);
    CHECK(run.line == 4);
    CHECK(run.error.find("nowhere") != std::string::npos);
    CHECK(aa.allocations("bad").empty());  // the alloc was undone

    const std::string where = "\"MMOD-TestTarget.exe\"+" + [&] {
        const mmod::ModuleMap modules(process.modules());
        char buffer[24];
        std::snprintf(buffer, sizeof(buffer), "%llX", static_cast<unsigned long long>(code - modules.find(code)->base));
        return std::string(buffer);
    }();
    run = aa.run("assert(" + where + ", 12 34 56)\n" + where + ":\n  nop 5\n", ScriptSection::Enable, "bad");
    CHECK_FALSE(run.ok);
    CHECK(run.line == 1);
    CHECK(run.error.find("aren't") != std::string::npos);

    run = aa.run("alloc(small, 4)\nsmall:\n  nop 10\n", ScriptSection::Enable, "bad");
    CHECK_FALSE(run.ok);
    CHECK(run.error.find("bigger than its alloc") != std::string::npos);

    run = aa.run("label(lost)\nalloc(m, 100)\nm:\n  jmp lost\n", ScriptSection::Enable, "bad");
    CHECK_FALSE(run.ok);
    CHECK(run.error.find("never placed") != std::string::npos);

    run = aa.run("  mov eax, 1\n", ScriptSection::Enable, "bad");
    CHECK_FALSE(run.ok);
    CHECK(run.error.find("before any address line") != std::string::npos);

    run = aa.run("alloc(m, 100)\nm:\n  frobnicate eax\n", ScriptSection::Enable, "bad");
    CHECK_FALSE(run.ok);
    CHECK(run.line == 3);

    std::vector<std::uint8_t> after(8);
    REQUIRE(process.read(code, after.data(), after.size()) == after.size());
    CHECK(after == before);
    CHECK(target.running());
}

// 32-bit games: 32-bit code (eax, absolute addresses), the same injections.
TEST_CASE("32-bit games: assembling and a code injection") {
    std::string error;
    const auto bytes = mmod::assemble("mov eax, dword ptr [0x401000]", 0x400000, &error, true);
    INFO(error);
    REQUIRE(bytes);
    CHECK(*bytes == std::vector<std::uint8_t>{0xA1, 0x00, 0x10, 0x40, 0x00});
    CHECK_FALSE(mmod::assemble("mov rax, 1", 0x400000, &error, true));

    TestTarget target(L"", MMOD_TEST_TARGET32_PATH_W);
    const Address hunger = target.address("hunger");
    const Address code = target.address("hunger", true);
    REQUIRE(hunger != 0);
    auto process = mmod::Process::open(target.pid());
    REQUIRE(process.pointer_size() == 4);
    const mmod::ModuleMap modules(process.modules());
    mmod::AutoAssembler aa(process);
    auto script = mmod::injection_template(process, modules, code, false, &error);
    INFO(error);
    REQUIRE(script);
    INFO(*script);
    // drain_hunger(Survival*): the argument is on the stack (32-bit), just above the return address.
    *script = replace(*script, "// Your code here: it runs before the original code.",
                      "push eax\n  mov eax, dword ptr [esp+8]\n  mov dword ptr [eax], #123456\n  pop eax");
    std::vector<std::uint8_t> original(16);
    REQUIRE(process.read(code, original.data(), original.size()) == original.size());

    auto run = aa.run(*script, ScriptSection::Enable, "pin hunger 32");
    INFO(run.error << " (line " << run.line << ")");
    REQUIRE(run.ok);
    const Address newmem = aa.allocations("pin hunger 32").at("newmem");
    CHECK(newmem < 0x100000000ull);
    const auto patched = mmod::disassemble(process, code, 1);
    REQUIRE(patched.size() == 1);
    CHECK(patched[0].text.rfind("jmp", 0) == 0);
    CHECK(patched[0].target == newmem);
    std::this_thread::sleep_for(150ms);
    CHECK(process.read<std::int32_t>(hunger).value_or(0) == 123455);
    CHECK(target.running());

    run = aa.run(*script, ScriptSection::Disable, "pin hunger 32");
    REQUIRE(run.ok);
    std::vector<std::uint8_t> restored(16);
    REQUIRE(process.read(code, restored.data(), restored.size()) == restored.size());
    CHECK(restored == original);
    CHECK(drains(process, hunger));
    CHECK(target.running());
}