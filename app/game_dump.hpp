#pragma once

#include <QMap>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <atomic>

namespace mmod::app {

// Copying a game's files out into a folder, readable (C# code as C# projects, and more kinds as
// MMOD learns them): MMOD-Dump.exe (in the dump folder next to MMOD.exe) reads the game's files on
// disk, never the running game, and a dump never writes into the game's folder. Needs the .NET
// runtime (8 or newer).
//
// Putting edited files back (putBackGameFiles) is the one thing that does write into a game's
// folder: the dumped files changed since the dump go back into the game file they came from (Godot 4
// games' packs so far), with the game's own file backed up first, outside its folder, and
// restoreGameFiles puts it back.

// What can be dumped, as MMOD-Dump names them.
const QStringList& dumpKinds();       // scripts, textures, models, audio, text, other
QString dumpKindLabel(const QString& kind);  // "C# code and scripts", "Textures (PNG)", …

QString dumpToolPath();
// Where a game's files are: the folder of the attached game's .exe.
QString gameFolderOf(const QString& exePath);

struct DumpRequest {
    QString game;    // the game's folder (or its .exe)
    QString output;  // where the files go
    QStringList kinds;
    bool allAssemblies = false;  // Unity Mono: also Unity's and .NET's own assemblies
};

struct DumpSummary {
    bool ok = false;
    QString error;   // why it stopped (when not ok)
    QString engine;  // e.g. "Unity (Mono)"
    QStringList notes;
    qint64 files = 0;
    qint64 bytes = 0;
    QMap<QString, qint64> perKind;  // files written of each kind
    QString text() const;           // a few lines for people (and agents)
};

// A dump running in the background (for the window): signals as it goes.
class GameDump : public QObject {
    Q_OBJECT
public:
    explicit GameDump(QObject* parent = nullptr);
    ~GameDump() override;

    bool start(const DumpRequest& request, QString* error);
    void cancel();
    bool running() const;
    const DumpSummary& summary() const { return summary_; }

signals:
    void engineFound(const QString& engine);
    void progress(int done, int total, const QString& what);
    void wrote(const QString& kind, const QString& file);
    void note(const QString& text);
    void finished(const mmod::app::DumpSummary& summary);

private:
    void readLines();
    void handle(const QString& line);

    QProcess process_;
    QByteArray pending_;
    DumpSummary summary_;
    bool cancelled_ = false;
};

// The same, waiting for it (any thread; for agents). `cancelled` is checked now and then.
DumpSummary dumpGame(const DumpRequest& request, const std::atomic<bool>* cancelled = nullptr, int timeoutMs = 60 * 60 * 1000);

// Putting a dump's edited files back into its game, and undoing that.
struct PutBackSummary {
    bool ok = false;
    QString error;
    QString game;          // the game's folder
    QStringList changed;   // dumped files (relative to the dump) that go (or went) back
    QStringList skipped;   // changed, but can't go back yet
    QStringList notes;
    int count = 0;         // put back, or (restore) game files put back
    QString text() const;  // for people and agents
};

// The game a dump folder was made from (its mmod-dump.json), or empty if it has none.
QString dumpedGameFolder(const QString& dumpFolder);
// Which of the dump's files were changed (dryRun), or puts them back. `game`: the game's folder, if
// it isn't where it was when dumped. Refused for games with anti-cheat files in their folder.
// Waits for it (any thread).
PutBackSummary putBackGameFiles(const QString& dumpFolder, const QString& game, bool dryRun);
// Puts back the game's own files that MMOD changed (waits; any thread).
PutBackSummary restoreGameFiles(const QString& game);

}  // namespace mmod::app
