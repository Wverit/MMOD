#include "mmod/core/program.hpp"

#include <algorithm>
#include <cstring>
#include <span>
#include <deque>
#include <map>
#include <set>
#include <unordered_set>

#include "mmod/core/disasm.hpp"

namespace mmod {
namespace {

void sortUnique(std::vector<Address>& v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

// A program's code, read once.
class Code {
public:
    Code(const ByteReader& read, const Ranges& ranges) {
        for (const auto& [start, size] : ranges) {
            Chunk c{start, std::vector<std::uint8_t>(size)};
            const std::size_t got = read(start, c.bytes.data(), size);
            c.bytes.resize(got);
            if (!c.bytes.empty()) chunks_.push_back(std::move(c));
        }
        std::sort(chunks_.begin(), chunks_.end(), [](const Chunk& a, const Chunk& b) { return a.start < b.start; });
    }
    bool contains(Address at) const { return find(at) != nullptr; }
    // The bytes from `at` to the end of its range.
    std::span<const std::uint8_t> from(Address at) const {
        const Chunk* c = find(at);
        if (!c) return {};
        return std::span<const std::uint8_t>(c->bytes).subspan(static_cast<std::size_t>(at - c->start));
    }
    std::optional<std::uint8_t> byte(Address at) const {
        const auto s = from(at);
        if (s.empty()) return std::nullopt;
        return s[0];
    }
    // Plausibly where a function starts: the first byte of the code, or just after the padding,
    // return or jump compilers leave before one.
    bool looksLikeStart(Address at) const {
        const Chunk* c = find(at);
        if (!c) return false;
        if (at == c->start) return true;
        const auto before = c->bytes[static_cast<std::size_t>(at - c->start) - 1];
        return before == 0xCC || before == 0x90 || before == 0xC3;
    }

private:
    struct Chunk {
        Address start;
        std::vector<std::uint8_t> bytes;
    };
    const Chunk* find(Address at) const {
        auto it = std::upper_bound(chunks_.begin(), chunks_.end(), at, [](Address v, const Chunk& c) { return v < c.start; });
        if (it == chunks_.begin()) return nullptr;
        --it;
        return at - it->start < it->bytes.size() ? &*it : nullptr;
    }
    std::vector<Chunk> chunks_;
};

bool inRanges(const Ranges& ranges, Address at) {
    for (const auto& [start, size] : ranges) {
        if (at >= start && at - start < size) return true;
    }
    return false;
}

constexpr std::uint32_t kMaxInstructions = 200000;  // per function: a runaway follow stops here

}  // namespace

std::string_view to_string(FoundBy by) noexcept {
    switch (by) {
    case FoundBy::Entry: return "entry point";
    case FoundBy::Export: return "export";
    case FoundBy::Table: return "function table";
    case FoundBy::Call: return "call";
    case FoundBy::Pointer: return "code pointer";
    }
    return "?";
}

ProgramMap::ProgramMap(std::vector<ProgramFunction> functions) : functions_(std::move(functions)) {
    std::sort(functions_.begin(), functions_.end(), [](const ProgramFunction& a, const ProgramFunction& b) { return a.start < b.start; });
    for (const auto& f : functions_) {
        for (const Address c : f.calls) callers_[c].push_back(f.start);
        for (const Address s : f.slot_calls) {
            callers_[s].push_back(f.start);
            users_[s].push_back(f.start);
        }
        for (const Address d : f.data) users_[d].push_back(f.start);
    }
    for (auto& [_, v] : callers_) sortUnique(v);
    for (auto& [_, v] : users_) sortUnique(v);
}

const ProgramFunction* ProgramMap::at(Address start) const {
    auto it = std::lower_bound(functions_.begin(), functions_.end(), start,
                               [](const ProgramFunction& f, Address v) { return f.start < v; });
    return it != functions_.end() && it->start == start ? &*it : nullptr;
}

const ProgramFunction* ProgramMap::containing(Address address) const {
    auto it = std::upper_bound(functions_.begin(), functions_.end(), address,
                               [](Address v, const ProgramFunction& f) { return v < f.start; });
    if (it == functions_.begin()) return nullptr;
    --it;
    return address < it->end ? &*it : nullptr;
}

std::vector<Address> ProgramMap::callers(Address start) const {
    const auto it = callers_.find(start);
    return it == callers_.end() ? std::vector<Address>{} : it->second;
}

std::vector<Address> ProgramMap::users(Address address) const {
    const auto it = users_.find(address);
    return it == users_.end() ? std::vector<Address>{} : it->second;
}

ProgramMap analyse_program(const ProgramInput& input, const std::atomic<bool>* cancel,
                           const std::function<void(std::size_t, std::size_t)>& progress) {
    const Code code(input.read, input.code);
    // Known extents: function -> its pieces.
    std::map<Address, std::vector<std::pair<Address, Address>>> pieces;
    std::set<Address> pieceStarts;  // starts of pieces that belong to another function
    for (const auto& b : input.bounds) {
        if (b.end <= b.start) continue;
        const Address owner = b.owner ? b.owner : b.start;
        pieces[owner].emplace_back(b.start, b.end);
        if (owner != b.start) pieceStarts.insert(b.start);
    }
    // All known extents, to tell a pointer into the middle of a function from one to a start.
    std::vector<std::pair<Address, Address>> extents;
    for (const auto& b : input.bounds) {
        if (b.end > b.start) extents.emplace_back(b.start, b.end);
    }
    std::sort(extents.begin(), extents.end());
    auto insideKnown = [&](Address at) {
        auto it = std::upper_bound(extents.begin(), extents.end(), std::make_pair(at, ~Address(0)));
        if (it == extents.begin()) return false;
        --it;
        return at > it->first && at < it->second;
    };

    std::map<Address, ProgramFunction> found;  // by start
    std::deque<Address> queue;
    auto add = [&](Address start, FoundBy by) {
        if (!code.contains(start) || pieceStarts.count(start)) return;
        if ((by == FoundBy::Call || by == FoundBy::Pointer) && insideKnown(start)) return;
        auto [it, fresh] = found.try_emplace(start);
        if (fresh) {
            it->second.start = start;
            it->second.found = by;
            queue.push_back(start);
        }
    };
    for (const auto& s : input.seeds) add(s.start, s.found);
    for (const auto& [owner, _] : pieces) add(owner, FoundBy::Table);

    // Code addresses kept in data (tables of methods, callbacks): only where a function could start.
    {
        const std::size_t ptr = input.x86 ? 4 : 8;
        std::vector<std::uint8_t> buffer(1 << 16);
        for (const auto& [start, size] : input.data) {
            for (std::size_t off = 0; off < size; off += buffer.size()) {
                if (cancel && *cancel) break;
                const std::size_t want = std::min(buffer.size(), size - off);
                const std::size_t got = input.read(start + off, buffer.data(), want);
                for (std::size_t i = 0; i + ptr <= got; i += ptr) {
                    Address v = 0;
                    std::memcpy(&v, buffer.data() + i, ptr);
                    if (code.contains(v) && (pieces.count(v) || code.looksLikeStart(v))) add(v, FoundBy::Pointer);
                }
            }
        }
    }

    std::size_t done = 0;
    while (!queue.empty()) {
        if (cancel && *cancel) break;
        const Address start = queue.front();
        queue.pop_front();
        ProgramFunction& f = found[start];
        Address end = start;
        auto record = [&](const Instruction& i) {
            ++f.instructions;
            end = std::max(end, i.address + i.length);
            if (i.is_call) {
                if (i.target) {
                    if (code.contains(*i.target)) {
                        f.calls.push_back(*i.target);
                        add(*i.target, FoundBy::Call);
                    }
                } else if (i.memory_target && !i.takes_address) {
                    f.slot_calls.push_back(*i.memory_target);
                }
                return;
            }
            if (i.is_branch && !i.target && i.memory_target && !i.takes_address) {
                f.slot_calls.push_back(*i.memory_target);  // jmp [slot]: a tail call through a pointer
                return;
            }
            for (const auto& a : {i.memory_target, i.immediate}) {
                if (!a || i.is_branch) continue;
                if (code.contains(*a)) {
                    // The address of code (a callback): a function if one could start there.
                    if (code.looksLikeStart(*a) || pieces.count(*a)) add(*a, FoundBy::Pointer);
                } else if (inRanges(input.data, *a)) {
                    f.data.push_back(*a);
                }
            }
        };

        const auto known = pieces.find(start);
        if (known != pieces.end()) {
            // The extent is known: go through all of it (jump tables included).
            for (const auto& [from, to] : known->second) {
                for (Address at = from; at < to;) {
                    const auto bytes = code.from(at);
                    if (bytes.empty()) break;
                    const auto i = decode(bytes.first(std::min<std::size_t>(bytes.size(), 15)), at, input.x86, false);
                    if (!i) {
                        ++at;
                        continue;
                    }
                    if (i->is_branch && !i->is_call && i->target && !i->is_conditional &&
                        (*i->target < from || *i->target >= to) && found.count(*i->target)) {
                        f.calls.push_back(*i->target);  // a tail call
                    }
                    record(*i);
                    at += i->length;
                }
            }
        } else {
            // Follow the code from its start: branches both ways, until returns and jumps away.
            std::unordered_set<Address> seen;
            std::vector<Address> blocks{start};
            while (!blocks.empty() && f.instructions < kMaxInstructions) {
                Address at = blocks.back();
                blocks.pop_back();
                while (f.instructions < kMaxInstructions) {
                    if (!seen.insert(at).second) break;
                    const auto bytes = code.from(at);
                    if (bytes.empty()) break;
                    const auto i = decode(bytes.first(std::min<std::size_t>(bytes.size(), 15)), at, input.x86, false);
                    if (!i) break;
                    record(*i);
                    if (i->is_return || i->stops) break;
                    if (i->is_branch && !i->is_call) {
                        if (!i->target) break;  // through a register or table: can't follow
                        if (i->is_conditional) {
                            blocks.push_back(*i->target);
                        } else {
                            // A jump to another function is a tail call; otherwise it's more of this
                            // one. A function that's only a jump (a thunk) leads to another function.
                            if (at == start && *i->target != start && code.contains(*i->target)) add(*i->target, FoundBy::Call);
                            if (*i->target != start && (found.count(*i->target) || !code.contains(*i->target))) {
                                if (code.contains(*i->target)) f.calls.push_back(*i->target);
                                break;
                            }
                            blocks.push_back(*i->target);
                            break;
                        }
                    }
                    at += i->length;
                }
            }
        }
        f.end = end;
        sortUnique(f.calls);
        sortUnique(f.slot_calls);
        sortUnique(f.data);
        if (progress && ++done % 2000 == 0) progress(done, found.size());
    }
    if (progress) progress(done, found.size());

    std::vector<ProgramFunction> out;
    out.reserve(found.size());
    for (auto& [start, f] : found) {
        if (f.instructions > 0) out.push_back(std::move(f));
    }
    return ProgramMap(std::move(out));
}

ProgramMap analyse_image(const PeImage& image, Address base, const ByteReader& read, const std::atomic<bool>* cancel,
                         const std::function<void(std::size_t, std::size_t)>& progress) {
    ProgramInput in;
    in.read = read;
    in.code = code_ranges(image, base);
    in.data = data_ranges(image, base);
    in.x86 = !image.is_64bit();
    if (image.entry_rva()) in.seeds.push_back({base + image.entry_rva(), FoundBy::Entry});
    for (const auto& e : image.exports()) {
        if (e.forward.empty()) in.seeds.push_back({base + e.rva, FoundBy::Export});
    }
    for (const auto& f : image.functions()) {
        const auto main = image.function_at(f.start);
        in.bounds.push_back({base + f.start, base + f.end, base + (main ? main->start : f.start)});
    }
    // Import slots hold addresses of other modules' code: in a running game they'd look like code
    // pointers into those modules, which aren't in these ranges anyway, so nothing to do.
    return analyse_program(in, cancel, progress);
}

std::optional<FoundString> string_at(const ByteReader& read, Address address, std::size_t min_length) {
    const auto found = find_strings(read, {{address, 64}}, min_length, {}, 1);
    if (found.empty() || found[0].address != address) return std::nullopt;
    return found[0];
}

}  // namespace mmod
