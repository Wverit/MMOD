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
// disk, never the running game, and never writes into the game's folder. Needs the .NET runtime
// (8 or newer).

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

}  // namespace mmod::app
