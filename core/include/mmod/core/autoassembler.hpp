#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod {

// Auto Assembler scripts, in the style of Cheat Engine's:
//
//   [ENABLE]
//   alloc(newmem, 1000, "Game.exe"+3C74)     // memory within 2 GB of the game's code
//   label(return)
//   newmem:                                  // a block of code at an address
//     mov eax, #100                          // numbers are hex unless written #decimal
//     mov dword ptr [rcx], eax
//     jmp return
//   "Game.exe"+3C74:                         // patch the game: jump to our code
//     jmp newmem
//   return:
//   [DISABLE]
//   "Game.exe"+3C74:
//     db 89 01                               // put the original bytes back
//   dealloc(newmem)
//
// Directives: alloc(name, size[, near]), dealloc(name), label(name, ...), define(name, text),
// registersymbol(name), unregistersymbol(name), aobscan(name, pattern),
// aobscanmodule(name, module, pattern), assert(address, bytes). In code blocks: instructions,
// db (bytes / 'text'), dw/dd/dq (values; dd (float)1.5, dq (double)2), nop N, readmem(address, size).
// Comments: // to the end of the line, and { ... }. A script without [ENABLE]/[DISABLE] is all
// [ENABLE]. Addresses: hex numbers, "Module.exe"+offset, symbols, [pointer]+offset, sums.

enum class ScriptSection { Enable, Disable };

struct ScriptWrite {
    Address address = 0;
    std::vector<std::uint8_t> bytes;
};

struct ScriptResult {
    bool ok = false;
    std::string error;                // the first problem (nothing was changed in the game)
    int line = 0;                     // 1-based line of the problem in the script, 0 if none
    std::vector<ScriptWrite> writes;  // what was (or, in a dry run, would be) written, in order
    std::vector<std::string> log;     // what happened, for people
};

// Writes over code the game may be running: briefly suspends the game's threads and only writes
// when none of them is stopped partway through the bytes being replaced.
bool write_code(Process& process, Address address, const void* bytes, std::size_t size);

// Every address in [start, end) where the byte pattern ("89 01 ?? C3") matches, up to `max`.
std::vector<Address> find_pattern(const Process& process, Address start, Address end, std::string_view pattern,
                                  std::size_t max, std::string* error = nullptr);

class AutoAssembler {
public:
    explicit AutoAssembler(Process& process);
    void set_modules(const ModuleMap& modules) { modules_ = modules; }
    // Names the script uses that aren't labels, allocations, symbols or modules are asked here
    // (as written, without quotes), e.g. "mono:Game.Player:Update" for a Unity game's method.
    using SymbolResolver = std::function<std::optional<Address>(const std::string& name)>;
    void set_symbol_resolver(SymbolResolver resolver) { resolver_ = std::move(resolver); }

    // Runs one section of a script. `owner` names the script: its allocations are remembered under
    // it, so its [DISABLE] section can dealloc them. With `dry_run`, everything is parsed,
    // checked (assert) and assembled, but nothing is allocated or written: allocations get
    // stand-in addresses near where they would be.
    // On any error nothing in the game is changed (anything already allocated is freed).
    ScriptResult run(std::string_view script, ScriptSection section, const std::string& owner, bool dry_run = false);

    // Symbols made global with registersymbol (usable by every script).
    std::map<std::string, Address> symbols() const { return registered_; }
    std::optional<Address> symbol(std::string_view name) const;
    // What `owner` has allocated now (name -> address).
    std::map<std::string, Address> allocations(const std::string& owner) const;
    // Forgets an owner's allocations without touching the game (e.g. the game restarted).
    void forget(const std::string& owner);

private:
    struct Allocation {
        Address address = 0;
        std::size_t size = 0;
    };
    Process& process_;
    ModuleMap modules_;
    std::map<std::string, std::map<std::string, Allocation>> allocations_;  // owner -> name -> memory
    std::map<std::string, Address> registered_;                             // lower-case name -> address
    SymbolResolver resolver_;
    friend class ScriptRunner;
};

// A ready-to-edit code injection script for the instruction(s) at `address`: jumps from there to
// new memory that runs your code and then the original instructions, and [DISABLE] puts the
// original bytes back. With `aob`, the place is found by a unique byte pattern instead of a fixed
// offset, so the script keeps working after small game updates.
std::optional<std::string> injection_template(const Process& process, const ModuleMap& modules, Address address,
                                              bool aob, std::string* error = nullptr);

}  // namespace mmod
