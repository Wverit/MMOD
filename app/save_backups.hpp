#pragma once

#include <QDialog>
#include <QObject>
#include <QStringList>

class QFileSystemWatcher;
class QListWidget;
class QLabel;
class QTimer;

namespace mmod::app {

// Automatic save backups (Tools > Save backups): MMOD watches the save folders you choose while
// it's open, and a few seconds after a game writes to one, copies the whole folder to
// %LOCALAPPDATA%\MMOD\SaveBackups\<folder>\<date and time>. The newest kKeep copies are kept.
// Restoring puts a copy back (after backing up what's there now).
class SaveBackups final : public QObject {
    Q_OBJECT

public:
    static constexpr int kKeep = 20;
    static constexpr qint64 kMaxBytes = qint64{1} << 30;  // folders bigger than this aren't copied

    explicit SaveBackups(QObject* parent = nullptr);

    QStringList folders() const { return folders_; }
    bool addFolder(const QString& folder, QString* error = nullptr);
    void removeFolder(const QString& folder);

    // Where a folder's copies go; its copies, newest first (full paths).
    static QString backupRoot();
    QString backupsOf(const QString& folder) const;
    QStringList backups(const QString& folder) const;

    // Copies the folder now (if it changed since the last copy, unless `always`). The new copy's
    // path, or "" (with *error if it failed; empty *error if nothing changed).
    QString backUp(const QString& folder, bool always = false, QString* error = nullptr);
    // Puts a copy back into the folder, after backing up what's there now.
    bool restore(const QString& folder, const QString& backup, QString* error = nullptr);

    // Tests: how long to wait after the last change before copying (default 5 s).
    void setQuietTime(int ms);

signals:
    void backedUp(const QString& folder, const QString& copy);
    void logMessage(const QString& message);

private:
    void watch();
    void changed(const QString& path);
    QString folderOf(const QString& path) const;
    void store();

    QStringList folders_;
    QFileSystemWatcher* watcher_ = nullptr;
    QTimer* quiet_ = nullptr;
    QStringList pending_;
};

class SaveBackupsDialog final : public QDialog {
    Q_OBJECT

public:
    SaveBackupsDialog(SaveBackups& backups, QWidget* parent = nullptr);

private:
    void fill();
    void fillCopies();

    SaveBackups& backups_;
    QListWidget* folders_ = nullptr;
    QListWidget* copies_ = nullptr;
    QLabel* status_ = nullptr;
};

}  // namespace mmod::app
