#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QList>
#include <QMap>

#include <cstdint>
#include <functional>

#include <mmod/core/trainer.hpp>

#include "address_list.hpp"
#include "scripts_panel.hpp"

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace mmod::app {

class AddressListModel;

// File > Export trainer: picks which address list entries (kept at a value) and scripts go into a
// standalone trainer, with their hotkeys, and writes it (a copy of MMOD-Trainer.exe with the
// cheats added; see mmod/core/trainer.hpp).
class ExportTrainerDialog final : public QDialog {
    Q_OBJECT

public:
    ExportTrainerDialog(const AddressListModel& entries, const QList<ScriptsPanel::Script>& scripts,
                        const QString& processName, QWidget* parent = nullptr);

    // The trainer as chosen so far; nullopt (and *error) if something can't be used.
    std::optional<mmod::trainer::Spec> spec(QString* error) const;
    // Writes the trainer to `path`. False with *error otherwise.
    bool exportTo(const QString& path, QString* error) const;

    // Where MMOD-Trainer.exe is (next to MMOD.exe).
    static QString runtimePath();

    // What the chosen scripts use that a trainer can't do (C# paths, the address list, the
    // speedhack, ...), one line each; empty if nothing.
    QStringList unsupported() const;

    // Ready-made cheats (Add a ready-made cheat…), as Lua cheats whose onDisable undoes them:
    // a console command (and the one that turns it off), fly (optionally through walls), and
    // teleporting the player to a spot. Unreal games.
    void addConsoleCheat(const QString& name, const QString& command, const QString& offCommand);
    void addFlyCheat(bool throughWalls);
    void addTeleportCheat(const QString& name, double x, double y, double z, const QString& level = QString());

    // What the Combine…, Separate and Choices… buttons do (the tests call these directly).
    // combine() gives the value rows one name, so they become one cheat (with the first row's
    // hotkey); separate() gives them back their own names.
    bool combine(const QList<int>& rows, const QString& name, QString* error);
    void separate(const QList<int>& rows);
    // Choices for the cheat that starts at value row `row` (see cheatRows()): their labels and,
    // for each, one value per row of the cheat. Empty labels: no choices.
    bool setChoices(int row, const QStringList& labels, const QList<QStringList>& values, QString* error);
    // The ticked value rows that make up the cheat starting at `row`, in order (empty if `row`
    // isn't the first of one).
    QList<int> cheatRows(int row) const;

    // A game function cheat (Unity games): runs `method` each time it's switched on. With one
    // set of arguments it just runs; with several (each with a label) people pick one in the
    // trainer's Setting dropdown. `row` >= 0 replaces that game function row; returns the row.
    struct GameFunction {
        QString name;
        QString method;               // Namespace.Class:Method
        QStringList labels;           // one per set of arguments (unused with just one)
        QList<QStringList> arguments; // the sets of arguments, each as long as the others
        QString on;                   // the object, for methods that aren't static (a mono: path)
    };
    int setGameFunction(const GameFunction& function, int row = -1);
    // The game, for "Try it" in the game function editor (0: not attached).
    void setGame(std::uint32_t pid) { pid_ = pid; }

    // Everything set up in the dialog (title, what's ticked, names, values, hotkeys, Put back, Can
    // change, choices and game functions), kept in the project so the next export starts from it.
    // Rows are matched by what they are (an address list entry by its address and type, a script
    // by its name); settings for rows that are gone are dropped.
    QJsonObject settings() const;
    void applySettings(const QJsonObject& settings);

private:
    void exportClicked();
    void updateButtons();
    void editChoices();
    void editGameFunction();
    QList<int> selectedRows() const;
    QString rowKey(int row) const;  // what a row is, for settings(): "" for game functions

    struct Row {
        enum class Kind { Value, AutoAssembler, Lua, Call } kind = Kind::Value;
        int entry = -1;  // address list row (Value)
        ScriptsPanel::Script script;
        QString ownName;  // the name it came with (Separate gives it back)
        GameFunction function;  // Call
        bool readyMade = false;  // Lua made by Add a ready-made cheat (kept in the settings)
    };
    // Adds a row to the table (and rows_).
    std::function<void(const Row&, const QString& name, const QString& kind, const QString& value, bool include,
                       const QString& problem)>
        addRow_;
    int nextKey_ = 1;
    QStringList valueNames_;  // value rows sharing a name become one cheat: only the first gets a hotkey
    std::uint32_t pid_ = 0;
    struct Choices {
        QList<int> rows;  // the cheat's rows when they were made: they no longer fit if that changes
        QStringList labels;
        QList<QStringList> values;  // per choice, one text per row
    };
    QMap<int, Choices> choices_;  // by the cheat's first row
    QPushButton* combineButton_ = nullptr;
    QPushButton* separateButton_ = nullptr;
    QPushButton* choicesButton_ = nullptr;
    QPushButton* functionButton_ = nullptr;
    QString processName_;
    void addLuaCheat(const QString& name, const QString& script);
    QList<AddressEntry> entries_;  // copied: the address list may change while the dialog is open
    QList<Row> rows_;
    QLineEdit* title_ = nullptr;
    QLineEdit* process_ = nullptr;
    QTableWidget* table_ = nullptr;
};

}  // namespace mmod::app
