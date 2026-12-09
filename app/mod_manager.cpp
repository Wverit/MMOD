#include "mod_manager.hpp"

#include <mmod/core/helper.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>

namespace mmod::app {

namespace {

QString hashOf(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

bool validName(const QString& name) {
    static const QString bad = QStringLiteral("\\/:*?\"<>|");
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..") || name.size() > 120) return false;
    for (const QChar c : name) {
        if (bad.contains(c) || c.unicode() < 32) return false;
    }
    return !name.endsWith('.') && !name.endsWith(' ');
}

// Copies a file over whatever is there (its folder made first).
bool copyOver(const QString& from, const QString& to, QString* error) {
    QDir().mkpath(QFileInfo(to).absolutePath());
    if (QFileInfo::exists(to) && !QFile::remove(to)) {
        if (error) *error = QObject::tr("Can't replace %1 (is the game running, or the file read-only?)").arg(QDir::toNativeSeparators(to));
        return false;
    }
    if (!QFile::copy(from, to)) {
        if (error) *error = QObject::tr("Can't copy %1 to %2").arg(QDir::toNativeSeparators(from), QDir::toNativeSeparators(to));
        return false;
    }
    // A copy of a read-only file is read-only too; MMOD must be able to take it out again.
    QFile(to).setPermissions(QFile(to).permissions() | QFileDevice::WriteOwner | QFileDevice::WriteUser);
    return true;
}

// Every file under `folder` (relative, forward slashes). False if a link is among them.
bool listFiles(const QString& folder, QStringList* files, QString* link) {
    QDirIterator it(folder, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    const QDir base(folder);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        if (info.isSymLink() || info.isJunction() || info.isShortcut()) {
            if (link) *link = base.relativeFilePath(info.absoluteFilePath());
            return false;
        }
        if (info.isFile()) files->append(base.relativeFilePath(info.absoluteFilePath()));
    }
    std::sort(files->begin(), files->end(), [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
    return true;
}

bool copyTree(const QString& from, const QString& to, QString* error) {
    QStringList files;
    QString link;
    if (!listFiles(from, &files, &link)) {
        if (error) *error = QObject::tr("The mod has a link in it (%1); MMOD only copies plain files.").arg(link);
        return false;
    }
    if (files.isEmpty()) {
        if (error) *error = QObject::tr("There are no files in it.");
        return false;
    }
    for (const QString& f : files) {
        if (!copyOver(QDir(from).filePath(f), QDir(to).filePath(f), error)) return false;
    }
    return true;
}

}  // namespace

QString safeRelative(const QString& path) {
    QString p = path.trimmed();
    p.replace('\\', '/');
    if (p.isEmpty() || p == QLatin1String(".") || p == QLatin1String("/")) return {};
    if (p.startsWith('/') || (p.size() > 1 && p[1] == ':')) return {};
    p = QDir::cleanPath(p);
    if (p == QLatin1String("..") || p.startsWith(QLatin1String("../")) || p.contains(QLatin1String("/../"))) return {};
    if (p.contains(':')) return {};  // alternate data streams and drive letters
    return p;
}

QString ModChange::text() const {
    QStringList lines;
    if (!ok) lines << error;
    auto list = [&lines](const QString& what, const QStringList& files) {
        if (files.isEmpty()) return;
        const int shown = std::min<qsizetype>(files.size(), 30);
        QString line = what.arg(files.size()) + QStringLiteral(": ") + files.mid(0, shown).join(QStringLiteral(", "));
        if (files.size() > shown) line += QObject::tr(" and %1 more").arg(files.size() - shown);
        lines << line;
    };
    list(QObject::tr("%1 file(s) added"), added);
    list(QObject::tr("%1 of the game's own file(s) replaced or put back"), replaced);
    list(QObject::tr("%1 file(s) changed since MMOD wrote them, so left as they are"), kept);
    lines << notes;
    return lines.join('\n');
}

ModLibrary::ModLibrary(const QString& gameFolder) {
    game_ = QDir::cleanPath(QFileInfo(gameFolder.trimmed()).absoluteFilePath());
    const QByteArray id = QCryptographicHash::hash(game_.toLower().toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
    QString name = QFileInfo(game_).fileName();
    if (!validName(name)) name = QStringLiteral("Game");
    folder_ = QDir(rootFolder()).filePath(name + '-' + QString::fromLatin1(id));
}

QString ModLibrary::rootFolder() {
    const QString custom = qEnvironmentVariable("MMOD_MODS_DIR");
    if (!custom.isEmpty()) return custom;
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("MMOD/Mods"));
}

QString ModLibrary::modFolder(const QString& mod) const { return QDir(folder_).filePath(QStringLiteral("mods/") + mod); }
QString ModLibrary::target(const QString& rel) const { return QDir(game_).filePath(rel); }
QString ModLibrary::backup(const QString& rel) const { return QDir(folder_).filePath(QStringLiteral("originals/") + rel); }

int ModLibrary::indexOf(const QString& name) const {
    for (int i = 0; i < mods_.size(); ++i) {
        if (mods_[i].name.compare(name, Qt::CaseInsensitive) == 0) return i;
    }
    return -1;
}

bool ModLibrary::insideGame(const QString& path) const {
    // The nearest folder that exists, through any links, must still be inside the game's folder.
    QString at = QFileInfo(path).absolutePath();
    while (!at.isEmpty() && !QFileInfo(at).exists()) {
        const QString up = QFileInfo(at).absolutePath();
        if (up == at) break;
        at = up;
    }
    const QString real = QFileInfo(at).canonicalFilePath();
    const QString game = QFileInfo(game_).canonicalFilePath();
    if (real.isEmpty() || game.isEmpty()) return false;
    return real.compare(game, Qt::CaseInsensitive) == 0 || real.startsWith(game + '/', Qt::CaseInsensitive);
}

bool ModLibrary::open(QString* error) {
    if (!QFileInfo(game_).isDir()) {
        if (error) *error = QObject::tr("%1 isn't a folder: pick the game's folder.").arg(QDir::toNativeSeparators(game_));
        return false;
    }
    if (!load(error)) return false;
    recovered_.clear();
    undoPending();
    return true;
}

bool ModLibrary::load(QString* error) {
    mods_.clear();
    files_.clear();
    paths_.clear();
    dirs_.clear();
    QFile file(QDir(folder_).filePath(QStringLiteral("state.json")));
    if (!file.exists()) return true;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QObject::tr("Can't read %1: %2").arg(QDir::toNativeSeparators(file.fileName()), file.errorString());
        return false;
    }
    QJsonParseError parse;
    const QJsonObject root = QJsonDocument::fromJson(file.readAll(), &parse).object();
    if (parse.error != QJsonParseError::NoError) {
        if (error) *error = QObject::tr("%1 is damaged: %2").arg(QDir::toNativeSeparators(file.fileName()), parse.errorString());
        return false;
    }
    for (const auto v : root.value("mods").toArray()) {
        const QJsonObject o = v.toObject();
        mods_.append({o.value("name").toString(), o.value("installTo").toString(), o.value("enabled").toBool()});
    }
    for (const auto v : root.value("files").toArray()) {
        const QJsonObject o = v.toObject();
        const QString path = safeRelative(o.value("path").toString());
        if (path.isEmpty()) continue;
        files_.insert(path.toLower(), {o.value("mod").toString(), o.value("written").toString(), o.value("original").toString(),
                                       o.value("pending").toBool()});
        paths_.insert(path.toLower(), path);
    }
    for (const auto v : root.value("dirs").toArray()) {
        const QJsonObject o = v.toObject();
        const QString path = safeRelative(o.value("path").toString());
        if (!path.isEmpty()) dirs_.insert(path, o.value("mod").toString());
    }
    return true;
}

bool ModLibrary::save(QString* error) const {
    QJsonArray mods, files, dirs;
    for (const Mod& m : mods_) mods.append(QJsonObject{{"name", m.name}, {"installTo", m.installTo}, {"enabled", m.enabled}});
    for (auto it = files_.constBegin(); it != files_.constEnd(); ++it) {
        QJsonObject o{{"path", paths_.value(it.key())}, {"mod", it->mod}, {"written", it->written}, {"original", it->original}};
        if (it->pending) o.insert("pending", true);
        files.append(o);
    }
    for (auto it = dirs_.constBegin(); it != dirs_.constEnd(); ++it) dirs.append(QJsonObject{{"path", it.key()}, {"mod", it.value()}});
    QDir().mkpath(folder_);
    QSaveFile file(QDir(folder_).filePath(QStringLiteral("state.json")));
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = QObject::tr("Can't write %1: %2").arg(QDir::toNativeSeparators(file.fileName()), file.errorString());
        return false;
    }
    file.write(QJsonDocument(QJsonObject{{"game", QDir::toNativeSeparators(game_)}, {"mods", mods}, {"files", files}, {"dirs", dirs}})
                   .toJson());
    if (!file.commit()) {
        if (error) *error = QObject::tr("Can't write %1: %2").arg(QDir::toNativeSeparators(file.fileName()), file.errorString());
        return false;
    }
    return true;
}

QVector<ModInfo> ModLibrary::mods() const {
    QVector<ModInfo> out;
    for (const Mod& m : mods_) {
        ModInfo info{m.name, m.installTo, m.enabled};
        QStringList files;
        listFiles(modFolder(m.name), &files, nullptr);
        info.files = static_cast<int>(files.size());
        for (const QString& f : files) info.bytes += QFileInfo(QDir(modFolder(m.name)).filePath(f)).size();
        out.append(info);
    }
    return out;
}

std::optional<ModInfo> ModLibrary::mod(const QString& name) const {
    for (const ModInfo& m : mods()) {
        if (m.name.compare(name, Qt::CaseInsensitive) == 0) return m;
    }
    return std::nullopt;
}

QStringList ModLibrary::filesOf(const QString& name) const {
    QStringList files;
    listFiles(modFolder(name), &files, nullptr);
    return files;
}

QString ModLibrary::ownerOf(const QString& gameRelative) const {
    const auto it = files_.constFind(safeRelative(gameRelative).toLower());
    return it == files_.constEnd() ? QString() : it->mod;
}

bool ModLibrary::addMod(const QString& source, const QString& name, const QString& installTo, QString* error, QString* added) {
    const QFileInfo src(source.trimmed());
    if (!src.exists()) {
        if (error) *error = QObject::tr("%1 doesn't exist.").arg(QDir::toNativeSeparators(source));
        return false;
    }
    const bool zip = src.isFile();
    if (zip && src.suffix().compare(QLatin1String("zip"), Qt::CaseInsensitive) != 0) {
        if (error) *error = QObject::tr("Pick a mod's folder or a .zip file (other archives: unpack it first).");
        return false;
    }
    const QString base = zip ? src.completeBaseName() : src.fileName();
    const QString modName = name.trimmed().isEmpty() ? base.trimmed() : name.trimmed();
    if (!validName(modName)) {
        if (error) *error = QObject::tr("\"%1\" can't be a mod's name (it becomes a folder's name).").arg(modName);
        return false;
    }
    if (indexOf(modName) >= 0) {
        if (error) *error = QObject::tr("There's already a mod called \"%1\".").arg(modName);
        return false;
    }
    QString into = installTo.trimmed();
    if (!into.isEmpty()) {
        into = safeRelative(into);
        if (into.isEmpty() || !insideGame(target(into + QStringLiteral("/x")))) {
            if (error) *error = QObject::tr("\"%1\" isn't a place inside the game's folder.").arg(installTo);
            return false;
        }
    }
    QDir().mkpath(folder_);
    QTemporaryDir staging(QDir(folder_).filePath(QStringLiteral("adding-XXXXXX")));
    if (!staging.isValid()) {
        if (error) *error = QObject::tr("Can't make a folder in %1.").arg(QDir::toNativeSeparators(folder_));
        return false;
    }
    QString from = src.absoluteFilePath();
    if (zip) {
        // Windows' own tar unpacks zips, and refuses entries that would land outside the folder.
        QProcess tar;
        const QString exe = QDir(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"))).filePath(QStringLiteral("System32/tar.exe"));
        tar.start(exe, {QStringLiteral("-xf"), QDir::toNativeSeparators(from), QStringLiteral("-C"), QDir::toNativeSeparators(staging.path())});
        if (!tar.waitForFinished(10 * 60 * 1000) || tar.exitStatus() != QProcess::NormalExit || tar.exitCode() != 0) {
            if (error) {
                *error = QObject::tr("Couldn't unpack %1: %2")
                             .arg(QDir::toNativeSeparators(from),
                                  QString::fromLocal8Bit(tar.readAllStandardError()).trimmed().left(400) + tar.errorString());
            }
            return false;
        }
        from = staging.path();
    }
    // One folder named like the mod, with everything inside: that folder's contents are the mod.
    {
        const QStringList entries = QDir(from).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        if (entries.size() == 1 && QFileInfo(QDir(from).filePath(entries[0])).isDir() &&
            (base.startsWith(entries[0], Qt::CaseInsensitive) || modName.startsWith(entries[0], Qt::CaseInsensitive))) {
            from = QDir(from).filePath(entries[0]);
        }
    }
    const QString dest = modFolder(modName);
    if (QFileInfo::exists(dest)) QDir(dest).removeRecursively();
    if (!copyTree(from, dest, error)) {
        QDir(dest).removeRecursively();
        return false;
    }
    mods_.append({modName, into, false});
    if (!save(error)) {
        mods_.removeLast();
        QDir(dest).removeRecursively();
        return false;
    }
    if (added) *added = modName;
    return true;
}

bool ModLibrary::removeMod(const QString& name, QString* error) {
    const int i = indexOf(name);
    if (i < 0) {
        if (error) *error = QObject::tr("There's no mod called \"%1\".").arg(name);
        return false;
    }
    if (mods_[i].enabled) {
        if (error) *error = QObject::tr("Switch \"%1\" off first.").arg(mods_[i].name);
        return false;
    }
    const QString folder = modFolder(mods_[i].name);
    const Mod removed = mods_.takeAt(i);
    if (!save(error)) {
        mods_.insert(i, removed);
        return false;
    }
    QDir(folder).removeRecursively();
    return true;
}

bool ModLibrary::setInstallTo(const QString& name, const QString& installTo, QString* error) {
    const int i = indexOf(name);
    if (i < 0) {
        if (error) *error = QObject::tr("There's no mod called \"%1\".").arg(name);
        return false;
    }
    if (mods_[i].enabled) {
        if (error) *error = QObject::tr("Switch \"%1\" off first.").arg(mods_[i].name);
        return false;
    }
    QString into = installTo.trimmed();
    if (!into.isEmpty()) {
        into = safeRelative(into);
        if (into.isEmpty() || !insideGame(target(into + QStringLiteral("/x")))) {
            if (error) *error = QObject::tr("\"%1\" isn't a place inside the game's folder.").arg(installTo);
            return false;
        }
    }
    const QString before = mods_[i].installTo;
    mods_[i].installTo = into;
    if (!save(error)) {
        mods_[i].installTo = before;
        return false;
    }
    return true;
}

bool ModLibrary::restoreRecord(const QString& rel, const Record& r, ModChange* change) {
    const QString at = target(rel);
    const QString now = hashOf(at);
    const QString saved = backup(rel);
    if (now == r.written || (now.isEmpty() && r.pending)) {
        if (!r.original.isEmpty()) {
            if (QFileInfo::exists(saved)) {
                QString e;
                if (!copyOver(saved, at, &e)) {
                    change->notes << e;
                    return false;
                }
                change->replaced << rel;
            } else if (!now.isEmpty()) {
                // Cut short before the game's own file was backed up: it was never replaced.
                change->notes << QObject::tr("%1: the game's own file wasn't backed up, so it's left as it is.").arg(rel);
                change->kept << rel;
            }
        } else if (!now.isEmpty()) {
            if (!QFile::remove(at)) {
                change->notes << QObject::tr("Can't remove %1 (is the game running?)").arg(QDir::toNativeSeparators(at));
                return false;
            }
            change->added << rel;
        }
    } else if (!r.original.isEmpty() && now == r.original) {
        // Already the game's own (put back before, then cut short).
    } else if (r.pending && now.isEmpty() && r.original.isEmpty()) {
        // Never written.
    } else {
        change->kept << rel;
    }
    QFile::remove(saved);
    return true;
}

void ModLibrary::removeMadeFolders(const QString& mod) {
    QStringList made;
    for (auto it = dirs_.constBegin(); it != dirs_.constEnd(); ++it) {
        if (it.value().compare(mod, Qt::CaseInsensitive) == 0) made << it.key();
    }
    // Deepest first, and only if empty.
    std::sort(made.begin(), made.end(), [](const QString& a, const QString& b) { return a.count('/') > b.count('/'); });
    for (const QString& d : made) {
        QDir(game_).rmdir(d);
        dirs_.remove(d);
    }
}

void ModLibrary::undoPending() {
    QStringList keys;
    for (auto it = files_.constBegin(); it != files_.constEnd(); ++it) {
        if (it->pending) keys << it.key();
    }
    if (keys.isEmpty()) return;
    ModChange change;
    QStringList mods;
    for (const QString& k : keys) {
        const Record r = files_.value(k);
        if (!mods.contains(r.mod)) mods << r.mod;
        if (restoreRecord(paths_.value(k), r, &change)) {
            files_.remove(k);
            paths_.remove(k);
        }
    }
    for (const QString& m : mods) {
        bool any = false;
        for (const Record& r : files_) any = any || r.mod.compare(m, Qt::CaseInsensitive) == 0;
        if (!any) removeMadeFolders(m);
    }
    save(nullptr);
    recovered_ << QObject::tr("Switching on %1 was cut short, so it was undone.").arg(mods.join(QStringLiteral(", ")));
    if (!change.text().isEmpty()) recovered_ << change.text();
}

ModChange ModLibrary::setEnabled(const QString& name, bool on, bool dryRun) {
    ModChange change;
    const int i = indexOf(name);
    if (i < 0) {
        change.error = QObject::tr("There's no mod called \"%1\".").arg(name);
        return change;
    }
    Mod& mod = mods_[i];
    if (!on) {
        QStringList keys;
        for (auto it = files_.constBegin(); it != files_.constEnd(); ++it) {
            if (it->mod.compare(mod.name, Qt::CaseInsensitive) == 0) keys << it.key();
        }
        if (dryRun) {
            for (const QString& k : keys) {
                const Record r = files_.value(k);
                const QString now = hashOf(target(paths_.value(k)));
                if (now != r.written) change.kept << paths_.value(k);
                else (r.original.isEmpty() ? change.added : change.replaced) << paths_.value(k);
            }
            change.ok = true;
            return change;
        }
        bool failed = false;
        for (const QString& k : keys) {
            if (restoreRecord(paths_.value(k), files_.value(k), &change)) {
                files_.remove(k);
                paths_.remove(k);
            } else {
                failed = true;
            }
        }
        if (failed) {
            change.error = QObject::tr("Some of \"%1\"'s files couldn't be taken out (is the game running?). Close the game and "
                                       "switch it off again.").arg(mod.name);
            save(nullptr);
            return change;
        }
        removeMadeFolders(mod.name);
        mod.enabled = false;
        QString e;
        if (!save(&e)) change.notes << e;
        change.ok = true;
        if (!change.kept.isEmpty()) {
            change.notes << QObject::tr("Files changed since the mod went in (a game update, or another tool) were kept: check "
                                        "the game still starts, or have the game's launcher check its files.");
        }
        return change;
    }

    if (mod.enabled) {
        change.ok = true;
        change.notes << QObject::tr("\"%1\" is already on.").arg(mod.name);
        return change;
    }
    // Games with anti-cheat: their files aren't changed (checked before anything is written).
    const auto findings = mmod::detect_anti_cheat_files(QDir(game_).filePath(QStringLiteral("game.exe")).toStdWString(), 0);
    if (!findings.empty()) {
        QStringList found;
        for (const auto& f : findings) found << QString::fromStdString(f.evidence);
        change.error = QObject::tr("This game has anti-cheat (%1), so MMOD doesn't change its files.").arg(found.join(QStringLiteral("; ")));
        return change;
    }
    QStringList files;
    QString link;
    if (!listFiles(modFolder(mod.name), &files, &link)) {
        change.error = QObject::tr("The mod has a link in it (%1); MMOD only copies plain files.").arg(link);
        return change;
    }
    if (files.isEmpty()) {
        change.error = QObject::tr("\"%1\" has no files.").arg(mod.name);
        return change;
    }
    struct Step {
        QString rel;     // in the game
        QString from;    // in the library
        bool replaces = false;
    };
    QVector<Step> steps;
    QStringList conflicts;
    for (const QString& f : files) {
        const QString rel = safeRelative(mod.installTo.isEmpty() ? f : mod.installTo + '/' + f);
        if (rel.isEmpty() || !insideGame(target(rel))) {
            change.error = QObject::tr("%1 would go outside the game's folder.").arg(f);
            return change;
        }
        if (files_.contains(rel.toLower())) {
            conflicts << QObject::tr("%1 (from \"%2\")").arg(rel, files_.value(rel.toLower()).mod);
            continue;
        }
        const QFileInfo there(target(rel));
        if (there.isDir()) {
            change.error = QObject::tr("%1 is a folder in the game, not a file.").arg(rel);
            return change;
        }
        steps.append({rel, QDir(modFolder(mod.name)).filePath(f), there.exists()});
        (there.exists() ? change.replaced : change.added) << rel;
    }
    if (!conflicts.isEmpty()) {
        change.added.clear();
        change.replaced.clear();
        change.error = QObject::tr("Another mod that's on has files in the same places: %1. Switch it off first.")
                           .arg(conflicts.mid(0, 10).join(QStringLiteral(", ")) +
                                (conflicts.size() > 10 ? QObject::tr(" and %1 more").arg(conflicts.size() - 10) : QString()));
        return change;
    }
    if (dryRun) {
        change.ok = true;
        return change;
    }
    // The folders the mod needs that the game doesn't have (taken out again when it's switched off).
    QStringList made;
    for (const Step& s : steps) {
        QString d = QFileInfo(s.rel).path();
        while (!d.isEmpty() && d != QLatin1String(".") && !QFileInfo(target(d)).exists() && !made.contains(d)) {
            made << d;
            d = QFileInfo(d).path();
        }
    }
    // Written down first: if this is cut short, the next open() undoes it.
    for (const Step& s : steps) {
        files_.insert(s.rel.toLower(), {mod.name, hashOf(s.from), s.replaces ? hashOf(target(s.rel)) : QString(), true});
        paths_.insert(s.rel.toLower(), s.rel);
    }
    for (const QString& d : made) dirs_.insert(d, mod.name);
    QString e;
    if (!save(&e)) {
        for (const Step& s : steps) {
            files_.remove(s.rel.toLower());
            paths_.remove(s.rel.toLower());
        }
        for (const QString& d : made) dirs_.remove(d);
        change.error = e;
        return change;
    }
    for (const Step& s : steps) {
        bool done = true;
        if (s.replaces) done = copyOver(target(s.rel), backup(s.rel), &e);
        if (done) done = copyOver(s.from, target(s.rel), &e);
        if (!done) {
            undoPending();
            recovered_.clear();
            change.added.clear();
            change.replaced.clear();
            change.error = e + QObject::tr(" Nothing was changed (what was already copied was taken out again).");
            return change;
        }
    }
    for (const Step& s : steps) files_[s.rel.toLower()].pending = false;
    mod.enabled = true;
    if (!save(&e)) change.notes << e;
    change.ok = true;
    return change;
}

ModChange ModLibrary::allOff() {
    ModChange all;
    all.ok = true;
    for (const Mod& m : QVector<Mod>(mods_)) {
        if (!m.enabled) continue;
        const ModChange one = setEnabled(m.name, false);
        all.added << one.added;
        all.replaced << one.replaced;
        all.kept << one.kept;
        all.notes << one.notes;
        if (!one.ok) {
            all.ok = false;
            all.error = one.error;
        }
    }
    return all;
}

}  // namespace mmod::app
