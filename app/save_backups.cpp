#include "save_backups.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace mmod::app {
namespace {

// What a folder holds now (names, sizes, times), to tell whether it changed since the last copy.
QString fingerprint(const QString& folder, qint64* bytes) {
    QCryptographicHash hash(QCryptographicHash::Sha1);
    *bytes = 0;
    QStringList lines;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo f = it.fileInfo();
        *bytes += f.size();
        lines << QStringLiteral("%1|%2|%3").arg(QDir(folder).relativeFilePath(f.filePath())).arg(f.size())
                     .arg(f.lastModified().toMSecsSinceEpoch());
    }
    lines.sort();
    hash.addData(lines.join(QLatin1Char('\n')).toUtf8());
    return QString::fromLatin1(hash.result().toHex());
}

bool copyFolder(const QString& from, const QString& to, QString* error) {
    QDirIterator it(from, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QString target = QDir(to).filePath(QDir(from).relativeFilePath(it.filePath()));
        QDir().mkpath(QFileInfo(target).absolutePath());
        QFile::remove(target);
        if (!QFile::copy(it.filePath(), target)) {
            if (error) *error = QObject::tr("Couldn't copy %1.").arg(QDir::toNativeSeparators(it.filePath()));
            return false;
        }
    }
    return true;
}

}  // namespace

SaveBackups::SaveBackups(QObject* parent) : QObject(parent) {
    folders_ = QSettings().value("saveBackups/folders").toStringList();
    watcher_ = new QFileSystemWatcher(this);
    quiet_ = new QTimer(this);
    quiet_->setSingleShot(true);
    quiet_->setInterval(5000);
    connect(watcher_, &QFileSystemWatcher::directoryChanged, this, &SaveBackups::changed);
    connect(watcher_, &QFileSystemWatcher::fileChanged, this, &SaveBackups::changed);
    connect(quiet_, &QTimer::timeout, this, [this] {
        const QStringList folders = pending_;
        pending_.clear();
        for (const auto& f : folders) {
            QString error;
            const QString copy = backUp(f, false, &error);
            if (!copy.isEmpty()) emit logMessage(tr("Backed up %1.").arg(QDir::toNativeSeparators(f)));
            else if (!error.isEmpty()) emit logMessage(tr("Couldn't back up %1: %2").arg(QDir::toNativeSeparators(f), error));
        }
    });
    watch();
}

void SaveBackups::setQuietTime(int ms) {
    quiet_->setInterval(ms);
}

QString SaveBackups::backupRoot() {
    const QString override = qEnvironmentVariable("MMOD_SAVE_BACKUPS_DIR");  // the tests'
    if (!override.isEmpty()) return override;
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("MMOD/SaveBackups"));
}

QString SaveBackups::backupsOf(const QString& folder) const {
    // Named after the folder, with a short hash of its path (two games may both use "Saves").
    const QString path = QDir::cleanPath(QFileInfo(folder).absoluteFilePath()).toLower();
    const QString tag = QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
    return QDir(backupRoot()).filePath(QFileInfo(folder).fileName() + QLatin1Char('-') + tag);
}

QStringList SaveBackups::backups(const QString& folder) const {
    QDir dir(backupsOf(folder));
    QStringList out;
    for (const auto& name : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed)) out << dir.filePath(name);
    return out;
}

void SaveBackups::store() {
    QSettings().setValue("saveBackups/folders", folders_);
    watch();
}

bool SaveBackups::addFolder(const QString& folder, QString* error) {
    const QString f = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
    if (!QFileInfo(f).isDir()) {
        if (error) *error = tr("%1 isn't a folder.").arg(QDir::toNativeSeparators(f));
        return false;
    }
    qint64 bytes = 0;
    fingerprint(f, &bytes);
    if (bytes > kMaxBytes) {
        if (error) *error = tr("That folder holds over 1 GB; that's not a save folder MMOD should copy every time.");
        return false;
    }
    if (!folders_.contains(f, Qt::CaseInsensitive)) folders_ << f;
    store();
    QString why;
    backUp(f, true, &why);  // a first copy right away
    return true;
}

void SaveBackups::removeFolder(const QString& folder) {
    folders_.removeAll(folder);
    store();
}

void SaveBackups::watch() {
    if (!watcher_->directories().isEmpty()) watcher_->removePaths(watcher_->directories());
    if (!watcher_->files().isEmpty()) watcher_->removePaths(watcher_->files());
    for (const auto& f : folders_) {
        QStringList paths{f};
        QDirIterator it(f, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext() && paths.size() < 200) paths << it.next();
        QDirIterator files(f, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (files.hasNext() && paths.size() < 800) paths << files.next();
        watcher_->addPaths(paths);
    }
}

QString SaveBackups::folderOf(const QString& path) const {
    const QString p = QDir::cleanPath(path);
    for (const auto& f : folders_) {
        if (p.compare(f, Qt::CaseInsensitive) == 0 || p.startsWith(f + QLatin1Char('/'), Qt::CaseInsensitive)) return f;
    }
    return {};
}

void SaveBackups::changed(const QString& path) {
    const QString folder = folderOf(path);
    if (folder.isEmpty()) return;
    if (!pending_.contains(folder)) pending_ << folder;
    quiet_->start();  // wait until the game has finished writing
    QTimer::singleShot(0, this, &SaveBackups::watch);  // new files and folders get watched too
}

QString SaveBackups::backUp(const QString& folder, bool always, QString* error) {
    if (error) error->clear();
    qint64 bytes = 0;
    const QString now = fingerprint(folder, &bytes);
    if (bytes > kMaxBytes) {
        if (error) *error = tr("the folder holds over 1 GB");
        return {};
    }
    QSettings settings;
    const QString key = QStringLiteral("saveBackups/last/") + QString(QCryptographicHash::hash(folder.toLower().toUtf8(),
                                                                                                 QCryptographicHash::Sha1).toHex());
    if (!always && settings.value(key).toString() == now) return {};  // nothing changed
    // Named by when it was made; two in the same millisecond (a restore right after a copy) get a
    // number, so the first isn't overwritten.
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss-zzz"));
    QString copy = QDir(backupsOf(folder)).filePath(stamp);
    for (int n = 2; QFileInfo::exists(copy); ++n) copy = QDir(backupsOf(folder)).filePath(stamp + QStringLiteral("-%1").arg(n));
    if (!QDir().mkpath(copy) || !copyFolder(folder, copy, error)) {
        QDir(copy).removeRecursively();
        return {};
    }
    settings.setValue(key, now);
    // Keep the newest kKeep.
    const QStringList all = backups(folder);
    for (int i = kKeep; i < all.size(); ++i) QDir(all[i]).removeRecursively();
    emit backedUp(folder, copy);
    return copy;
}

bool SaveBackups::restore(const QString& folder, const QString& backup, QString* error) {
    if (!QFileInfo(backup).isDir()) {
        if (error) *error = tr("That copy isn't there any more.");
        return false;
    }
    QString why;
    backUp(folder, true, &why);  // what's there now, first
    if (!why.isEmpty()) {
        if (error) *error = tr("Couldn't back up the folder first (%1), so nothing was put back.").arg(why);
        return false;
    }
    // The folder becomes exactly the copy.
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (!QFileInfo::exists(QDir(backup).filePath(QDir(folder).relativeFilePath(path)))) QFile::remove(path);
    }
    if (!copyFolder(backup, folder, error)) return false;
    emit logMessage(tr("Put %1 back in %2.").arg(QFileInfo(backup).fileName(), QDir::toNativeSeparators(folder)));
    return true;
}

// ---- The dialog ----

SaveBackupsDialog::SaveBackupsDialog(SaveBackups& backups, QWidget* parent) : QDialog(parent), backups_(backups) {
    setObjectName(QStringLiteral("saveBackupsDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Save backups"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("While MMOD is open it watches these folders, and a few seconds after a game saves into "
                                "one, copies it (the newest %1 copies are kept). Pick a game's save folder, often in "
                                "Documents, Saved Games or AppData.").arg(SaveBackups::kKeep));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    folders_ = new QListWidget;
    folders_->setObjectName(QStringLiteral("saveBackupFolders"));
    layout->addWidget(folders_);
    auto* folderButtons = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add a folder…"));
    auto* remove = new QPushButton(tr("Stop watching"));
    auto* now = new QPushButton(tr("Back up now"));
    folderButtons->addWidget(add);
    folderButtons->addWidget(remove);
    folderButtons->addStretch();
    folderButtons->addWidget(now);
    layout->addLayout(folderButtons);
    layout->addWidget(new QLabel(tr("Copies (newest first):")));
    copies_ = new QListWidget;
    copies_->setObjectName(QStringLiteral("saveBackupCopies"));
    layout->addWidget(copies_, 1);
    auto* copyButtons = new QHBoxLayout;
    auto* restore = new QPushButton(tr("Put this copy back…"));
    auto* open = new QPushButton(tr("Open the copies' folder"));
    copyButtons->addWidget(restore);
    copyButtons->addStretch();
    copyButtons->addWidget(open);
    layout->addLayout(copyButtons);
    status_ = new QLabel;
    status_->setWordWrap(true);
    layout->addWidget(status_);

    auto current = [this] { return folders_->currentItem() ? folders_->currentItem()->data(Qt::UserRole).toString() : QString(); };
    connect(folders_, &QListWidget::currentRowChanged, this, &SaveBackupsDialog::fillCopies);
    connect(add, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("A game's save folder"));
        if (folder.isEmpty()) return;
        QString error;
        if (!backups_.addFolder(folder, &error)) QMessageBox::warning(this, windowTitle(), error);
        fill();
    });
    connect(remove, &QPushButton::clicked, this, [this, current] {
        if (current().isEmpty()) return;
        backups_.removeFolder(current());
        fill();
    });
    connect(now, &QPushButton::clicked, this, [this, current] {
        if (current().isEmpty()) return;
        QString error;
        const QString copy = backups_.backUp(current(), true, &error);
        status_->setText(copy.isEmpty() ? error : tr("Copied."));
        fillCopies();
    });
    connect(restore, &QPushButton::clicked, this, [this, current] {
        if (current().isEmpty() || !copies_->currentItem()) return;
        const QString copy = copies_->currentItem()->data(Qt::UserRole).toString();
        if (QMessageBox::question(this, windowTitle(),
                                  tr("Put the copy from %1 back into %2?\n\nClose the game (or go to its main menu) first: "
                                     "a running game may save over it. What's there now is backed up before.")
                                      .arg(copies_->currentItem()->text(), QDir::toNativeSeparators(current()))) != QMessageBox::Yes) {
            return;
        }
        QString error;
        status_->setText(backups_.restore(current(), copy, &error) ? tr("Put back.") : error);
        fillCopies();
    });
    connect(open, &QPushButton::clicked, this, [this, current] {
        const QString dir = current().isEmpty() ? SaveBackups::backupRoot() : backups_.backupsOf(current());
        QDir().mkpath(dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });
    fill();
    resize(620, 520);
}

void SaveBackupsDialog::fill() {
    folders_->clear();
    for (const auto& f : backups_.folders()) {
        auto* item = new QListWidgetItem(QDir::toNativeSeparators(f));
        item->setData(Qt::UserRole, f);
        folders_->addItem(item);
    }
    if (folders_->count()) folders_->setCurrentRow(0);
    fillCopies();
}

void SaveBackupsDialog::fillCopies() {
    copies_->clear();
    if (!folders_->currentItem()) return;
    for (const auto& c : backups_.backups(folders_->currentItem()->data(Qt::UserRole).toString())) {
        auto* item = new QListWidgetItem(QFileInfo(c).fileName());
        item->setData(Qt::UserRole, c);
        copies_->addItem(item);
    }
}

}  // namespace mmod::app
