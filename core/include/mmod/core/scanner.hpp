#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "mmod/core/process.hpp"
#include "mmod/core/value.hpp"

namespace mmod {

enum class ScanType {
    Exact,        // value == A
    Bigger,       // value > A
    Smaller,      // value < A
    Between,      // A <= value <= B
    Unknown,      // first scan only: remember everything, compare later
    Increased,    // next scans only, from here down
    IncreasedBy,  // value == previous + A
    Decreased,
    DecreasedBy,  // value == previous - A
    Changed,
    Unchanged,
};

std::string_view to_string(ScanType type) noexcept;
bool needs_value(ScanType type) noexcept;         // the scan compares against a typed value
bool needs_second_value(ScanType type) noexcept;  // Between
bool allowed_in_first_scan(ScanType type) noexcept;
bool allowed_in_next_scan(ScanType type) noexcept;
// Text and byte patterns support only Exact, Changed and Unchanged.
bool allowed_for_type(ValueType value, ScanType scan) noexcept;

struct ScanRequest {
    ScanType scan = ScanType::Exact;
    std::string value;   // as typed, see parse_value()
    std::string value2;  // upper bound for Between
};

// Which memory a first scan looks at. Fixed for the rest of the scan session.
struct ScanOptions {
    bool aligned = true;          // "fast scan": only addresses that are a multiple of the
                                  // type's natural alignment (see natural_alignment())
    bool writable_only = true;    // skip read-only memory (code, constants)
    bool include_mapped = false;  // include memory-mapped files
    Address start = 0;
    Address end = ~Address{0};
    unsigned threads = 0;         // 0 = one per CPU core
};

struct ScanStats {
    std::uint64_t matches = 0;
    std::uint64_t bytes_scanned = 0;
    double seconds = 0;
    bool cancelled = false;
};

// Shared with the thread that runs a scan, for a progress bar and a Cancel button.
struct ScanProgress {
    std::atomic<std::uint64_t> done{0};   // bytes processed
    std::atomic<std::uint64_t> total{0};  // bytes to process
    std::atomic<bool> cancel{false};
};

struct ScanHit {
    Address address = 0;
    std::vector<std::byte> previous;  // value at the last scan
};

namespace detail {
struct ScanBlock;
}

// Finds values in another process's memory, narrowing the results scan by scan.
//
// Results are kept per 16 MB chunk of memory, in whichever form is smaller: a list of
// addresses with their values, or a copy of the chunk with a bitmap of candidates. That keeps
// "unknown initial value" scans (where everything matches at first) from exploding in memory.
class Scanner {
public:
    explicit Scanner(const Process& process);
    ~Scanner();
    Scanner(const Scanner&) = delete;
    Scanner& operator=(const Scanner&) = delete;

    // Starts a new scan session, replacing any previous results.
    // Throws std::invalid_argument for unusable input (the message is meant for people).
    // If cancelled through `progress`, the results are cleared.
    ScanStats first_scan(ValueType type, const ScanRequest& request, const ScanOptions& options = {},
                         ScanProgress* progress = nullptr);

    // A group scan (a first scan): several values that sit near each other, like a player's
    // health, ammo and position. `values` is e.g. "4:100 4:50 f:1.5" (1:, 2:, 4:, 8: whole numbers
    // of that many bytes, f: float, d: double; no prefix: 4 bytes). The results are where the
    // first value is, with every other one within `within` bytes of it (before or after, in any
    // order). Next scans then narrow them by the first value. Throws std::invalid_argument for
    // unusable input.
    ScanStats group_scan(std::string_view values, std::size_t within, const ScanOptions& options = {},
                         ScanProgress* progress = nullptr);

    // Narrows the current results. Throws std::invalid_argument for unusable input.
    // If cancelled, the previous results are kept.
    ScanStats next_scan(const ScanRequest& request, ScanProgress* progress = nullptr);

    void reset() noexcept;

    bool has_results() const noexcept;
    std::uint64_t count() const noexcept;
    ValueType value_type() const noexcept;
    std::size_t value_size() const noexcept;

    // Up to `max` results in address order, after skipping the first `skip`.
    std::vector<ScanHit> results(std::size_t max, std::size_t skip = 0) const;

private:
    struct State;

    const Process* process_;
    std::unique_ptr<State> state_;
};

}  // namespace mmod
