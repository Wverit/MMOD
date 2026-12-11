#pragma once

// Unity games: what the game keeps in its Resources folders, read from its files (nothing is
// loaded). Unity lists every Resources path in its ResourceManager (in globalgamemanagers), each
// with the asset it names; Resources.Load(path) loads one while the game runs.
//
// The files are Unity's serialized files (format 17 to 22: Unity 5.5 to 6), usually without type
// trees in games; only the parts needed here are read: the object table (which object is which
// class, where its data is), the list of other files, and the ResourceManager's container.

#include <filesystem>
#include <string>
#include <vector>

namespace mmod::unity {

// The game's data folder: "<folder of the EXE>/<EXE name>_Data".
std::filesystem::path data_folder(const std::filesystem::path& exe);

// The Resources paths of every prefab (GameObject) the game has, as Resources.Load takes them
// ("items/crate"), sorted. Empty with *error when the files can't be read (an *error of "" with
// no paths: the game has none).
std::vector<std::string> resource_prefabs(const std::filesystem::path& data_folder, std::string* error);

// One object in a serialized file's table, and the files its fileIDs name.
struct SerializedObject {
    long long path_id = 0;
    int class_id = 0;
    unsigned long long offset = 0;  // in the file
    unsigned size = 0;
};
struct SerializedFile {
    std::vector<SerializedObject> objects;
    std::vector<std::string> externals;  // the files fileIDs 1, 2, ... name
};
// The object table and external files from a serialized file's start (header and metadata).
bool read_serialized(const std::vector<unsigned char>& start, SerializedFile* out, std::string* error);

}  // namespace mmod::unity
