#pragma once

// Windows programs and DLLs (the PE format): sections, imports, exports and the function table
// (x64 unwind data, which says where every non-trivial function starts and ends). Read either
// from a module loaded in a game or from a file on disk, so files can be studied without running
// them.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mmod/core/process.hpp"

namespace mmod {

struct PeSection {
    std::string name;  // ".text"
    std::uint32_t rva = 0;
    std::uint32_t size = 0;          // in memory
    std::uint32_t file_offset = 0;   // in the file
    std::uint32_t file_size = 0;
    std::uint32_t characteristics = 0;
    bool executable() const noexcept { return (characteristics & 0x20000000) != 0; }
    bool writable() const noexcept { return (characteristics & 0x80000000) != 0; }
};

struct PeImport {
    std::string dll;    // "KERNEL32.dll"
    std::string name;   // "QueryPerformanceCounter", or "#12" for an ordinal
    std::uint32_t slot_rva = 0;  // where the loaded function's address is stored (the IAT)
};

struct PeExport {
    std::string name;   // empty for ordinal-only exports
    std::uint32_t ordinal = 0;
    std::uint32_t rva = 0;
    std::string forward;  // "NTDLL.RtlAllocateHeap" for forwarded exports
};

struct PeFunction {
    std::uint32_t start = 0;  // RVAs
    std::uint32_t end = 0;
};

class PeImage {
public:
    // The module loaded at `base` in the game (headers and tables read from its memory; read()
    // goes on reading through `process`, which must outlive the image).
    static std::optional<PeImage> from_process(const Process& process, Address base, std::string* error = nullptr);
    // A file on disk (.exe/.dll). Its bytes are kept, laid out by section as Windows would load them.
    static std::optional<PeImage> from_file(const std::filesystem::path& file, std::string* error = nullptr);

    bool is_64bit() const { return is64_; }
    bool is_dll() const { return dll_; }
    Address image_base() const { return image_base_; }  // where it's meant to load (files) / is (modules)
    std::uint32_t image_size() const { return image_size_; }
    std::uint32_t entry_rva() const { return entry_; }
    const std::vector<PeSection>& sections() const { return sections_; }
    const std::vector<PeImport>& imports() const { return imports_; }
    const std::vector<PeExport>& exports() const { return exports_; }
    const std::vector<PeFunction>& functions() const { return functions_; }  // sorted by start

    // The function containing `rva` (from the function table), following split functions back to
    // their main part.
    std::optional<PeFunction> function_at(std::uint32_t rva) const;
    // The section an RVA is in.
    const PeSection* section_at(std::uint32_t rva) const;
    // Reads image memory by RVA (files: from the file's sections; uninitialised parts read as 0).
    std::size_t read(std::uint32_t rva, void* out, std::size_t size) const;
    // A name for an RVA: an export ("PlayerUpdate"), an import slot ("KERNEL32.dll!Sleep"), or empty.
    std::string name_at(std::uint32_t rva) const;

private:
    std::function<std::size_t(std::uint32_t, void*, std::size_t)> reader_;
    std::shared_ptr<std::vector<std::uint8_t>> file_;  // files: the image, laid out by RVA
    bool is64_ = false;
    bool dll_ = false;
    Address image_base_ = 0;
    std::uint32_t image_size_ = 0;
    std::uint32_t entry_ = 0;
    std::vector<PeSection> sections_;
    std::vector<PeImport> imports_;
    std::vector<PeExport> exports_;
    std::vector<PeFunction> functions_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> chained_;  // piece start -> main part start

    bool parse(std::string* error);
};

// The function containing `address` in the game: from its module's function table (cached per
// module), or nullopt outside modules and in code without table entries (small leaf functions).
std::optional<std::pair<Address, Address>> function_bounds(const Process& process, const ModuleMap& modules,
                                                            Address address);

// The name of an address from its module's tables: an export ("Game.exe!PlayerUpdate") or an
// import slot ("KERNEL32.dll!Sleep"), or empty. Tables are cached per module.
std::string module_symbol(const Process& process, const ModuleMap& modules, Address address);

// Where the function containing `address` starts: function_bounds, or for code without a table
// entry (small leaf functions) the first byte after the padding compilers put between functions
// (int3 / nop runs, or a ret, at a 16-byte boundary), looking back at most `max_back` bytes.
std::optional<Address> function_start(const Process& process, const ModuleMap& modules, Address address,
                                      std::size_t max_back = 0x1000);

}  // namespace mmod
