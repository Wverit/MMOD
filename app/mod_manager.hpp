#pragma once

// Tools > Mods: switching mods on and off for any game, with the game's own files put back exactly.
//
// Each game gets a library in MMOD's local data folder (%LOCALAPPDATA%\MMOD\Mods\<game>-<id>, or
// MMOD_MODS_DIR): its mods (each a folder laid out as it goes into the game), the game's own files
// that a mod replaced (originals\), and state.json, which says which game file came from which mod
// and what MMOD wrote there. Switching a mod on copies its files into the game, after backing up
// the files it replaces; off puts those back and removes the files the mod added. A file the game
// (or someone) changed after MMOD wrote it is left alone and said. Every change is written to
// state.json before any game file is touched, so a change cut short (MMOD closed, a file locked)
// is undone the next time the game's mods are opened. Mods' files are only copied, never run.
// Games with anti-cheat files in their folder are left alone.

#include <QJsonObject>
#include <optional>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace mmod::app {

struct ModInfo {
    QString name;
    QString installTo;   // where in the game's folder its files go ("" = the game's top folder)
    bool enabled = false;
    int files = 0;
    qint64 bytes = 0;
};

// What a change did (or, checked first, would do), for people and agents.
struct ModChange {
    bool ok = false;
    QString error;
    QStringList added;      // game files the mod added (on) or that were removed (off)
    QStringList replaced;   // game files backed up and replaced (on) or put back (off)
    QStringList kept;       // off: changed since MMOD wrote them, so left as they are
    QStringList notes;
    QString text() const;
};

class ModLibrary {
public:
    // The game's folder (its top folder, where its .exe or its launcher is).
    explicit ModLibrary(const QString& gameFolder);

    // Where MMOD keeps all its mod libraries.
    static QString rootFolder();

    QString game() const { return game_; }
    QString folder() const { return folder_; }          // this game's library
    QString modFolder(const QString& mod) const;        // a mod's own files

    // Reads state.json and undoes a change that was cut short. False (with *error) if the game's
    // folder doesn't exist or the state can't be read.
    bool open(QString* error);
    // What open() undid, if anything (for the log).
    QStringList recovered() const { return recovered_; }

    QVector<ModInfo> mods() const;
    std::optional<ModInfo> mod(const QString& name) const;
    // A mod's files, relative to where it goes in the game.
    QStringList filesOf(const QString& name) const;

    // Adds a mod from a folder or a .zip (copied into the library; the game isn't touched).
    // `name`: empty for the folder's or zip's name. `installTo`: where in the game it goes. A zip
    // (or folder) with one folder in it named like the zip is unwrapped. Refused: names in use, a
    // place outside the game's folder, links, and archives that would write outside their folder.
    bool addMod(const QString& source, const QString& name, const QString& installTo, QString* error, QString* added = nullptr);
    // Removes a mod from the library (it must be off).
    bool removeMod(const QString& name, QString* error);
    // Where it goes in the game (it must be off).
    bool setInstallTo(const QString& name, const QString& installTo, QString* error);

    // Switches a mod on or off. dryRun: only says what would change. Switching on is refused when
    // another mod that's on has a file in the same place (the other mod is named), or the game has
    // anti-cheat.
    ModChange setEnabled(const QString& name, bool on, bool dryRun = false);
    // Every mod off, the game's own files back.
    ModChange allOff();

    // Which mod put this game file there (path relative to the game's folder), or "".
    QString ownerOf(const QString& gameRelative) const;

private:
    struct Record {
        QString mod;
        QString written;   // SHA-256 of what MMOD wrote
        QString original;  // SHA-256 of the game's own file it replaced ("" = there was none)
        bool pending = false;
    };
    struct Mod {
        QString name;
        QString installTo;
        bool enabled = false;
    };

    bool load(QString* error);
    bool save(QString* error) const;
    QString target(const QString& gameRelative) const;
    QString backup(const QString& gameRelative) const;
    bool insideGame(const QString& path) const;
    void undoPending();
    bool restoreRecord(const QString& rel, const Record& r, ModChange* change);
    void removeMadeFolders(const QString& mod);
    int indexOf(const QString& name) const;

    QString game_;
    QString folder_;
    QVector<Mod> mods_;
    QMap<QString, Record> files_;  // by game-relative path, lower case keys
    QMap<QString, QString> paths_; // lower case key -> the path as written
    QMap<QString, QString> dirs_;  // folders MMOD made in the game (as written) -> the mod they're for
    QStringList recovered_;
};

// "Folder/file.ext" -> cleaned, with forward slashes; "" if it's absolute or goes up out of its
// folder (".."), so it can't be used.
QString safeRelative(const QString& path);

}  // namespace mmod::app
