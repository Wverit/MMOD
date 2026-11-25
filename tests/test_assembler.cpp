// The assembler (AsmJit + AsmTK), checked against the disassembler (Zydis).

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/assembler.hpp>
#include <mmod/core/disasm.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using mmod::Address;
using Bytes = std::vector<std::uint8_t>;

namespace {

// Disassembles `bytes` at `at` back to text, one instruction per line.
std::string roundTrip(const Bytes& bytes, Address at) {
    std::string out;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto i = mmod::decode({bytes.data() + offset, bytes.size() - offset}, at + offset);
        if (!i) return out + "<invalid>";
        if (!out.empty()) out += "\n";
        out += i->text;
        offset += i->length;
    }
    return out;
}

}  // namespace

TEST_CASE("simple instructions assemble to the expected bytes") {
    std::string error;
    CHECK(mmod::assemble("mov dword ptr [rcx], eax", 0x1000, &error) == Bytes{0x89, 0x01});
    CHECK(mmod::assemble("nop", 0x1000) == Bytes{0x90});
    CHECK(mmod::assemble("dec eax\nmov dword ptr [rcx+0x9E8], eax", 0x1000) == Bytes{0xFF, 0xC8, 0x89, 0x81, 0xE8, 0x09, 0x00, 0x00});
    CHECK(mmod::assemble("ret", 0x1000) == Bytes{0xC3});
    CHECK(mmod::assemble("", 0x1000) == Bytes{});
}

TEST_CASE("jumps and calls are relative to where the code goes") {
    const Address at = 0x7FF600001000;
    const auto near = mmod::assemble("jmp 0x7FF600002000", at);
    REQUIRE(near);
    CHECK(roundTrip(*near, at) == "jmp 0x7FF600002000");
    CHECK(near->size() == 5);  // jmp rel32
    const auto shortJump = mmod::assemble("jmp 0x7FF600001010", at);
    REQUIRE(shortJump);
    CHECK(roundTrip(*shortJump, at) == "jmp 0x7FF600001010");
    const auto call = mmod::assemble("call 0x7FF600005000", at);
    REQUIRE(call);
    CHECK(roundTrip(*call, at) == "call 0x7FF600005000");

    // RIP-relative memory to an absolute address.
    const auto load = mmod::assemble("mov eax, dword ptr [0x7FF600003000]", at);
    REQUIRE(load);
    INFO(roundTrip(*load, at));
    CHECK(roundTrip(*load, at) == "mov eax, dword ptr [0x7FF600003000]");
}

TEST_CASE("a jump more than 2 GB away still reaches its target") {
    const Address at = 0x7FF600001000;
    const Address far = 0x1F200000000;  // a heap address far below the module
    const auto jump = mmod::assemble("jmp 0x1F200000000", at);
    REQUIRE(jump);
    const std::string text = roundTrip(*jump, at);
    // An absolute jump through a stored address (AsmJit's address table), not a truncated rel32.
    REQUIRE(text.rfind("jmp qword ptr [", 0) == 0);
    const auto first = mmod::decode(*jump, at);
    REQUIRE(first);
    const Address table = std::stoull(text.substr(15, text.find(']') - 15), nullptr, 16);
    REQUIRE(table >= at + first->length);
    REQUIRE(table + 8 <= at + jump->size());
    std::uint64_t stored = 0;
    std::memcpy(&stored, jump->data() + (table - at), 8);
    CHECK(stored == far);
}

TEST_CASE("bad assembly is reported, not guessed at") {
    std::string error;
    CHECK_FALSE(mmod::assemble("mov eax, ebx, ecx", 0x1000, &error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(mmod::assemble("frobnicate eax", 0x1000, &error));
    CHECK_FALSE(error.empty());
}
