#pragma once

#include <QString>
#include <QStringList>

#include <atomic>
#include <cstdint>
#include <functional>

namespace mmod::mono {
class Client;
}

namespace mmod::app {

// Outlines of a Unity game's C# classes, read from the running game through MMOD's helper (after
// connecting in the Unity tab): each class with its fields (and where they are in an object) and its
// methods' names and parameters, as .cs files. IL2CPP games keep only machine code, so this is the
// most there is of their C#; method bodies are left out (each says where its compiled code is, for
// the Decompile tab). Written into <folder>/<assembly>/<namespace>/<class>.cs.
struct OutlineSummary {
    bool ok = false;
    QString error;
    int assemblies = 0;
    int classes = 0;
    int files = 0;
    QStringList notes;
    QString text() const;
};

// `codeBase`: where GameAssembly.dll is loaded (IL2CPP), so code addresses are given relative to it
// (they stay the same each time the game starts); 0 leaves them out. `allAssemblies`: also Unity's
// and .NET's own. `progress(done, total, what)` and `cancelled` may be empty.
OutlineSummary writeClassOutlines(mmod::mono::Client& client, const QString& folder, std::uint64_t codeBase,
                                  bool allAssemblies, const std::atomic<bool>* cancelled = nullptr,
                                  const std::function<void(int, int, const QString&)>& progress = {});

// The same for the game `pid`, which MMOD must be connected to already (Unity tab, mono_connect),
// from any thread: it uses its own connection to MMOD's helper in the game, with the same names.
OutlineSummary writeClassOutlinesOf(std::uint32_t pid, const QString& folder, bool allAssemblies,
                                    const std::atomic<bool>* cancelled = nullptr,
                                    const std::function<void(int, int, const QString&)>& progress = {});

// Whether an assembly comes with Unity or .NET rather than the game (left out unless all are wanted).
bool isEngineAssembly(const QString& name);

}  // namespace mmod::app
