#include "game_dump.hpp"

#include "mmod/core/helper.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>

#include <functional>

namespace mmod::app {

const QStringList& dumpKinds() {
    static const QStringList kinds{QStringLiteral("scripts"), QStringLiteral("textures"), QStringLiteral("models"),
                                   QStringLiteral("audio"),   QStringLiteral("text"),     QStringLiteral("other")};
    return kinds;
}

QString dumpKindLabel(const QString& kind) {
    if (kind == QLatin1String("scripts")) return QObject::tr("C# code and scripts");
    if (kind == QLatin1String("textures")) return QObject::tr("Textures and images (PNG)");
    if (kind == QLatin1String("models")) return QObject::tr("3D models");
    if (kind == QLatin1String("audio")) return QObject::tr("Sounds and music");
    if (kind == QLatin1String("text")) return QObject::tr("Text and data files");
    if (kind == QLatin1String("other")) return QObject::tr("Fonts, videos and other files");
    return kind;
}

QString dumpToolPath() {
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("dump/MMOD-Dump.exe"));
}

QString gameFolderOf(const QString& exePath) {
    return exePath.isEmpty() ? QString() : QDir::toNativeSeparators(QFileInfo(exePath).absolutePath());
}

QString DumpSummary::text() const {
    QStringList lines;
    if (!ok) {
        lines << error;
    } else {
        QStringList counts;
        for (auto it = perKind.begin(); it != perKind.end(); ++it) {
            counts << QStringLiteral("%1 %2").arg(it.value()).arg(dumpKindLabel(it.key()));
        }
        lines << QObject::tr("%1: %2 files written (%3)%4")
                     .arg(engine.isEmpty() ? QObject::tr("The game") : engine)
                     .arg(files)
                     .arg(QLocale().formattedDataSize(bytes))
                     .arg(counts.isEmpty() ? QString() : QStringLiteral(": ") + counts.join(QStringLiteral(", ")));
    }
    lines << notes;
    return lines.join('\n');
}

namespace {

QStringList arguments(const DumpRequest& request) {
    QStringList args{request.game, request.output};
    if (!request.kinds.isEmpty()) args << QStringLiteral("--kinds") << request.kinds.join(',');
    if (request.allAssemblies) args << QStringLiteral("--all-assemblies");
    return args;
}

// The .NET host's own message when no suitable runtime is installed reads better as ours.
QString explain(const QString& err, int exitCode) {
    if (err.contains(QStringLiteral("install")) && err.contains(QStringLiteral(".NET"))) {
        return QObject::tr("Dumping needs the .NET runtime (8 or newer): https://dotnet.microsoft.com/download/dotnet");
    }
    return err.isEmpty() ? QObject::tr("MMOD-Dump.exe failed (exit code %1).").arg(exitCode) : err;
}

// One line from MMOD-Dump into the summary; what it was, for signals.
enum class LineKind { Engine, Progress, Wrote, Note, Done, Other };
struct Parsed {
    LineKind kind = LineKind::Other;
    QString a, b;
    int done = 0, total = 0;
};

Parsed parse(const QString& line, DumpSummary* summary) {
    Parsed p;
    const QString word = line.section(' ', 0, 0);
    const QString rest = line.section(' ', 1);
    if (word == QLatin1String("engine")) {
        p.kind = LineKind::Engine;
        p.a = summary->engine = rest;
    } else if (word == QLatin1String("progress")) {
        p.kind = LineKind::Progress;
        p.done = rest.section(' ', 0, 0).toInt();
        p.total = rest.section(' ', 1, 1).toInt();
        p.a = rest.section(' ', 2);
    } else if (word == QLatin1String("wrote")) {
        p.kind = LineKind::Wrote;
        p.a = rest.section(' ', 0, 0);
        p.b = rest.section(' ', 1);
        ++summary->perKind[p.a];
    } else if (word == QLatin1String("note")) {
        p.kind = LineKind::Note;
        p.a = rest;
        summary->notes << rest;
    } else if (word == QLatin1String("done")) {
        p.kind = LineKind::Done;
        summary->files = rest.section(' ', 0, 0).toLongLong();
        summary->bytes = rest.section(' ', 1, 1).toLongLong();
    }
    return p;
}

bool checkTool(QString* error) {
    if (QFileInfo::exists(dumpToolPath())) return true;
    *error = QObject::tr("Dumping isn't part of this build of MMOD (dump\\MMOD-Dump.exe is missing; it's built when the "
                         ".NET SDK is installed).");
    return false;
}

}  // namespace

GameDump::GameDump(QObject* parent) : QObject(parent) {
    process_.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&process_, &QProcess::readyReadStandardOutput, this, &GameDump::readLines);
    connect(&process_, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        readLines();
        if (!pending_.isEmpty()) handle(QString::fromUtf8(pending_).trimmed());
        pending_.clear();
        const QString err = QString::fromUtf8(process_.readAllStandardError()).trimmed();
        summary_.ok = !cancelled_ && status == QProcess::NormalExit && exitCode == 0;
        if (cancelled_) summary_.error = tr("Stopped. What was written so far is still in the folder.");
        else if (!summary_.ok) summary_.error = explain(err, exitCode);
        emit finished(summary_);
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        summary_.ok = false;
        summary_.error = tr("MMOD-Dump.exe couldn't be started: %1").arg(process_.errorString());
        emit finished(summary_);
    });
}

GameDump::~GameDump() {
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(3000);
    }
}

bool GameDump::start(const DumpRequest& request, QString* error) {
    if (running()) {
        *error = tr("A dump is already running.");
        return false;
    }
    if (!checkTool(error)) return false;
    summary_ = {};
    pending_.clear();
    cancelled_ = false;
    process_.start(dumpToolPath(), arguments(request));
    return true;
}

void GameDump::cancel() {
    if (!running()) return;
    cancelled_ = true;
    process_.kill();
}

bool GameDump::running() const { return process_.state() != QProcess::NotRunning; }

void GameDump::readLines() {
    pending_ += process_.readAllStandardOutput();
    qsizetype end;
    while ((end = pending_.indexOf('\n')) >= 0) {
        const QString line = QString::fromUtf8(pending_.left(end)).trimmed();
        pending_.remove(0, end + 1);
        if (!line.isEmpty()) handle(line);
    }
}

void GameDump::handle(const QString& line) {
    const Parsed p = parse(line, &summary_);
    switch (p.kind) {
        case LineKind::Engine: emit engineFound(p.a); break;
        case LineKind::Progress: emit progress(p.done, p.total, p.a); break;
        case LineKind::Wrote: emit wrote(p.a, p.b); break;
        case LineKind::Note: emit note(p.a); break;
        default: break;
    }
}

namespace {

// Runs MMOD-Dump.exe with `args` and waits, each line of its output to `line`. Returns whether it
// finished well; `error` says why not (`stopped`: cancelled or out of time).
bool runTool(const QStringList& args, const std::function<void(const QString&)>& line, const std::atomic<bool>* cancelled,
             int timeoutMs, QString* error, bool* stopped) {
    *stopped = false;
    if (!checkTool(error)) return false;
    QProcess p;
    p.start(dumpToolPath(), args);
    if (!p.waitForStarted(10000)) {
        *error = QObject::tr("MMOD-Dump.exe couldn't be started: %1").arg(p.errorString());
        return false;
    }
    QByteArray pending;
    auto drain = [&] {
        pending += p.readAllStandardOutput();
        qsizetype end;
        while ((end = pending.indexOf('\n')) >= 0) {
            line(QString::fromUtf8(pending.left(end)).trimmed());
            pending.remove(0, end + 1);
        }
    };
    QElapsedTimer clock;
    clock.start();
    while (p.state() != QProcess::NotRunning) {
        p.waitForReadyRead(200);
        drain();
        if ((cancelled && cancelled->load()) || clock.elapsed() > timeoutMs) {
            *stopped = true;
            p.kill();
            p.waitForFinished(5000);
            break;
        }
    }
    drain();
    if (!pending.isEmpty()) line(QString::fromUtf8(pending).trimmed());
    const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
    const bool ok = !*stopped && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    if (!ok && !*stopped) *error = explain(err, p.exitCode());
    return ok;
}

}  // namespace

DumpSummary dumpGame(const DumpRequest& request, const std::atomic<bool>* cancelled, int timeoutMs) {
    DumpSummary summary;
    bool stopped = false;
    summary.ok = runTool(arguments(request), [&](const QString& line) { parse(line, &summary); }, cancelled, timeoutMs,
                         &summary.error, &stopped);
    if (stopped) summary.error = QObject::tr("The dump was stopped (cancelled or took over %1 minutes); what was written "
                                             "so far is still in the folder.").arg(timeoutMs / 60000);
    return summary;
}

QString PutBackSummary::text() const {
    QStringList lines;
    if (!ok) lines << error;
    if (!changed.isEmpty()) {
        lines << QObject::tr("Changed since the dump: %1").arg(changed.join(QStringLiteral(", ")));
    }
    if (!skipped.isEmpty()) lines << QObject::tr("Can't go back yet: %1").arg(skipped.join(QStringLiteral(", ")));
    lines << notes;
    return lines.join('\n');
}

QString dumpedGameFolder(const QString& dumpFolder) {
    QFile file(QDir(dumpFolder).filePath(QStringLiteral("mmod-dump.json")));
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QDir::toNativeSeparators(QJsonDocument::fromJson(file.readAll()).object().value("game").toString());
}

namespace {

PutBackSummary runChange(const QStringList& args) {
    PutBackSummary summary;
    bool stopped = false;
    summary.ok = runTool(
        args,
        [&](const QString& line) {
            const QString word = line.section(' ', 0, 0);
            const QString rest = line.section(' ', 1);
            if (word == QLatin1String("change")) summary.changed << rest;
            else if (word == QLatin1String("skip")) summary.skipped << rest;
            else if (word == QLatin1String("note")) summary.notes << rest;
            else if (word == QLatin1String("done")) summary.count = rest.section(' ', 0, 0).toInt();
        },
        nullptr, 60 * 60 * 1000, &summary.error, &stopped);
    if (stopped) summary.error = QObject::tr("MMOD-Dump.exe took over an hour and was stopped.");
    return summary;
}

}  // namespace

PutBackSummary putBackGameFiles(const QString& dumpFolder, const QString& game, bool dryRun) {
    PutBackSummary summary;
    summary.game = game.isEmpty() ? dumpedGameFolder(dumpFolder) : QDir::toNativeSeparators(QFileInfo(game).absoluteFilePath());
    if (summary.game.isEmpty()) {
        summary.error = QObject::tr("%1 has no mmod-dump.json in it: pick a folder MMOD dumped a game's files into (dumps from "
                                    "before MMOD could put files back don't have one; dump the game again).")
                            .arg(QDir::toNativeSeparators(dumpFolder));
        return summary;
    }
    if (!dryRun) {
        // Games with anti-cheat: their files aren't changed (the check runs before anything is written).
        // The game's folder is its top folder, so nothing above it is looked at.
        const auto findings = mmod::detect_anti_cheat_files(QDir(summary.game).filePath(QStringLiteral("game.exe")).toStdWString(), 0);
        if (!findings.empty()) {
            QStringList found;
            for (const auto& f : findings) found << QString::fromStdString(f.evidence);
            summary.error = QObject::tr("This game has anti-cheat (%1), so MMOD doesn't change its files.").arg(found.join(QStringLiteral("; ")));
            return summary;
        }
    }
    QStringList args{QStringLiteral("--put-back"), QDir::toNativeSeparators(dumpFolder)};
    if (!game.isEmpty()) args << QStringLiteral("--game") << summary.game;
    if (dryRun) args << QStringLiteral("--dry-run");
    const QString where = summary.game;
    summary = runChange(args);
    summary.game = where;
    return summary;
}

PutBackSummary restoreGameFiles(const QString& game) {
    const QString where = QDir::toNativeSeparators(QFileInfo(game).absoluteFilePath());
    PutBackSummary summary = runChange({QStringLiteral("--restore"), where});
    summary.game = where;
    return summary;
}

}  // namespace mmod::app
