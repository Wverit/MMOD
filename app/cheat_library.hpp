#pragma once

#include <QDialog>
#include <QList>
#include <QString>

class QListWidget;
class QPlainTextEdit;

namespace mmod::app {

// Ready-made Lua cheats: MMOD's own (for Unreal games, using only what every Unreal character has),
// and the user's .lua files in their Cheats folder (a "-- name:", "-- hotkey:" and "-- description:"
// line each, all optional). They go into the Scripts tab, and into trainers (export_trainer).
struct LibraryCheat {
    QString name;
    QString description;
    QString hotkey;   // e.g. "F5"; empty: none
    QString script;   // Lua: runs when switched on; onDisable() when switched off
    bool builtIn = false;
    QString file;     // the user's own: where it is
};

// The library: MMOD's own cheats, then the user's (sorted by name).
QList<LibraryCheat> cheatLibrary();
// The user's Cheats folder (%APPDATA%\MMOD\Cheats; MMOD_CHEATS_DIR in tests), made if it's not there.
QString cheatLibraryFolder();
// A cheat from a .lua file's text (its name from `fallbackName` unless a "-- name:" line gives one).
LibraryCheat cheatFromLua(const QString& text, const QString& fallbackName);

// Scripts tab > Cheat library…: the cheats, each one's script, and adding it to the Scripts tab
// (where it's switched on and off, and saved with the project).
class CheatLibraryDialog final : public QDialog {
    Q_OBJECT

public:
    explicit CheatLibraryDialog(QWidget* parent = nullptr);
    void reload();

signals:
    void addRequested(const QString& name, const QString& script, bool turnOn);

private:
    QListWidget* list_ = nullptr;
    QPlainTextEdit* preview_ = nullptr;
    QList<LibraryCheat> cheats_;
};

}  // namespace mmod::app
