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

// Types, for structs and signatures, written as text:
//   "int", "uint", "float", "double", "bool", "byte", "sbyte", "short", "ushort", "longlong",
//   "ulonglong", "wchar_t", "void", "undefined8" (unknown 8 bytes) ...: Ghidra's names
//   "ptr:Name"     a pointer to the struct Name (defined with define_struct, or left opaque)
//   "struct:Name"  the struct Name itself (embedded)
//   "bytes:N"      N unknown bytes
struct StructField {
    std::string name;
    std::uint32_t offset = 0;
    std::string type;
};
struct Parameter {
    std::string type;
    std::string name;
};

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
    // With `x86`: 32-bit x86 (x86/x86.sla), for 32-bit games and programs.
    static std::unique_ptr<Decompiler> create(CodeSource source, const std::filesystem::path& language_dir,
                                              std::string* error, bool x86 = false);
    ~Decompiler();
    Decompiler(const Decompiler&) = delete;
    Decompiler& operator=(const Decompiler&) = delete;

    // Decompiles the function starting at `entry`. `name` names it in the output (empty: a name
    // from the source, or "FUN_<address>").
    // `tail_calls`: jump instructions in it that go to other functions (tail calls, or a thunk's
    // one jump), read as calls followed by a return instead of being followed into the other
    // function's code.
    Result decompile(Address entry, const std::string& name = {}, const std::vector<Address>& tail_calls = {});
    // Names a pointer to code at `slot` (e.g. an import slot: "KERNEL32.dll!Sleep"), so calls
    // through it read as Sleep(...). Does nothing if the address already has a name.
    void name_code_pointer(Address slot, const std::string& name);
    // Names a function the decompiled code calls (an export, a C# method), so the call reads by
    // name instead of func_0x... Renames it if it already has a different name. Without
    // `keep_signature`, a signature given earlier (set_signature) is dropped too.
    void name_function(Address entry, const std::string& name, bool keep_signature = true);
    // A struct the decompiled code can use (e.g. a C# class's object layout), so accesses read as
    // this->health. Defined once per name; later calls with the same name change nothing.
    // Fields may come in any order; overlapping ones and ones past `size` are left out.
    void define_struct(const std::string& name, std::uint32_t size, const std::vector<StructField>& fields);
    bool has_struct(const std::string& name);
    // Types written in C (struct, union, enum, typedef), read by Ghidra's C parser, for the code
    // to use: a parameter of type Player* then reads as player->health. A struct field with a
    // trailing "// 0x9E8" comment is put at that offset (the gaps before it left unknown), so a
    // struct can name just the fields you know. On a mistake, false with *error (naming the
    // declaration); the declarations before it stay defined.
    // Common C spellings work too: unsigned int, long long, uint8_t ... int64_t, DWORD, BOOL.
    bool define_types(const std::string& c, std::string* error);
    // The function at `entry` is declared by `prototype`, in C ("void TakeDamage(Player *this,
    // float amount)"), its types from define_types or the built-in ones. False with *error.
    bool set_prototype(Address entry, const std::string& prototype, std::string* error);
    // The function at `entry` takes these parameters and returns this (e.g. a C# method:
    // PlayerHealth* this, float amount). Named `name` if it has no name yet.
    void set_signature(Address entry, const std::string& name, const std::string& return_type,
                       const std::vector<Parameter>& params);

private:
    struct Impl;
    explicit Decompiler(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace mmod::decompiler
