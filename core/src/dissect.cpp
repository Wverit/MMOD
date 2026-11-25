#include "mmod/core/dissect.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mmod {
namespace {

// Regions that look like the game's memory, for telling pointers from numbers.
class Regions {
public:
    explicit Regions(const Process& process) : regions_(process.regions()) {}
    bool contains(Address address) const {
        auto it = std::upper_bound(regions_.begin(), regions_.end(), address,
                                   [](Address a, const MemoryRegion& r) { return a < r.base; });
        if (it == regions_.begin()) return false;
        --it;
        return address < it->base + it->size && it->readable();
    }

private:
    std::vector<MemoryRegion> regions_;
};

bool plausible_float(float f) {
    if (!std::isfinite(f) || f == 0.0f) return false;
    const float a = std::fabs(f);
    return a >= 1e-4f && a <= 1e7f;
}

bool plausible_double(double d) {
    if (!std::isfinite(d) || d == 0.0) return false;
    const double a = std::fabs(d);
    return a >= 1e-6 && a <= 1e10;
}

template <class T>
T load(const std::uint8_t* p) {
    T value;
    std::memcpy(&value, p, sizeof(T));
    return value;
}

StructField field(std::int32_t offset, ValueType type, std::int32_t length, bool pointer = false) {
    StructField f;
    f.offset = offset;
    f.type = type;
    f.length = length;
    f.pointer = pointer;
    f.name = default_field_name(offset);
    return f;
}

}  // namespace

std::string default_field_name(std::int32_t offset) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "field_0x%X", static_cast<unsigned>(offset));
    return buffer;
}

std::vector<StructField> guess_fields(const Process& process, Address address, std::int32_t size) {
    std::vector<StructField> out;
    if (size <= 0) return out;
    const Snapshot snap = take_snapshot(process, address, size);
    const Regions regions(process);
    auto readable = [&](std::int32_t from, std::int32_t length) {
        if (from + length > size) return false;
        for (std::int32_t i = from; i < from + length; ++i) {
            if (!snap.readable[static_cast<std::size_t>(i)]) return false;
        }
        return true;
    };
    std::int32_t at = 0;
    // A start that isn't 8-byte aligned: 4-byte fields up to the first 8-byte boundary.
    while (at < size && (address + static_cast<Address>(at)) % 8 != 0 && at + 4 <= size) {
        out.push_back(field(at, ValueType::Int32, 4));
        at += 4;
    }
    while (at < size) {
        const std::uint8_t* p = snap.bytes.data() + at;
        if (at + 8 <= size && readable(at, 8)) {
            const auto q = load<std::uint64_t>(p);
            const auto low = static_cast<std::uint32_t>(q);
            const auto high = static_cast<std::uint32_t>(q >> 32);
            // A pointer: an aligned address inside readable memory (not a small number).
            if (q >= 0x10000 && q % 4 == 0 && regions.contains(q)) {
                out.push_back(field(at, ValueType::Int64, 8, true));
                at += 8;
                continue;
            }
            // A double: a sensible magnitude, and the low half doesn't look like its own float.
            const double d = load<double>(p);
            float lowFloat, highFloat;
            std::memcpy(&lowFloat, &low, 4);
            std::memcpy(&highFloat, &high, 4);
            if (plausible_double(d) && (low == 0 || !plausible_float(lowFloat)) && high != 0) {
                out.push_back(field(at, ValueType::Double, 8));
                at += 8;
                continue;
            }
        }
        // 4-byte halves: a float if it reads as a sensible one, otherwise an integer.
        for (int half = 0; half < 2 && at < size; ++half) {
            if (at + 4 > size) {
                out.push_back(field(at, ValueType::Int8, 1));
                at += 1;
                continue;
            }
            const std::uint8_t* h = snap.bytes.data() + at;
            const float f = readable(at, 4) ? load<float>(h) : 0.0f;
            const auto i = readable(at, 4) ? load<std::int32_t>(h) : 0;
            const bool smallInt = i > -100000 && i < 100000;
            out.push_back(field(at, plausible_float(f) && !smallInt ? ValueType::Float : ValueType::Int32, 4));
            at += 4;
        }
    }
    return out;
}

std::string format_field(const StructField& f, std::span<const std::uint8_t> bytes) {
    if (bytes.size() < static_cast<std::size_t>(f.length) || f.length <= 0) return "??";
    if (f.pointer) {
        char buffer[24];
        std::snprintf(buffer, sizeof(buffer), "0x%016llX", static_cast<unsigned long long>(load<std::uint64_t>(bytes.data())));
        return buffer;
    }
    return format_value(f.type, std::as_bytes(bytes.subspan(0, static_cast<std::size_t>(f.length))));
}

std::span<const std::uint8_t> Snapshot::field_bytes(const StructField& f) const {
    if (f.offset < 0 || f.length <= 0 || static_cast<std::size_t>(f.end()) > bytes.size()) return {};
    for (std::int32_t i = f.offset; i < f.end(); ++i) {
        if (!readable[static_cast<std::size_t>(i)]) return {};
    }
    return {bytes.data() + f.offset, static_cast<std::size_t>(f.length)};
}

Snapshot take_snapshot(const Process& process, Address address, std::int32_t size) {
    Snapshot s;
    s.address = address;
    if (size <= 0) return s;
    s.bytes.assign(static_cast<std::size_t>(size), 0);
    s.readable.assign(static_cast<std::size_t>(size), false);
    // Page by page, so one unreadable page doesn't blank the rest.
    for (std::int32_t offset = 0; offset < size;) {
        const Address at = address + static_cast<Address>(offset);
        const auto chunk = static_cast<std::int32_t>(std::min<Address>(static_cast<Address>(size - offset), 0x1000 - (at & 0xFFF)));
        if (process.read(at, s.bytes.data() + offset, static_cast<std::size_t>(chunk)) == static_cast<std::size_t>(chunk)) {
            std::fill(s.readable.begin() + offset, s.readable.begin() + offset + chunk, true);
        }
        offset += chunk;
    }
    return s;
}

bool field_changed(const StructField& f, const Snapshot& a, const Snapshot& b) {
    const auto x = a.field_bytes(f);
    const auto y = b.field_bytes(f);
    if (x.empty() || y.empty()) return false;
    return !std::equal(x.begin(), x.end(), y.begin(), y.end());
}

std::vector<std::int32_t> changed_offsets(const Snapshot& a, const Snapshot& b, std::int32_t step) {
    std::vector<std::int32_t> out;
    if (step <= 0) step = 1;
    const auto size = static_cast<std::int32_t>(std::min(a.bytes.size(), b.bytes.size()));
    for (std::int32_t at = 0; at < size; at += step) {
        for (std::int32_t i = at; i < std::min(at + step, size); ++i) {
            const auto k = static_cast<std::size_t>(i);
            if (a.readable[k] && b.readable[k] && a.bytes[k] != b.bytes[k]) {
                out.push_back(at);
                break;
            }
        }
    }
    return out;
}

}  // namespace mmod
