#pragma once

// Names from debug symbols: the .pdb files some games ship next to their EXE and DLLs (Unreal
// games often do). Read with Windows' DbgHelp, only from the module's own folder (<name>.pdb next
// to it). The path a module records for its .pdb is ignored (it could point at another computer),
// and symbol servers are never used: nothing is downloaded or looked up elsewhere.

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
// loads its .pdb (large ones take a while). With `load` false it never waits: it answers only from
// a .pdb that's already loaded (nullopt while another thread is loading one).
std::optional<SymbolName> pdb_symbol(const ModuleInfo& module, Address address, bool load = true);
// Whether loading the module's .pdb has been tried already (has_pdb() then answers at once).
bool pdb_tried(const ModuleInfo& module);

// Whether the module has a matching .pdb (loads it if it hasn't been tried yet).
bool has_pdb(const ModuleInfo& module);

// The address of a symbol by name in the module ("TakeDamage" or "APlayerCharacter::TakeDamage").
std::optional<Address> pdb_address(const ModuleInfo& module, const std::string& name);

}  // namespace mmod
