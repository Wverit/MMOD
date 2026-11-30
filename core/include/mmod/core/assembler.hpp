#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod {

// Assembles x86-64 instructions (Intel syntax, one per line, e.g. "mov dword ptr [rcx], eax")
// as if placed at `address`, so jumps, calls and RIP-relative operands to absolute addresses
// are encoded relative to it. Numbers are written as usual: 0x1A hex, 26 decimal.
// Returns nullopt with a message in `error` if the text isn't valid. `x86`: 32-bit code (for
// 32-bit games: eax, not rax; absolute addresses instead of RIP-relative ones).
std::optional<std::vector<std::uint8_t>> assemble(std::string_view text, Address address, std::string* error = nullptr,
                                                  bool x86 = false);

}  // namespace mmod
