#pragma once

// Whole-program analysis, as Ghidra does when it opens a program: every function the code can
// be followed to (from the entry point, exports, the function table, the calls between them and
// code addresses kept in data), with what each one calls and the data (globals, strings) it uses.
// Works on a file opened from disk or a module of a running game, 64-bit or 32-bit.

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "mmod/core/pe.hpp"
#include "mmod/core/process.hpp"
#include "mmod/core/xref.hpp"

namespace mmod {

// How a function was found.
enum class FoundBy : std::uint8_t { Entry, Export, Table, Call, Pointer };
std::string_view to_string(FoundBy by) noexcept;  // "entry point", "export", "function table", "call", "code pointer"

struct ProgramFunction {
    Address start = 0;
    Address end = 0;  // one past the last instruction found
    std::uint32_t instructions = 0;
    FoundBy found = FoundBy::Call;
    std::vector<Address> calls;       // functions it calls (or jumps to as a tail call), sorted
    std::vector<Address> slot_calls;  // pointer slots it calls through (import slots), sorted
    std::vector<Address> data;        // data it reads, writes or takes the address of, sorted
};

class ProgramMap {
public:
    ProgramMap() = default;
    explicit ProgramMap(std::vector<ProgramFunction> functions);

    const std::vector<ProgramFunction>& functions() const { return functions_; }
    // The function starting at `start`, or containing `address`.
    const ProgramFunction* at(Address start) const;
    const ProgramFunction* containing(Address address) const;
    // Functions calling the one at `start` (directly, or through `slot` if it's an import slot).
    std::vector<Address> callers(Address start) const;
    // Functions using the data (or pointer slot) at `address`.
    std::vector<Address> users(Address address) const;

private:
    std::vector<ProgramFunction> functions_;  // sorted by start
    std::unordered_map<Address, std::vector<Address>> callers_;
    std::unordered_map<Address, std::vector<Address>> users_;
};

struct ProgramSeed {
    Address start = 0;
    FoundBy found = FoundBy::Call;
};
struct KnownBounds {
    Address start = 0;
    Address end = 0;
    Address owner = 0;  // the function a separate piece of code belongs to (split functions); else start
};

struct ProgramInput {
    ByteReader read;
    Ranges code;  // executable ranges
    Ranges data;  // other readable ranges (scanned for code pointers, e.g. tables of methods)
    bool x86 = false;
    std::vector<ProgramSeed> seeds;
    std::vector<KnownBounds> bounds;  // functions whose extent is known (the function table)
};

// Goes through the program. `cancel`: stops early (what was found so far is returned).
// `progress(done, found)`: called now and then.
ProgramMap analyse_program(const ProgramInput& input, const std::atomic<bool>* cancel = nullptr,
                           const std::function<void(std::size_t done, std::size_t found)>& progress = {});

// The same for a PE image at `base` read through `read` (a file: image_reader and image_base();
// a module in a game: process_reader and its base): seeds from its entry point, exports and
// function table.
ProgramMap analyse_image(const PeImage& image, Address base, const ByteReader& read,
                         const std::atomic<bool>* cancel = nullptr,
                         const std::function<void(std::size_t done, std::size_t found)>& progress = {});

// The text at `address` if it's a string (at least `min_length` characters, ASCII/UTF-8 or UTF-16).
std::optional<FoundString> string_at(const ByteReader& read, Address address, std::size_t min_length = 4);

}  // namespace mmod
