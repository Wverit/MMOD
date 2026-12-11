#include "mmod/core/unity_resources.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>

namespace mmod::unity {

namespace {

constexpr int kGameObject = 1;
constexpr int kMonoBehaviour = 114;
constexpr int kResourceManager = 147;

// Reads numbers in the file's byte order, with bounds checks (a short file fails, never overruns).
struct Cursor {
    const std::vector<unsigned char>& d;
    std::size_t p = 0;
    bool little = true;
    bool ok = true;

    bool need(std::size_t n) {
        if (!ok || p + n > d.size()) ok = false;
        return ok;
    }
    std::uint64_t number(int bytes, bool littleOrder) {
        if (!need(static_cast<std::size_t>(bytes))) return 0;
        std::uint64_t v = 0;
        for (int i = 0; i < bytes; ++i) {
            const std::uint64_t b = d[p + static_cast<std::size_t>(i)];
            v |= littleOrder ? b << (8 * i) : b << (8 * (bytes - 1 - i));
        }
        p += static_cast<std::size_t>(bytes);
        return v;
    }
    std::uint32_t u32() { return static_cast<std::uint32_t>(number(4, little)); }
    std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
    std::int16_t i16() { return static_cast<std::int16_t>(number(2, little)); }
    std::int64_t i64() { return static_cast<std::int64_t>(number(8, little)); }
    std::uint32_t big32() { return static_cast<std::uint32_t>(number(4, false)); }
    std::uint64_t big64() { return number(8, false); }
    void skip(std::size_t n) {
        if (need(n)) p += n;
    }
    void align4() { p = (p + 3) & ~std::size_t{3}; }
    std::string cstring() {
        const auto end = std::find(d.begin() + static_cast<std::ptrdiff_t>(std::min(p, d.size())), d.end(), 0);
        if (end == d.end()) {
            ok = false;
            return {};
        }
        std::string s(d.begin() + static_cast<std::ptrdiff_t>(p), end);
        p = static_cast<std::size_t>(end - d.begin()) + 1;
        return s;
    }
};

std::vector<unsigned char> readRange(const std::filesystem::path& file, std::uint64_t offset, std::size_t size) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    in.seekg(static_cast<std::streamoff>(offset));
    std::vector<unsigned char> out(size);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    out.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
    return out;
}

// A serialized file's header and metadata (not its objects' data), read from disk.
std::vector<unsigned char> readStart(const std::filesystem::path& file) {
    auto head = readRange(file, 0, 64);
    if (head.size() < 48) return {};
    Cursor c{head};
    c.skip(8);
    const std::uint32_t version = c.big32();
    std::uint64_t metadata = 0;
    std::uint64_t start = 0;
    if (version >= 22) {
        c.p = 20;
        metadata = c.big32();
        c.skip(8);  // file size
        start = 48;
    } else {
        c.p = 0;
        metadata = c.big32();
        start = 20;
    }
    if (metadata == 0 || metadata > (256u << 20)) return {};
    return readRange(file, 0, static_cast<std::size_t>(start + metadata));
}

}  // namespace

std::filesystem::path data_folder(const std::filesystem::path& exe) {
    return exe.parent_path() / (exe.stem().wstring() + L"_Data");
}

bool read_serialized(const std::vector<unsigned char>& start, SerializedFile* out, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    Cursor c{start};
    c.skip(8);
    const std::uint32_t version = c.big32();
    std::uint64_t dataOffset = 0;
    if (version >= 22) {
        c.p = 16;
        c.little = c.number(1, true) == 0;
        c.p = 20;
        c.skip(4 + 8);  // metadata size, file size
        dataOffset = c.big64();
        c.p = 48;
    } else {
        c.p = 12;
        dataOffset = c.big32();
        c.little = c.number(1, true) == 0;
        c.p = 20;
    }
    if (!c.ok || version < 17 || version > 22) {
        return fail("This game's files are in a Unity format MMOD doesn't read (version " + std::to_string(version) + ").");
    }
    c.cstring();  // the Unity version
    c.skip(4);    // the platform
    const bool typeTrees = c.number(1, true) != 0;
    std::vector<int> types;
    const std::int32_t typeCount = c.i32();
    for (std::int32_t i = 0; c.ok && i < typeCount && i < 100000; ++i) {
        const std::int32_t classId = c.i32();
        c.skip(1);  // stripped
        c.i16();    // script type index
        if (classId == kMonoBehaviour) c.skip(16);  // the script's ID
        c.skip(16);                                // the type's hash
        if (typeTrees) {
            const std::int32_t nodes = c.i32();
            const std::int32_t strings = c.i32();
            if (nodes < 0 || strings < 0) return fail("A Unity file's types can't be read.");
            c.skip(static_cast<std::size_t>(nodes) * (version >= 19 ? 32u : 24u) + static_cast<std::size_t>(strings));
            if (version >= 21) {
                const std::int32_t deps = c.i32();
                c.skip(static_cast<std::size_t>(std::max(deps, 0)) * 4u);
            }
        }
        types.push_back(classId);
    }
    const std::int32_t objectCount = c.i32();
    for (std::int32_t i = 0; c.ok && i < objectCount && i < 10000000; ++i) {
        c.align4();
        SerializedObject o;
        o.path_id = c.i64();
        const std::uint64_t at = version >= 22 ? static_cast<std::uint64_t>(c.i64()) : c.u32();
        o.offset = dataOffset + at;
        o.size = c.u32();
        const std::int32_t type = c.i32();
        o.class_id = type >= 0 && static_cast<std::size_t>(type) < types.size() ? types[static_cast<std::size_t>(type)] : -1;
        out->objects.push_back(o);
    }
    const std::int32_t scripts = c.i32();
    for (std::int32_t i = 0; c.ok && i < scripts && i < 1000000; ++i) {
        c.skip(4);
        c.align4();
        c.skip(8);
    }
    const std::int32_t externals = c.i32();
    for (std::int32_t i = 0; c.ok && i < externals && i < 100000; ++i) {
        c.cstring();  // (empty)
        c.skip(16 + 4);
        out->externals.push_back(c.cstring());
    }
    if (!c.ok) return fail("A Unity file ended early (it may be damaged, or in a layout MMOD doesn't read).");
    return true;
}

std::vector<std::string> resource_prefabs(const std::filesystem::path& folder, std::string* error) {
    if (error) error->clear();
    const auto managers = folder / L"globalgamemanagers";
    SerializedFile main;
    const auto start = readStart(managers);
    if (start.empty()) {
        if (error) *error = "This game's globalgamemanagers file can't be read (is it a Unity game?).";
        return {};
    }
    if (!read_serialized(start, &main, error)) return {};
    const auto rm = std::find_if(main.objects.begin(), main.objects.end(),
                                 [](const SerializedObject& o) { return o.class_id == kResourceManager; });
    if (rm == main.objects.end()) return {};  // no Resources folders
    const auto data = readRange(managers, rm->offset, rm->size);
    Cursor c{data};
    c.little = true;  // object data in games: little-endian
    const std::int32_t count = c.i32();
    struct Entry {
        std::string path;
        std::int32_t file;
        std::int64_t pathId;
    };
    std::vector<Entry> entries;
    for (std::int32_t i = 0; c.ok && i < count && i < 1000000; ++i) {
        const std::int32_t length = c.i32();
        if (length < 0 || !c.need(static_cast<std::size_t>(length))) break;
        std::string path(data.begin() + static_cast<std::ptrdiff_t>(c.p), data.begin() + static_cast<std::ptrdiff_t>(c.p) + length);
        c.p += static_cast<std::size_t>(length);
        c.align4();
        const std::int32_t file = c.i32();
        const std::int64_t pathId = c.i64();
        if (c.ok) entries.push_back({std::move(path), file, pathId});
    }
    // Which class each one is: from the object table of the file it's in.
    std::map<std::int32_t, std::map<std::int64_t, int>> classes;  // file ID -> path ID -> class
    auto classOf = [&](std::int32_t file, std::int64_t pathId) {
        auto it = classes.find(file);
        if (it == classes.end()) {
            std::map<std::int64_t, int> table;
            SerializedFile other;
            const SerializedFile* from = file == 0 ? &main : nullptr;
            if (file > 0 && static_cast<std::size_t>(file) <= main.externals.size()) {
                // Only files in the game's own folder ("resources.assets", "sharedassets0.assets").
                const std::filesystem::path name = std::filesystem::path(main.externals[static_cast<std::size_t>(file) - 1]).filename();
                std::string ignored;
                if (read_serialized(readStart(folder / name), &other, &ignored)) from = &other;
            }
            if (from) {
                for (const auto& o : from->objects) table[o.path_id] = o.class_id;
            }
            it = classes.emplace(file, std::move(table)).first;
        }
        const auto found = it->second.find(pathId);
        return found == it->second.end() ? -1 : found->second;
    };
    std::vector<std::string> out;
    for (const auto& e : entries) {
        if (classOf(e.file, e.pathId) == kGameObject) out.push_back(e.path);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

}  // namespace mmod::unity
