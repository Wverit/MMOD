#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <optional>
#include <string>
#include <vector>

#include "mmod/core/process.hpp"
#include "mmod/core/scanner.hpp"

namespace mmod {

// A chain of pointers, the way values are reached in games whose memory moves each run:
//   address = base; for each offset: address = *address + offset
// So "Game.exe+0x100 -> 0x30 -> 0x8" reads the pointer stored at Game.exe+0x100, adds 0x30,
// reads the pointer stored there, adds 8. With no offsets it is a plain address.
struct PointerPath {
    std::wstring module;            // empty: `base` is an absolute address
    Address base = 0;               // offset from the module's base, or the absolute address
    std::vector<std::int64_t> offsets;
    // Optional: a code signature (make_signature) that finds the start in `module` again after the
    // game is updated and module+base no longer leads there. Used first when it's found.
    std::string signature;

    bool is_pointer() const noexcept { return !offsets.empty(); }
    bool operator==(const PointerPath&) const = default;
};

// Follows the chain in the attached process. Returns nullopt if the module isn't loaded or a
// pointer along the way can't be read (for example, it is null right now).
std::optional<Address> resolve(const Process& process, const ModuleMap& modules, const PointerPath& path);

// A code signature for a static address in a module (where a chain starts): the bytes of an
// instruction in the game's code that uses it, with what an update changes left out, e.g.
// "48 8B 05 ** ** ** ** | 48 85 C0 74 ?? 8B 40 10". `**` is the instruction's operand (where the
// address is, relative to the end of the instruction, marked `|`, in 64-bit code; the address
// itself in 32-bit code), `??` any byte. Made from code that refers to it; nullopt (and *error)
// if none can be recognised again.
std::optional<std::string> make_signature(const Process& process, const ModuleMap& modules, Address slot,
                                          std::string* error = nullptr);
// Where a signature from make_signature() leads in `module` now: nullopt if it isn't found there
// exactly once. Remembered per game and module.
std::optional<Address> find_signature(const Process& process, const ModuleMap& modules, const std::wstring& module,
                                      const std::string& signature);

// A value found by several chains (the main one and backups, e.g. from a pointer scan): the address
// most of those that can be followed agree on, the main one's on a tie. So a chain that breaks, or
// that leads somewhere else after an update, is outvoted. nullopt if none can be followed.
// `agreeing` (optional): how many chains led there.
std::optional<Address> resolve_agreed(const Process& process, const ModuleMap& modules, const PointerPath& main,
                                      const std::vector<PointerPath>& backups, int* agreeing = nullptr);

struct PointerScanOptions {
    int max_depth = 5;                   // most pointers to follow
    std::uint32_t max_offset = 0x1000;   // largest offset added after each pointer
    std::size_t max_results = 50'000;
    std::size_t max_nodes_per_level = 4'000'000;  // keeps huge games from running out of memory
    unsigned threads = 0;                // 0 = one per CPU core
};

struct PointerScanStats {
    std::uint64_t pointers_indexed = 0;  // pointers found in memory
    std::uint64_t results = 0;
    double seconds = 0;
    bool cancelled = false;
    bool truncated = false;              // a limit was hit; there may be more paths
};

// Finds pointer paths from static addresses (inside a module) to a target address, and
// narrows them down after the game restarts and the value moves.
// Pointer scan results saved to a file, so they can be rescanned in a later session.
// Text, one chain per line: "Module.exe+1A2B0 1D8 38 0" (hex; a base without a module is an
// absolute address; negative offsets have a leading '-'). Lines starting with '#' are comments;
// the header records the target address and value type the scan was for.
struct PointerFile {
    std::vector<PointerPath> paths;
    Address target = 0;      // what the scan was for (informational)
    std::string value_type;  // e.g. "int32" (informational)
};
bool save_pointer_file(const std::filesystem::path& file, const PointerFile& data, std::string* error);
std::optional<PointerFile> load_pointer_file(const std::filesystem::path& file, std::string* error);

class PointerScanner {
public:
    explicit PointerScanner(const Process& process);

    // Replaces the results with paths to `target`. Shorter paths and smaller offsets first.
    PointerScanStats scan(Address target, const PointerScanOptions& options = {},
                          ScanProgress* progress = nullptr);

    // Keeps only the paths that lead to `target` now (find the value again after a restart,
    // then rescan with its new address).
    PointerScanStats rescan(Address target, ScanProgress* progress = nullptr);

    const std::vector<PointerPath>& results() const noexcept { return results_; }
    void set_results(std::vector<PointerPath> results) { results_ = std::move(results); }

private:
    const Process* process_;
    std::vector<PointerPath> results_;
};

}  // namespace mmod
