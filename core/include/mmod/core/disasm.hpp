#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod {

// One decoded x86-64 instruction.
struct Instruction {
    Address address = 0;
    std::uint8_t length = 0;
    std::array<std::uint8_t, 15> bytes{};
    std::string text;                 // Intel syntax, e.g. "mov dword ptr [rcx+0x9E8], eax"
    bool is_branch = false;           // jmp, jcc, call, ret
    std::optional<Address> target;    // where a direct jmp/jcc/call goes
    bool writes_memory = false;       // has a memory operand it writes
    bool reads_memory = false;        // has a memory operand it reads
    // The absolute address of a RIP-relative memory operand ([rip+x] reads/writes, and lea's
    // address), e.g. a global variable, a string or an import slot.
    std::optional<Address> memory_target;
    bool takes_address = false;       // lea: memory_target is computed, not read
    bool is_call = false;             // call (direct or through memory/a register)
    bool is_return = false;           // ret
    bool is_conditional = false;      // jcc, loop, jrcxz: may also fall through
    bool stops = false;               // int3, ud2, hlt: execution doesn't go on past it
    // An address-sized constant in the instruction (push 0x4A1000, mov eax, 0x4A1000, mov rax,
    // imm64): in 32-bit code how strings and callbacks are usually passed. Only values that
    // could be addresses (at least 0x10000).
    std::optional<Address> immediate;

    std::vector<std::uint8_t> byte_vector() const { return {bytes.begin(), bytes.begin() + length}; }
};

// Decodes one instruction from `code`, as if it were at `address` (so relative targets and
// RIP-relative operands come out as absolute addresses). nullopt if it isn't valid code.
// `x86`: 32-bit code (32-bit games); memory_target is then an absolute address in the instruction.
// `with_text`: false leaves `text` empty (much faster, for going through whole programs).
std::optional<Instruction> decode(std::span<const std::uint8_t> code, Address address, bool x86 = false,
                                  bool with_text = true);

// Decodes up to `count` instructions starting at `address` in the process (32-bit code in 32-bit games). Stops early at
// unreadable memory or invalid code.
std::vector<Instruction> disassemble(const Process& process, Address address, std::size_t count);

// The instruction that ends exactly at `address` (i.e. the one before it), found by decoding
// forward from a little earlier. x86 code can't be decoded backwards reliably, so this picks the
// decoding that lines up; nullopt if none does.
std::optional<Instruction> instruction_before(const Process& process, Address address);

// Likely return addresses on a thread's stack, nearest first: values from `stack_pointer` upwards
// that point into a module's code just after a call instruction. Stack scanning can include
// stale entries, so treat these as "probably called from".
std::vector<Address> probable_callers(const Process& process, const ModuleMap& modules, Address stack_pointer,
                                      std::size_t max_callers, std::size_t stack_bytes = 4096);

}  // namespace mmod
