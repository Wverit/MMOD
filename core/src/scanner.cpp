#include "mmod/core/scanner.hpp"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

namespace mmod {

namespace detail {

// The results for one chunk of memory (at most kChunkSize bytes of candidate start offsets).
struct ScanBlock {
    Address base = 0;
    std::size_t span = 0;  // candidate offsets are < span
    std::uint64_t count = 0;

    // Dense form: a copy of the memory plus which offsets are still candidates.
    bool dense = false;
    bool all = false;                 // every aligned offset is a candidate (unknown first scan)
    std::vector<std::byte> snapshot;  // memory at `base` as of the last scan
    std::vector<std::uint64_t> bits;  // bit k set = offset k*step is a candidate

    // Sparse form: candidate offsets and their values as of the last scan.
    std::vector<std::uint32_t> offsets;
    std::vector<std::byte> values;  // offsets.size() * value size
};

}  // namespace detail

using detail::ScanBlock;

struct Scanner::State {
    ValueType type = ValueType::Int32;
    std::size_t size = 4;  // bytes per value
    std::size_t step = 4;  // distance between candidate addresses
    std::uint64_t count = 0;
    std::vector<ScanBlock> blocks;
};

namespace {

constexpr std::size_t kChunkSize = std::size_t{16} << 20;

[[noreturn]] void fail(const std::string& message) {
    throw std::invalid_argument(message);
}

// ---- Work distribution ------------------------------------------------------------------

template <class Job>
void parallel_for(std::size_t count, unsigned threads, Job&& job) {
    if (count == 0) return;
    if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
    threads = static_cast<unsigned>(std::min<std::size_t>(threads, count));

    std::atomic<std::size_t> next{0};
    std::exception_ptr error;
    std::mutex error_mutex;
    auto worker = [&] {
        try {
            for (std::size_t i; (i = next.fetch_add(1)) < count;) job(i);
        } catch (...) {
            std::lock_guard lock(error_mutex);
            if (!error) error = std::current_exception();
            next = count;  // stop handing out work
        }
    };
    {
        std::vector<std::jthread> pool;
        pool.reserve(threads - 1);
        for (unsigned t = 1; t < threads; ++t) pool.emplace_back(worker);
        worker();
    }  // jthreads join here
    if (error) std::rethrow_exception(error);
}

// ---- Comparisons ------------------------------------------------------------------------

template <class T>
struct NumberTest {
    ScanType scan = ScanType::Exact;
    T a{};
    T b{};
    double real_a = 0;
    double real_b = 0;
    double tolerance = 0;

    bool operator()(const std::byte* current, const std::byte* previous) const noexcept {
        T v;
        std::memcpy(&v, current, sizeof(T));
        T old{};
        if (previous) std::memcpy(&old, previous, sizeof(T));

        if constexpr (std::is_floating_point_v<T>) {
            const double dv = v;
            const double dold = old;
            switch (scan) {
                case ScanType::Exact: return std::abs(dv - real_a) <= tolerance;
                case ScanType::Bigger: return dv > real_a;
                case ScanType::Smaller: return dv < real_a;
                case ScanType::Between: return dv >= real_a - tolerance && dv <= real_b + tolerance;
                case ScanType::Unknown: return true;
                case ScanType::Increased: return dv > dold;
                case ScanType::IncreasedBy: return std::abs(dv - (dold + real_a)) <= tolerance;
                case ScanType::Decreased: return dv < dold;
                case ScanType::DecreasedBy: return std::abs(dv - (dold - real_a)) <= tolerance;
                case ScanType::Changed: return std::memcmp(current, previous, sizeof(T)) != 0;
                case ScanType::Unchanged: return std::memcmp(current, previous, sizeof(T)) == 0;
            }
        } else {
            switch (scan) {
                case ScanType::Exact: return v == a;
                case ScanType::Bigger: return v > a;
                case ScanType::Smaller: return v < a;
                case ScanType::Between: return v >= a && v <= b;
                case ScanType::Unknown: return true;
                case ScanType::Increased: return v > old;
                case ScanType::IncreasedBy: return v == static_cast<T>(old + a);
                case ScanType::Decreased: return v < old;
                case ScanType::DecreasedBy: return v == static_cast<T>(old - a);
                case ScanType::Changed: return v != old;
                case ScanType::Unchanged: return v == old;
            }
        }
        return false;
    }
};

// Text and byte arrays: exact match (with optional wildcards), changed or unchanged.
struct PatternTest {
    ScanType scan = ScanType::Exact;
    std::size_t size = 0;
    std::vector<std::byte> bytes;
    std::vector<std::uint8_t> mask;
    bool wildcards = false;
    std::size_t first_fixed = 0;  // index of the first non-wildcard byte, for a quick reject

    bool operator()(const std::byte* current, const std::byte* previous) const noexcept {
        switch (scan) {
            case ScanType::Exact:
                if (current[first_fixed] != bytes[first_fixed]) return false;
                if (!wildcards) return std::memcmp(current, bytes.data(), size) == 0;
                for (std::size_t i = 0; i < size; ++i) {
                    if (mask[i] && current[i] != bytes[i]) return false;
                }
                return true;
            case ScanType::Changed: return std::memcmp(current, previous, size) != 0;
            case ScanType::Unchanged: return std::memcmp(current, previous, size) == 0;
            default: return false;
        }
    }
};

// Calls `f` with a comparison object suited to the value type.
template <class F>
void with_test(ValueType type, ScanType scan, std::size_t size, const ParsedValue* a,
               const ParsedValue* b, F&& f) {
    auto number = [&]<class T>(std::type_identity<T>) {
        NumberTest<T> test;
        test.scan = scan;
        if constexpr (std::is_floating_point_v<T>) {
            if (a) {
                test.real_a = a->real;
                test.tolerance = a->tolerance;
            }
            if (b) {
                test.real_b = b->real;
                test.tolerance = std::max(test.tolerance, b->tolerance);
            }
        } else {
            if (a) test.a = static_cast<T>(a->integer);
            if (b) test.b = static_cast<T>(b->integer);
        }
        f(test);
    };

    switch (type) {
        case ValueType::Int8: number(std::type_identity<std::int8_t>{}); return;
        case ValueType::Bool: number(std::type_identity<std::uint8_t>{}); return;
        case ValueType::Int16: number(std::type_identity<std::int16_t>{}); return;
        case ValueType::Int32: number(std::type_identity<std::int32_t>{}); return;
        case ValueType::Int64: number(std::type_identity<std::int64_t>{}); return;
        case ValueType::Float: number(std::type_identity<float>{}); return;
        case ValueType::Double: number(std::type_identity<double>{}); return;
        default: {
            PatternTest test;
            test.scan = scan;
            test.size = size;
            if (a) {
                test.bytes = a->bytes;
                test.mask = a->mask;
                test.wildcards = a->has_wildcards();
                test.first_fixed = static_cast<std::size_t>(
                    std::find(test.mask.begin(), test.mask.end(), std::uint8_t{1}) - test.mask.begin());
            }
            f(test);
            return;
        }
    }
}

// ---- Blocks -----------------------------------------------------------------------------

struct Chunk {
    Address base = 0;
    std::size_t span = 0;         // candidate start offsets are < span
    std::size_t read_length = 0;  // span plus room for the last value, clipped to the region
};

std::vector<Chunk> make_chunks(const std::vector<MemoryRegion>& regions, const ScanOptions& options,
                               std::size_t value_size) {
    std::vector<Chunk> chunks;
    for (const auto& region : regions) {
        if (!region.readable()) continue;
        if (options.writable_only && !region.writable()) continue;
        if (!options.include_mapped && region.type == MEM_MAPPED) continue;

        const Address low = std::max(region.base, options.start);
        const Address high = std::min(region.base + region.size, options.end);
        for (Address at = low; at < high; at += kChunkSize) {
            Chunk chunk;
            chunk.base = at;
            chunk.span = std::min<std::size_t>(kChunkSize, high - at);
            chunk.read_length = std::min<std::size_t>(chunk.span + value_size - 1, high - at);
            chunks.push_back(chunk);
        }
    }
    return chunks;
}

// Number of candidate offsets in [0, span) for a buffer of `length` bytes.
std::size_t candidate_limit(std::size_t span, std::size_t length, std::size_t size) {
    return length >= size ? std::min(span, length - size + 1) : 0;
}

// Calls f(offset, previous_value) for each candidate; f returns false to stop early.
template <class F>
bool for_each_candidate(const ScanBlock& block, std::size_t size, std::size_t step, F&& f) {
    if (!block.dense) {
        for (std::size_t i = 0; i < block.offsets.size(); ++i) {
            if (!f(block.offsets[i], block.values.data() + i * size)) return false;
        }
        return true;
    }
    if (block.all) {
        const std::size_t limit = candidate_limit(block.span, block.snapshot.size(), size);
        for (std::size_t o = 0; o < limit; o += step) {
            if (!f(static_cast<std::uint32_t>(o), block.snapshot.data() + o)) return false;
        }
        return true;
    }
    for (std::size_t w = 0; w < block.bits.size(); ++w) {
        for (std::uint64_t word = block.bits[w]; word != 0; word &= word - 1) {
            const std::size_t o = (w * 64 + static_cast<std::size_t>(std::countr_zero(word))) * step;
            if (!f(static_cast<std::uint32_t>(o), block.snapshot.data() + o)) return false;
        }
    }
    return true;
}

// Stores the matches in whichever form takes less memory.
ScanBlock make_block(Address base, std::size_t span, std::vector<std::byte>&& memory,
                     std::vector<std::uint32_t>&& found, std::size_t size, std::size_t step) {
    ScanBlock block;
    block.base = base;
    block.span = span;
    block.count = found.size();

    const std::size_t slots = (span + step - 1) / step;
    const std::size_t words = (slots + 63) / 64;
    const std::size_t sparse_cost = found.size() * (sizeof(std::uint32_t) + size);
    const std::size_t dense_cost = memory.size() + words * sizeof(std::uint64_t);

    if (sparse_cost <= dense_cost) {
        block.values.resize(found.size() * size);
        for (std::size_t i = 0; i < found.size(); ++i) {
            std::memcpy(block.values.data() + i * size, memory.data() + found[i], size);
        }
        block.offsets = std::move(found);
    } else {
        block.dense = true;
        block.bits.assign(words, 0);
        for (const auto o : found) {
            const std::size_t k = o / step;
            block.bits[k / 64] |= std::uint64_t{1} << (k % 64);
        }
        block.snapshot = std::move(memory);
    }
    return block;
}

// Windows reads all or nothing: when a page in the range can't be read (memory freed or given
// back by a heap since the regions were listed, or between scans), it reads page by page instead,
// so only the values on those pages are lost. *got: how much was read from the start without a
// gap (the whole range when only pages in the middle failed). Returns the pages that couldn't be
// read, counted from the page `base` is on (empty: all of it was read).
std::vector<std::uint8_t> read_by_page(const Process& process, Address base, std::byte* out, std::size_t size,
                                       std::size_t* got) {
    *got = process.read(base, out, size);
    if (*got == size || size == 0) return {};
    constexpr Address kPage = 4096;
    const Address end = base + size;
    std::vector<std::uint8_t> bad(static_cast<std::size_t>((end - 1) / kPage - base / kPage + 1), 0);
    bool any = false;
    for (Address at = base; at < end;) {
        const Address next = std::min<Address>((at / kPage + 1) * kPage, end);
        const std::size_t n = static_cast<std::size_t>(next - at);
        if (process.read(at, out + (at - base), n) != n) {
            bad[static_cast<std::size_t>(at / kPage - base / kPage)] = 1;
            std::memset(out + (at - base), 0, n);
        } else {
            any = true;
        }
        at = next;
    }
    if (!any) {
        *got = 0;
        return {};
    }
    *got = size;
    return bad;
}

// Whether [at, at + n) is on pages that were read.
bool pages_read(const std::vector<std::uint8_t>& bad, Address base, Address at, std::size_t n) {
    if (bad.empty()) return true;
    constexpr Address kPage = 4096;
    for (Address p = at / kPage; p <= (at + n - 1) / kPage; ++p) {
        const std::size_t i = static_cast<std::size_t>(p - base / kPage);
        if (i >= bad.size() || bad[i]) return false;
    }
    return true;
}

template <class Test>
std::optional<ScanBlock> scan_chunk(const Process& process, const Chunk& chunk, std::size_t size,
                                    std::size_t step, bool unknown, const Test& test) {
    std::vector<std::byte> memory(chunk.read_length);
    std::size_t got = 0;
    const auto bad = read_by_page(process, chunk.base, memory.data(), memory.size(), &got);
    const std::size_t limit = candidate_limit(chunk.span, got, size);
    if (limit == 0) return std::nullopt;
    memory.resize(got);

    if (unknown && bad.empty()) {
        ScanBlock block;
        block.base = chunk.base;
        block.span = chunk.span;
        block.dense = true;
        block.all = true;
        block.count = (limit + step - 1) / step;
        block.snapshot = std::move(memory);
        return block;
    }

    std::vector<std::uint32_t> found;
    for (std::size_t o = 0; o < limit; o += step) {
        if (!pages_read(bad, chunk.base, chunk.base + o, size)) continue;
        if (unknown || test(memory.data() + o, nullptr)) found.push_back(static_cast<std::uint32_t>(o));
    }
    if (found.empty()) return std::nullopt;
    return make_block(chunk.base, chunk.span, std::move(memory), std::move(found), size, step);
}

std::size_t bytes_needed(const ScanBlock& block, std::size_t size) {
    return block.dense ? block.snapshot.size() : block.offsets.back() + size;
}

template <class Test>
std::optional<ScanBlock> rescan_block(const Process& process, const ScanBlock& old, std::size_t size,
                                      std::size_t step, const Test& test) {
    std::vector<std::byte> memory(bytes_needed(old, size));
    std::size_t got = 0;
    const auto bad = read_by_page(process, old.base, memory.data(), memory.size(), &got);
    if (got < size) return std::nullopt;  // the memory was freed

    std::vector<std::uint32_t> found;
    for_each_candidate(old, size, step, [&](std::uint32_t o, const std::byte* previous) {
        if (o + size <= got && pages_read(bad, old.base, old.base + o, size) && test(memory.data() + o, previous)) {
            found.push_back(o);
        }
        return true;
    });
    if (found.empty()) return std::nullopt;
    memory.resize(got);
    return make_block(old.base, old.span, std::move(memory), std::move(found), size, step);
}

struct Parsed {
    std::optional<ParsedValue> a;
    std::optional<ParsedValue> b;
};

Parsed parse_request(ValueType type, const ScanRequest& request) {
    Parsed parsed;
    if (!needs_value(request.scan)) return parsed;
    if (request.value.empty()) fail("Enter a value to scan for.");
    parsed.a = parse_value(type, request.value);
    if (needs_second_value(request.scan)) {
        if (request.value2.empty()) fail("Enter the second value for 'between'.");
        parsed.b = parse_value(type, request.value2);
        const bool reversed = is_floating(type) ? parsed.a->real > parsed.b->real
                                                : parsed.a->integer > parsed.b->integer;
        if (reversed) std::swap(parsed.a, parsed.b);
    }
    if (request.scan == ScanType::Exact && type == ValueType::Bytes && parsed.a->bytes.empty()) {
        fail("Enter some bytes.");
    }
    return parsed;
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

}  // namespace

// ---- Scan type helpers ------------------------------------------------------------------

std::string_view to_string(ScanType type) noexcept {
    switch (type) {
        case ScanType::Exact: return "exact";
        case ScanType::Bigger: return "bigger";
        case ScanType::Smaller: return "smaller";
        case ScanType::Between: return "between";
        case ScanType::Unknown: return "unknown";
        case ScanType::Increased: return "increased";
        case ScanType::IncreasedBy: return "increased_by";
        case ScanType::Decreased: return "decreased";
        case ScanType::DecreasedBy: return "decreased_by";
        case ScanType::Changed: return "changed";
        case ScanType::Unchanged: return "unchanged";
    }
    return "unknown";
}

bool needs_value(ScanType type) noexcept {
    switch (type) {
        case ScanType::Exact:
        case ScanType::Bigger:
        case ScanType::Smaller:
        case ScanType::Between:
        case ScanType::IncreasedBy:
        case ScanType::DecreasedBy: return true;
        default: return false;
    }
}

bool needs_second_value(ScanType type) noexcept {
    return type == ScanType::Between;
}

bool allowed_in_first_scan(ScanType type) noexcept {
    switch (type) {
        case ScanType::Exact:
        case ScanType::Bigger:
        case ScanType::Smaller:
        case ScanType::Between:
        case ScanType::Unknown: return true;
        default: return false;
    }
}

bool allowed_in_next_scan(ScanType type) noexcept {
    return type != ScanType::Unknown;
}

bool allowed_for_type(ValueType value, ScanType scan) noexcept {
    // True/false: it is or isn't, or it changed (bigger, smaller or "by" mean nothing for it).
    if (value == ValueType::Bool) {
        return scan == ScanType::Exact || scan == ScanType::Unknown || scan == ScanType::Changed ||
               scan == ScanType::Unchanged;
    }
    if (is_numeric(value)) return true;
    return scan == ScanType::Exact || scan == ScanType::Changed || scan == ScanType::Unchanged;
}

// ---- Scanner ----------------------------------------------------------------------------

Scanner::Scanner(const Process& process) : process_(&process) {}

Scanner::~Scanner() = default;

void Scanner::reset() noexcept {
    state_.reset();
}

bool Scanner::has_results() const noexcept {
    return state_ != nullptr;
}

std::uint64_t Scanner::count() const noexcept {
    return state_ ? state_->count : 0;
}

ValueType Scanner::value_type() const noexcept {
    return state_ ? state_->type : ValueType::Int32;
}

std::size_t Scanner::value_size() const noexcept {
    return state_ ? state_->size : 0;
}

ScanStats Scanner::first_scan(ValueType type, const ScanRequest& request, const ScanOptions& options,
                              ScanProgress* progress) {
    if (!process_->is_open()) fail("Attach to a process first.");
    if (!allowed_in_first_scan(request.scan)) {
        fail("'" + std::string(to_string(request.scan)) + "' needs a previous scan to compare with.");
    }
    if (!allowed_for_type(type, request.scan)) {
        fail("Text and byte patterns can only be scanned for an exact value.");
    }
    const Parsed parsed = parse_request(type, request);

    std::size_t size = fixed_size(type);
    if (size == 0) size = parsed.a->bytes.size();
    const std::size_t step = options.aligned ? natural_alignment(type) : 1;

    const auto start = std::chrono::steady_clock::now();
    const auto chunks = make_chunks(process_->regions(), options, size);
    std::uint64_t total = 0;
    for (const auto& c : chunks) total += c.read_length;
    if (progress) progress->total = total;

    std::vector<std::optional<ScanBlock>> found(chunks.size());
    std::atomic<std::uint64_t> scanned{0};
    const bool unknown = request.scan == ScanType::Unknown;
    with_test(type, request.scan, size, parsed.a ? &*parsed.a : nullptr,
              parsed.b ? &*parsed.b : nullptr, [&](const auto& test) {
                  parallel_for(chunks.size(), options.threads, [&](std::size_t i) {
                      if (progress && progress->cancel) return;
                      found[i] = scan_chunk(*process_, chunks[i], size, step, unknown, test);
                      scanned += chunks[i].read_length;
                      if (progress) progress->done += chunks[i].read_length;
                  });
              });

    ScanStats stats;
    stats.bytes_scanned = scanned;
    if (progress && progress->cancel) {
        reset();
        stats.cancelled = true;
        stats.seconds = seconds_since(start);
        return stats;
    }

    auto state = std::make_unique<State>();
    state->type = type;
    state->size = size;
    state->step = step;
    for (auto& block : found) {
        if (!block) continue;
        state->count += block->count;
        state->blocks.push_back(std::move(*block));
    }
    stats.matches = state->count;
    state_ = std::move(state);
    stats.seconds = seconds_since(start);
    return stats;
}

namespace {

struct GroupItem {
    ValueType type = ValueType::Int32;
    ParsedValue value;
    std::size_t size = 4;
};

std::vector<GroupItem> parse_group(std::string_view text) {
    std::vector<GroupItem> items;
    std::size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        std::size_t end = i;
        while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) ++end;
        if (end == i) break;
        std::string_view token = text.substr(i, end - i);
        i = end;
        GroupItem item;
        if (const auto colon = token.find(':'); colon != std::string_view::npos) {
            const std::string_view prefix = token.substr(0, colon);
            token = token.substr(colon + 1);
            if (prefix == "1") item.type = ValueType::Int8;
            else if (prefix == "2") item.type = ValueType::Int16;
            else if (prefix == "4") item.type = ValueType::Int32;
            else if (prefix == "8") item.type = ValueType::Int64;
            else if (prefix == "f" || prefix == "F") item.type = ValueType::Float;
            else if (prefix == "d" || prefix == "D") item.type = ValueType::Double;
            else fail("Unknown type '" + std::string(prefix) + ":' in the group. Use 1: 2: 4: 8: f: or d:.");
        }
        try {
            item.value = parse_value(item.type, token);
        } catch (const std::invalid_argument& e) {
            fail("'" + std::string(token) + "': " + e.what());
        }
        item.size = fixed_size(item.type);
        items.push_back(std::move(item));
    }
    if (items.size() < 2) fail("A group scan needs at least two values, e.g. 4:100 4:50 f:1.5");
    if (items.size() > 16) fail("A group scan takes up to 16 values.");
    return items;
}

bool group_match(const GroupItem& item, const std::byte* p) {
    if (item.type == ValueType::Float) {
        float v;
        std::memcpy(&v, p, sizeof(v));
        return std::abs(static_cast<double>(v) - item.value.real) <= item.value.tolerance;
    }
    if (item.type == ValueType::Double) {
        double v;
        std::memcpy(&v, p, sizeof(v));
        return std::abs(v - item.value.real) <= item.value.tolerance;
    }
    return std::memcmp(p, item.value.bytes.data(), item.size) == 0;
}

}  // namespace

ScanStats Scanner::group_scan(std::string_view values, std::size_t within, const ScanOptions& options,
                              ScanProgress* progress) {
    if (!process_->is_open()) fail("Attach to a process first.");
    const auto items = parse_group(values);
    if (within < 8 || within > 4096) fail("Keep the values within 8 to 4096 bytes of each other.");
    const GroupItem& first = items.front();
    const std::size_t size = first.size;
    const std::size_t step = options.aligned ? natural_alignment(first.type) : 1;
    std::size_t largest = 0;
    for (const auto& item : items) largest = std::max(largest, item.size);

    // Chunks like a normal scan, but each read reaches `within` bytes beyond it on both sides
    // (inside the same region), so values just across a chunk edge are seen.
    struct GroupChunk {
        Address base = 0;
        std::size_t span = 0;
        Address low = 0;  // the region's bounds
        Address high = 0;
    };
    std::vector<GroupChunk> chunks;
    for (const auto& region : process_->regions()) {
        if (!region.readable()) continue;
        if (options.writable_only && !region.writable()) continue;
        if (!options.include_mapped && region.type == MEM_MAPPED) continue;
        const Address low = std::max(region.base, options.start);
        const Address high = std::min(region.base + region.size, options.end);
        for (Address at = low; at < high; at += kChunkSize) {
            chunks.push_back({at, std::min<std::size_t>(kChunkSize, high - at), region.base, region.base + region.size});
        }
    }
    std::uint64_t total = 0;
    for (const auto& c : chunks) total += c.span;
    if (progress) progress->total = total;

    const auto start = std::chrono::steady_clock::now();
    std::vector<std::optional<ScanBlock>> found(chunks.size());
    std::atomic<std::uint64_t> scanned{0};
    parallel_for(chunks.size(), options.threads, [&](std::size_t c) {
        if (progress && progress->cancel) return;
        const GroupChunk& chunk = chunks[c];
        const Address readFrom = chunk.base - std::min<Address>(within, chunk.base - chunk.low);
        const Address readTo = std::min<Address>(chunk.high, chunk.base + chunk.span + within + largest);
        std::vector<std::byte> memory(readTo - readFrom);
        // Windows reads all or nothing: if a page in the range can't be read (memory being
        // freed while the scan runs), read page by page and leave out only the pages that fail.
        constexpr std::size_t kPage = 4096;
        std::vector<std::uint8_t> bad;  // per page from readFrom (empty: all read)
        if (process_->read(readFrom, memory.data(), memory.size()) != memory.size()) {
            bad.assign((memory.size() + kPage - 1) / kPage + 1, 0);
            Address at = readFrom;
            while (at < readTo) {
                const Address next = std::min<Address>((at / kPage + 1) * kPage, readTo);
                if (process_->read(at, memory.data() + (at - readFrom), next - at) != next - at) {
                    bad[(at - readFrom) / kPage] = 1;
                    if ((at - readFrom) % kPage) bad[(at - readFrom) / kPage + 1] = 1;
                }
                at = next;
            }
        }
        auto readable = [&](Address a, std::size_t n) {
            if (bad.empty()) return true;
            for (std::size_t p = (a - readFrom) / kPage; p <= (a + n - 1 - readFrom) / kPage; ++p) {
                if (bad[p]) return false;
            }
            return true;
        };
        const Address end = readTo;
        std::vector<std::uint32_t> hits;
        for (std::size_t o = 0; o < chunk.span; o += step) {
            const Address at = chunk.base + o;
            if (at + size > end) break;
            if (!readable(at, size) || !group_match(first, memory.data() + (at - readFrom))) continue;
            bool all = true;
            for (std::size_t k = 1; k < items.size() && all; ++k) {
                const GroupItem& item = items[k];
                const std::size_t align = options.aligned ? natural_alignment(item.type) : 1;
                Address from = at > readFrom + within ? at - within : readFrom;
                from = (from + align - 1) / align * align;
                if (end < item.size) {
                    all = false;
                    break;
                }
                const Address to = std::min<Address>(at + within, end - item.size);
                bool seen = false;
                for (Address a = from; a <= to && !seen; a += align) {
                    if (a == at) continue;  // the first value's own place
                    seen = readable(a, item.size) && group_match(item, memory.data() + (a - readFrom));
                }
                all = seen;
            }
            if (all) hits.push_back(static_cast<std::uint32_t>(o));
        }
        if (!hits.empty()) {
            // The block keeps memory from its own base.
            const std::size_t skip = chunk.base - readFrom;
            const std::size_t keep = std::min(memory.size(), skip + chunk.span + size - 1);
            std::vector<std::byte> own(memory.begin() + static_cast<std::ptrdiff_t>(skip),
                                       memory.begin() + static_cast<std::ptrdiff_t>(keep));
            found[c] = make_block(chunk.base, chunk.span, std::move(own), std::move(hits), size, step);
        }
        scanned += chunk.span;
        if (progress) progress->done += chunk.span;
    });

    ScanStats stats;
    stats.bytes_scanned = scanned;
    if (progress && progress->cancel) {
        reset();
        stats.cancelled = true;
        stats.seconds = seconds_since(start);
        return stats;
    }
    auto state = std::make_unique<State>();
    state->type = first.type;
    state->size = size;
    state->step = step;
    for (auto& block : found) {
        if (!block) continue;
        state->count += block->count;
        state->blocks.push_back(std::move(*block));
    }
    stats.matches = state->count;
    state_ = std::move(state);
    stats.seconds = seconds_since(start);
    return stats;
}

ScanStats Scanner::next_scan(const ScanRequest& request, ScanProgress* progress) {
    if (!state_) fail("Start with a first scan.");
    if (!process_->is_open()) fail("Attach to a process first.");
    if (!allowed_in_next_scan(request.scan)) fail("'Unknown initial value' only works as a first scan.");
    if (!allowed_for_type(state_->type, request.scan)) {
        fail("Text and byte patterns support exact, changed and unchanged scans only.");
    }
    const Parsed parsed = parse_request(state_->type, request);
    if (parsed.a && !is_numeric(state_->type) && parsed.a->bytes.size() != state_->size) {
        fail("The value must be the same length as in the first scan (" +
             std::to_string(state_->size) + " bytes).");
    }

    const auto start = std::chrono::steady_clock::now();
    const std::size_t size = state_->size;
    const std::size_t step = state_->step;
    auto& blocks = state_->blocks;

    std::uint64_t total = 0;
    for (const auto& block : blocks) total += bytes_needed(block, size);
    if (progress) progress->total = total;

    std::vector<std::optional<ScanBlock>> found(blocks.size());
    std::atomic<std::uint64_t> scanned{0};
    with_test(state_->type, request.scan, size, parsed.a ? &*parsed.a : nullptr,
              parsed.b ? &*parsed.b : nullptr, [&](const auto& test) {
                  parallel_for(blocks.size(), 0, [&](std::size_t i) {
                      if (progress && progress->cancel) return;
                      const std::size_t bytes = bytes_needed(blocks[i], size);
                      found[i] = rescan_block(*process_, blocks[i], size, step, test);
                      scanned += bytes;
                      if (progress) progress->done += bytes;
                  });
              });

    ScanStats stats;
    stats.bytes_scanned = scanned;
    stats.seconds = seconds_since(start);
    if (progress && progress->cancel) {
        stats.cancelled = true;
        stats.matches = state_->count;
        return stats;
    }

    std::vector<ScanBlock> kept;
    std::uint64_t count = 0;
    for (auto& block : found) {
        if (!block) continue;
        count += block->count;
        kept.push_back(std::move(*block));
    }
    blocks = std::move(kept);
    state_->count = count;
    stats.matches = count;
    stats.seconds = seconds_since(start);
    return stats;
}

std::vector<ScanHit> Scanner::results(std::size_t max, std::size_t skip) const {
    std::vector<ScanHit> hits;
    if (!state_ || max == 0) return hits;
    const std::size_t size = state_->size;
    for (const auto& block : state_->blocks) {
        if (skip >= block.count) {
            skip -= static_cast<std::size_t>(block.count);
            continue;
        }
        const bool more = for_each_candidate(block, size, state_->step,
                                             [&](std::uint32_t o, const std::byte* previous) {
                                                 if (skip > 0) {
                                                     --skip;
                                                     return true;
                                                 }
                                                 hits.push_back({block.base + o,
                                                                 {previous, previous + size}});
                                                 return hits.size() < max;
                                             });
        if (!more) break;
    }
    return hits;
}

}  // namespace mmod
