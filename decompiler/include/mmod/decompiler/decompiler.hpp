#pragma once

// Ghidra's decompiler: turns a function's machine code into C-like code. The code is read from
// wherever MMOD can read memory: a running game (Process) or a file opened from disk
// (CodeSource below), so the same works for both.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod::decompiler {

// Where the decompiler reads code and data from, and what it knows about names.
struct CodeSource {
    // Reads `size` bytes at `address`; returns how many could be read (the rest are zero).
    std::function<std::size_t(Address address, void* out, std::size_t size)> read;
    // A name for an address (a function, a C# method, an import), or empty if none.
    std::function<std::string(Address address)> name;
};

// A CodeSource reading from the running game, naming addresses by module (Game.exe+1A2B0).
CodeSource process_source(const Process& process, const ModuleMap& modules);

struct Result {
    bool ok = false;
    std::string code;   // the function as C
    std::string error;  // why it couldn't be decompiled
    std::vector<std::string> warnings;  // what the decompiler noted (e.g. unreachable blocks)
};

// Where the x86-64 language files are (bin/ghidra next to the program, made at build time).
std::filesystem::path default_language_dir();

class Decompiler {
public:
    // Loads the x86-64 language from `language_dir` (the folder holding x86/x86-64.sla). Null with
    // *error if it can't.
    static std::unique_ptr<Decompiler> create(CodeSource source, const std::filesystem::path& language_dir,
                                              std::string* error);
    ~Decompiler();
    Decompiler(const Decompiler&) = delete;
    Decompiler& operator=(const Decompiler&) = delete;

    // Decompiles the function starting at `entry`. `name` names it in the output (empty: a name
    // from the source, or "FUN_<address>").
    Result decompile(Address entry, const std::string& name = {});
    // Names a pointer to code at `slot` (e.g. an import slot: "KERNEL32.dll!Sleep"), so calls
    // through it read as Sleep(...). Does nothing if the address already has a name.
    void name_code_pointer(Address slot, const std::string& name);
    // Names a function the decompiled code calls (an export, a C# method), so the call reads by
    // name instead of func_0x... Does nothing if it already has one.
    void name_function(Address entry, const std::string& name);

private:
    struct Impl;
    explicit Decompiler(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace mmod::decompiler
