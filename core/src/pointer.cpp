#include "mmod/core/pointer.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace mmod {
namespace {

constexpr std::size_t kChunkSize = std::size_t{16} << 20;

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
            next = count;
        }
    };
    {
        std::vector<std::jthread> pool;
        for (unsigned t = 1; t < threads; ++t) pool.emplace_back(worker);
        worker();
    }
    if (error) std::rethrow_exception(error);
}

struct Range {
    Address begin;
    Address end;
};

// A pointer found in memory: `location` holds the value `value`.
struct Pointer {
    Address value;
    Address location;
};

struct Node {
    Address address;
    std::int32_t parent;  // index into the node list; -1 for the target
    std::int32_t offset;  // added to the pointer stored at `address` to reach the parent
};

bool contains(const std::vector<Range>& ranges, Address a) {
    auto it = std::upper_bound(ranges.begin(), ranges.end(), a,
                               [](Address v, const Range& r) { return v < r.begin; });
    if (it == ranges.begin()) return false;
    --it;
    return a < it->end;
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

}  // namespace

std::optional<Address> resolve(const Process& process, const ModuleMap& modules, const PointerPath& path) {
    Address address = path.base;
    if (!path.module.empty()) {
        const auto base = modules.base_of(path.module);
        if (!base) return std::nullopt;
        address += *base;
    }
    for (const auto offset : path.offsets) {
        const auto next = process.read<Address>(address);
        if (!next || *next == 0) return std::nullopt;
        address = *next + static_cast<Address>(offset);
    }
    return address;
}

PointerScanner::PointerScanner(const Process& process) : process_(&process) {}

PointerScanStats PointerScanner::scan(Address target, const PointerScanOptions& options,
                                      ScanProgress* progress) {
    const auto start = std::chrono::steady_clock::now();
    PointerScanStats stats;
    const ModuleMap modules(process_->modules());

    // Pointers in a chain point at writable data (objects, arrays), and live in writable data.
    // Code and constants (including vtables) are skipped, which removes most noise.
    std::vector<Range> writable;
    std::vector<Range> image;  // writable memory inside a module image = static
    for (const auto& r : process_->regions()) {
        if (!r.writable()) continue;
        if (!writable.empty() && writable.back().end == r.base) {
            writable.back().end += r.size;
        } else {
            writable.push_back({r.base, r.base + r.size});
        }
        if (r.type == MEM_IMAGE) image.push_back({r.base, r.base + r.size});
    }
    if (writable.empty()) return stats;
    const Address lowest = writable.front().begin;
    const Address highest = writable.back().end;

    struct Chunk {
        Address base;
        std::size_t size;
    };
    std::vector<Chunk> chunks;
    std::uint64_t total = 0;
    for (const auto& r : writable) {
        for (Address at = r.begin; at < r.end; at += kChunkSize) {
            chunks.push_back({at, std::min<std::size_t>(kChunkSize, r.end - at)});
            total += chunks.back().size;
        }
    }
    if (progress) {
        progress->done = 0;
        progress->total = total * 2;  // indexing is the first half of the work
    }

    // ---- 1. Index every pointer into writable memory ----
    std::vector<std::vector<Pointer>> found(chunks.size());
    parallel_for(chunks.size(), options.threads, [&](std::size_t i) {
        if (progress && progress->cancel) return;
        const Chunk& c = chunks[i];
        std::vector<Address> words(c.size / sizeof(Address));
        const std::size_t got = process_->read(c.base, words.data(), words.size() * sizeof(Address));
        const std::size_t n = got / sizeof(Address);
        auto& out = found[i];
        for (std::size_t k = 0; k < n; ++k) {
            const Address v = words[k];
            if (v < lowest || v >= highest || !contains(writable, v)) continue;
            out.push_back({v, c.base + k * sizeof(Address)});
        }
        if (progress) progress->done += c.size;
    });
    if (progress && progress->cancel) {
        stats.cancelled = true;
        stats.seconds = seconds_since(start);
        return stats;
    }

    std::vector<Pointer> pointers;
    {
        std::size_t count = 0;
        for (const auto& f : found) count += f.size();
        pointers.reserve(count);
        for (auto& f : found) {
            pointers.insert(pointers.end(), f.begin(), f.end());
            std::vector<Pointer>().swap(f);
        }
    }
    std::sort(pointers.begin(), pointers.end(),
              [](const Pointer& a, const Pointer& b) { return a.value < b.value; });
    stats.pointers_indexed = pointers.size();

    // ---- 2. Walk backwards from the target, level by level ----
    std::vector<Node> nodes{{target, -1, 0}};
    std::unordered_set<Address> visited{target};
    std::vector<PointerPath> results;
    std::size_t level_begin = 0;
    for (int depth = 1; depth <= options.max_depth && results.size() < options.max_results; ++depth) {
        const std::size_t level_end = nodes.size();
        if (level_begin == level_end) break;
        for (std::size_t n = level_begin; n < level_end && results.size() < options.max_results; ++n) {
            if (progress && progress->cancel) break;
            const Address a = nodes[n].address;
            const Address low = a >= options.max_offset ? a - options.max_offset : 0;
            auto it = std::lower_bound(pointers.begin(), pointers.end(), low,
                                       [](const Pointer& p, Address v) { return p.value < v; });
            for (; it != pointers.end() && it->value <= a; ++it) {
                const Address location = it->location;
                const auto offset = static_cast<std::int32_t>(a - it->value);
                if (contains(image, location)) {
                    // Static: a complete path.
                    PointerPath path;
                    const ModuleInfo* module = modules.find(location);
                    if (module) {
                        path.module = module->name;
                        path.base = location - module->base;
                    } else {
                        path.base = location;
                    }
                    path.offsets.push_back(offset);
                    for (std::int32_t p = static_cast<std::int32_t>(n); nodes[p].parent >= 0; p = nodes[p].parent) {
                        path.offsets.push_back(nodes[p].offset);
                    }
                    results.push_back(std::move(path));
                    if (results.size() >= options.max_results) {
                        stats.truncated = true;
                        break;
                    }
                    continue;
                }
                if (depth == options.max_depth || !visited.insert(location).second) continue;
                if (nodes.size() - level_end >= options.max_nodes_per_level) {
                    stats.truncated = true;
                    continue;
                }
                nodes.push_back({location, static_cast<std::int32_t>(n), offset});
            }
        }
        if (progress) progress->done = total + total * depth / options.max_depth;
        level_begin = level_end;
    }
    if (progress && progress->cancel) {
        stats.cancelled = true;
        stats.seconds = seconds_since(start);
        return stats;
    }

    std::stable_sort(results.begin(), results.end(), [](const PointerPath& a, const PointerPath& b) {
        if (a.offsets.size() != b.offsets.size()) return a.offsets.size() < b.offsets.size();
        std::int64_t sa = 0;
        std::int64_t sb = 0;
        for (auto o : a.offsets) sa += o;
        for (auto o : b.offsets) sb += o;
        return sa < sb;
    });
    results_ = std::move(results);
    stats.results = results_.size();
    if (progress) progress->done = progress->total.load();
    stats.seconds = seconds_since(start);
    return stats;
}

PointerScanStats PointerScanner::rescan(Address target, ScanProgress* progress) {
    const auto start = std::chrono::steady_clock::now();
    PointerScanStats stats;
    const ModuleMap modules(process_->modules());
    if (progress) {
        progress->done = 0;
        progress->total = results_.size();
    }
    std::vector<char> keep(results_.size(), 0);
    parallel_for(results_.size(), 0, [&](std::size_t i) {
        if (progress && progress->cancel) return;
        keep[i] = resolve(*process_, modules, results_[i]) == target;
        if (progress) ++progress->done;
    });
    if (progress && progress->cancel) {
        stats.cancelled = true;
        stats.results = results_.size();
        stats.seconds = seconds_since(start);
        return stats;
    }
    std::vector<PointerPath> kept;
    for (std::size_t i = 0; i < results_.size(); ++i) {
        if (keep[i]) kept.push_back(std::move(results_[i]));
    }
    results_ = std::move(kept);
    stats.results = results_.size();
    stats.seconds = seconds_since(start);
    return stats;
}

}  // namespace mmod
