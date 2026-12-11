// Reading a Unity game's Resources list from its files, on small files written here in Unity's
// format (version 22, as Unity 2022 writes them, and 21 with its 32-bit offsets).

#include <catch2/catch_test_macros.hpp>

#include <mmod/core/unity_resources.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <tuple>
#include <vector>

namespace {

struct Bytes {
    std::vector<unsigned char> d;
    void le(std::uint64_t v, int n) {
        for (int i = 0; i < n; ++i) d.push_back(static_cast<unsigned char>(v >> (8 * i)));
    }
    void be(std::uint64_t v, int n) {
        for (int i = n - 1; i >= 0; --i) d.push_back(static_cast<unsigned char>(v >> (8 * i)));
    }
    void text(const std::string& s) {
        d.insert(d.end(), s.begin(), s.end());
        d.push_back(0);
    }
    void align() {
        while (d.size() % 4) d.push_back(0);
    }
};

struct Object {
    std::int64_t pathId;
    int classId;
    std::vector<unsigned char> data;
};

// A serialized file: its types (class IDs), objects and the other files it names.
std::vector<unsigned char> serialized(std::uint32_t version, const std::vector<Object>& objects, const std::vector<std::string>& externals) {
    std::vector<int> types;
    for (const auto& o : objects) {
        if (std::find(types.begin(), types.end(), o.classId) == types.end()) types.push_back(o.classId);
    }
    const std::size_t headerSize = version >= 22 ? 48 : 20;
    Bytes m;  // the metadata, after the header
    m.text("2022.3.1f1");
    m.le(19, 4);  // Windows
    m.d.push_back(0);  // no type trees
    m.le(types.size(), 4);
    for (const int t : types) {
        m.le(static_cast<std::uint32_t>(t), 4);
        m.d.push_back(0);
        m.le(0xFFFF, 2);
        if (t == 114) m.d.insert(m.d.end(), 16, 0);
        m.d.insert(m.d.end(), 16, 0);
    }
    m.le(objects.size(), 4);
    std::vector<std::size_t> offsetAt;
    for (const auto& o : objects) {
        while ((headerSize + m.d.size()) % 4) m.d.push_back(0);
        m.le(static_cast<std::uint64_t>(o.pathId), 8);
        offsetAt.push_back(m.d.size());
        m.le(0, version >= 22 ? 8 : 4);
        m.le(o.data.size(), 4);
        m.le(static_cast<std::uint32_t>(std::find(types.begin(), types.end(), o.classId) - types.begin()), 4);
    }
    m.le(0, 4);  // script types
    m.le(externals.size(), 4);
    for (const auto& e : externals) {
        m.text("");
        m.d.insert(m.d.end(), 16, 0);
        m.le(0, 4);
        m.text(e);
    }
    m.le(0, 4);  // ref types
    m.text("");  // user information
    const std::size_t dataOffset = (headerSize + m.d.size() + 15) / 16 * 16;
    std::size_t at = 0;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        for (int b = 0; b < (version >= 22 ? 8 : 4); ++b) m.d[offsetAt[i] + static_cast<std::size_t>(b)] = static_cast<unsigned char>(at >> (8 * b));
        at += (objects[i].data.size() + 7) / 8 * 8;
    }
    Bytes f;
    if (version >= 22) {
        f.be(0, 4);
        f.be(0, 4);
        f.be(version, 4);
        f.be(0, 4);
        f.d.push_back(0);  // little-endian
        f.d.insert(f.d.end(), 3, 0);
        f.be(m.d.size(), 4);
        f.be(dataOffset + at, 8);
        f.be(dataOffset, 8);
        f.be(0, 8);
    } else {
        f.be(m.d.size(), 4);
        f.be(dataOffset + at, 4);
        f.be(version, 4);
        f.be(dataOffset, 4);
        f.d.push_back(0);
        f.d.insert(f.d.end(), 3, 0);
    }
    f.d.insert(f.d.end(), m.d.begin(), m.d.end());
    f.d.resize(dataOffset, 0);
    for (const auto& o : objects) {
        f.d.insert(f.d.end(), o.data.begin(), o.data.end());
        f.d.resize((f.d.size() + 7) / 8 * 8, 0);
    }
    return f.d;
}

// A ResourceManager's container: (path, fileID, pathID) for each.
std::vector<unsigned char> container(const std::vector<std::tuple<std::string, int, std::int64_t>>& entries) {
    Bytes b;
    b.le(entries.size(), 4);
    for (const auto& [path, file, id] : entries) {
        b.le(path.size(), 4);
        b.d.insert(b.d.end(), path.begin(), path.end());
        b.align();
        b.le(static_cast<std::uint32_t>(file), 4);
        b.le(static_cast<std::uint64_t>(id), 8);
    }
    b.le(0, 4);  // dependent assets
    return b.d;
}

void write(const std::filesystem::path& file, const std::vector<unsigned char>& bytes) {
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

}  // namespace

TEST_CASE("Unity: the prefabs in a game's Resources folders, read from its files") {
    for (const std::uint32_t version : {22u, 21u}) {
        const auto folder = std::filesystem::temp_directory_path() / ("mmod-unity-resources-" + std::to_string(version)) / "Game_Data";
        std::filesystem::remove_all(folder.parent_path());
        std::filesystem::create_directories(folder);
        // globalgamemanagers: the ResourceManager (class 147) listing a prefab and a texture in
        // resources.assets (file 2), a prefab in the same file (0), and one in a file that's missing.
        const auto list = container({{"props/crate", 2, 7},
                                     {"textures/wood", 2, 8},
                                     {"ui/menu", 0, 3},
                                     {"props/barrel", 2, 9},
                                     {"elsewhere/lost", 3, 1}});
        write(folder / "globalgamemanagers",
              serialized(version, {{1, 141, {0, 0, 0, 0}}, {2, 147, list}, {3, 1, {1, 2, 3, 4}}},
                         {"globalgamemanagers.assets", "resources.assets", "missing.assets"}));
        write(folder / "resources.assets", serialized(version, {{7, 1, {9}}, {8, 28, {9}}, {9, 1, {9}}}, {}));
        std::string error;
        const auto paths = mmod::unity::resource_prefabs(folder, &error);
        INFO("version " << version << ": " << error);
        CHECK(error.empty());
        CHECK(paths == std::vector<std::string>{"props/barrel", "props/crate", "ui/menu"});  // sorted; GameObjects only
        std::filesystem::remove_all(folder.parent_path());
    }
    // A folder without the files: said so.
    std::string error;
    CHECK(mmod::unity::resource_prefabs(std::filesystem::temp_directory_path() / "mmod-no-such-game_Data", &error).empty());
    CHECK_FALSE(error.empty());
    CHECK(mmod::unity::data_folder(L"C:/Games/My Game/My Game.exe") == std::filesystem::path(L"C:/Games/My Game/My Game_Data"));
}
