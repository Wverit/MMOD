#include "mmod/core/pointer.hpp"

#include <cstdio>

#include <sstream>

#include <fstream>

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
        // Found by its code signature (after an update module+base may lead elsewhere), else
        // module+base.
        const auto found = path.signature.empty() ? std::nullopt : find_signature(process, modules, path.module, path.signature);
        address = found ? *found : address + *base;
    }
    for (const auto offset : path.offsets) {
        const auto next = process.read_pointer(address);
        if (!next || *next == 0) return std::nullopt;
        address = *next + static_cast<Address>(offset);
    }
    return address;
}

std::optional<Address> resolve_agreed(const Process& process, const ModuleMap& modules, const PointerPath& main,
                                      const std::vector<PointerPath>& backups, int* agreeing) {
    std::vector<std::pair<Address, int>> votes;  // address, chains leading there (in order of first seen)
    auto vote = [&](const PointerPath& path) {
        const auto at = resolve(process, modules, path);
        if (!at) return;
        for (auto& [address, count] : votes) {
            if (address == *at) {
                ++count;
                return;
            }
        }
        votes.emplace_back(*at, 1);
    };
    vote(main);
    for (const auto& b : backups) vote(b);
    if (votes.empty()) return std::nullopt;
    std::size_t best = 0;
    for (std::size_t i = 1; i < votes.size(); ++i) {
        if (votes[i].second > votes[best].second) best = i;  // strictly more: the main one wins ties
    }
    if (agreeing) *agreeing = votes[best].second;
    return votes[best].first;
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
        auto& out = found[i];
        // Pointers are as big as the game's own (4 bytes in 32-bit games), aligned to their size.
        auto index = [&]<class Word>(Word) {
            std::vector<Word> words(c.size / sizeof(Word));
            const std::size_t got = process_->read(c.base, words.data(), words.size() * sizeof(Word));
            const std::size_t n = got / sizeof(Word);
            for (std::size_t k = 0; k < n; ++k) {
                const Address v = words[k];
                if (v < lowest || v >= highest || !contains(writable, v)) continue;
                out.push_back({v, c.base + k * sizeof(Word)});
            }
        };
        if (process_->pointer_size() == 4) {
            index(std::uint32_t{});
        } else {
            index(Address{});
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

// ---- Saving and loading results ---------------------------------------------------------

namespace {

std::string to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring from_utf8(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string hex_text(std::uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%llX", static_cast<unsigned long long>(value));
    return buffer;
}

bool parse_hex(std::string_view text, std::int64_t* out) {
    bool negative = false;
    if (!text.empty() && text.front() == '-') {
        negative = true;
        text.remove_prefix(1);
    }
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text.remove_prefix(2);
    if (text.empty() || text.size() > 16) return false;
    std::uint64_t value = 0;
    for (const char c : text) {
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        if (digit < 0) return false;
        value = value * 16 + static_cast<std::uint64_t>(digit);
    }
    *out = negative ? -static_cast<std::int64_t>(value) : static_cast<std::int64_t>(value);
    return true;
}

}  // namespace

bool save_pointer_file(const std::filesystem::path& file, const PointerFile& data, std::string* error) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "Couldn't create " + file.string();
        return false;
    }
    out << "# MMOD pointer scan results v1\n";
    out << "# target " << hex_text(data.target) << " type " << (data.value_type.empty() ? "int32" : data.value_type) << "\n";
    for (const auto& p : data.paths) {
        if (!p.module.empty()) out << to_utf8(p.module) << '+';
        out << hex_text(p.base);
        for (const auto o : p.offsets) out << ' ' << (o < 0 ? "-" + hex_text(static_cast<std::uint64_t>(-o)) : hex_text(static_cast<std::uint64_t>(o)));
        out << '\n';
    }
    out.flush();
    if (!out) {
        if (error) *error = "Couldn't write " + file.string();
        return false;
    }
    return true;
}

std::optional<PointerFile> load_pointer_file(const std::filesystem::path& file, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "Couldn't open " + file.string();
        return std::nullopt;
    }
    PointerFile data;
    std::string line;
    int number = 0;
    bool header = false;
    while (std::getline(in, line)) {
        ++number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '#') {
            if (line.rfind("# MMOD pointer scan results", 0) == 0) header = true;
            if (line.rfind("# target ", 0) == 0) {
                std::istringstream fields(line.substr(9));
                std::string target, word, type;
                fields >> target >> word >> type;
                std::int64_t t = 0;
                if (parse_hex(target, &t)) data.target = static_cast<Address>(t);
                if (word == "type") data.value_type = type;
            }
            continue;
        }
        if (!header) {
            if (error) *error = "This isn't an MMOD pointer scan file.";
            return std::nullopt;
        }
        // "Module name.exe+BASE off off": the module (which may contain spaces) ends at the '+'.
        PointerPath path;
        const auto plus = line.rfind('+');
        if (plus != std::string::npos) {
            path.module = from_utf8(line.substr(0, plus));
            line = line.substr(plus + 1);
        }
        std::istringstream fields(line);
        std::string base;
        fields >> base;
        std::int64_t value = 0;
        if (!parse_hex(base, &value) || value < 0) {
            if (error) *error = "Line " + std::to_string(number) + " isn't a pointer chain.";
            return std::nullopt;
        }
        path.base = static_cast<Address>(value);
        std::string offset;
        while (fields >> offset) {
            if (!parse_hex(offset, &value)) {
                if (error) *error = "Line " + std::to_string(number) + " has a bad offset: " + offset;
                return std::nullopt;
            }
            path.offsets.push_back(value);
        }
        data.paths.push_back(std::move(path));
    }
    if (!header) {
        if (error) *error = "This isn't an MMOD pointer scan file.";
        return std::nullopt;
    }
    return data;
}

}  // namespace mmod
