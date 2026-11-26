#pragma once

#include <QDialog>
#include <QList>

#include <mmod/core/trainer.hpp>

#include "address_list.hpp"
#include "scripts_panel.hpp"

class QLabel;
class QLineEdit;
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

private:
    void exportClicked();

    struct Row {
        enum class Kind { Value, AutoAssembler, Lua } kind = Kind::Value;
        int entry = -1;  // address list row (Value)
        ScriptsPanel::Script script;
    };
    QList<AddressEntry> entries_;  // copied: the address list may change while the dialog is open
    QList<Row> rows_;
    QLineEdit* title_ = nullptr;
    QLineEdit* process_ = nullptr;
    QTableWidget* table_ = nullptr;
};

}  // namespace mmod::app
