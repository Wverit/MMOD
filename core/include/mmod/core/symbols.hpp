#pragma once

// Names from debug symbols: the .pdb files some games ship next to their EXE and DLLs (Unreal
// games often do). Read with Windows' DbgHelp from local files only: the .pdb next to the module,
// or at the path the module records. Never a symbol server: nothing is downloaded.

#include <cstdint>
#include <optional>
#include <string>

#include "mmod/core/process.hpp"

namespace mmod {

struct SymbolName {
    std::string name;              // e.g. "APlayerCharacter::TakeDamage"
    std::uint64_t displacement = 0;  // bytes into it (0: the address is where it starts)
};

// The function or variable at `address` inside `module` (a module of the game), from its .pdb.
// nullopt if the module has no matching .pdb or nothing is there. The first call for a module
// loads its .pdb (large ones take a moment).
std::optional<SymbolName> pdb_symbol(const ModuleInfo& module, Address address);

// Whether the module has a matching .pdb (loads it if it hasn't been tried yet).
bool has_pdb(const ModuleInfo& module);

// The address of a symbol by name in the module ("TakeDamage" or "APlayerCharacter::TakeDamage").
std::optional<Address> pdb_address(const ModuleInfo& module, const std::string& name);

}  // namespace mmod
