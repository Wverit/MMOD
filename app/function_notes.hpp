#pragma once

#include <QJsonArray>
#include <QObject>
#include <QString>

#include <atomic>
#include <map>
#include <mutex>
#include <optional>

#include <mmod/core/process.hpp>

namespace mmod::app {

// A name and a note you gave a function.
struct FunctionNote {
    QString name;  // e.g. "DrainHunger"
    QString note;  // free text, e.g. "runs 50x a second; hunger -1 each time"
};

// The names and notes given to functions, saved with the project ("functions" section). Shared by
// the window, agents and Lua. Functions are keyed so the names survive game restarts and match
// between the game and its files on disk:
//   "Game.exe+1A2B0"                 code in a module (or in that module's file opened from disk)
//   "csharp:Namespace.Class.Method"  a C# method of a Unity game
//   "0x1F2A3B4C5D0"                  anything else (valid until the game restarts)
class FunctionNotes final : public QObject {
    Q_OBJECT
public:
    static FunctionNotes& instance();

    // The key for the function starting at `address` in the game.
    static QString keyFor(const mmod::Process& process, const mmod::ModuleMap& modules, mmod::Address address);
    // The key for an RVA in a module's file (the same as in the game).
    static QString keyForFile(const QString& fileName, std::uint32_t rva);

    std::optional<FunctionNote> find(const QString& key) const;
    // An empty name and note removes the entry.
    void set(const QString& key, const FunctionNote& note);
    int count() const;
    // Goes up with every change (to tell whether names known earlier are still current).
    int version() const { return version_; }

    QJsonArray toJson() const;
    void fromJson(const QJsonArray& array);
    void clear();

signals:
    void changed();

private:
    mutable std::mutex lock_;
    std::map<QString, FunctionNote> notes_;
    std::atomic<int> version_{0};
};

}  // namespace mmod::app
