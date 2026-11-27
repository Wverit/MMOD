#include "export_trainer.hpp"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cstring>
#include <span>

#include <mmod/scripting/lua_engine.hpp>

#include "address_list.hpp"

namespace mmod::app {
namespace {

enum Column { NameColumn, KindColumn, ValueColumn, HotkeyColumn, RestoreColumn };

// Why an address list entry can't go into a trainer ("" if it can).
QString unusable(const AddressEntry& e) {
    if (!e.source.isEmpty()) {
        return QObject::tr("Found through the game's C# code (%1): trainers can't look that up.").arg(e.source);
    }
    if (e.module.isEmpty()) {
        return QObject::tr("A plain address: it changes when the game restarts. Use a module address or a pointer "
                           "(Tools > Pointer Scanner).");
    }
    return {};
}

}  // namespace

QStringList ExportTrainerDialog::unsupported() const {
    // What only MMOD's window offers (see LuaHost: the trainer has none of it, and no in-game helper).
    static const std::vector<std::pair<QString, QString>> features = {
        {QStringLiteral("mono:"), QObject::tr("Unity C# paths (mono:/il2cpp:)")},
        {QStringLiteral("il2cpp:"), QObject::tr("Unity C# paths (mono:/il2cpp:)")},
        {QStringLiteral("mono."), QObject::tr("the mono table (Unity C# code)")},
        {QStringLiteral("addressList"), QObject::tr("MMOD's address list")},
        {QStringLiteral("setSpeed"), QObject::tr("the speedhack (setSpeed)")},
        {QStringLiteral("readStruct"), QObject::tr("structs saved in the Dissect tab (readStruct)")},
        {QStringLiteral("decompile("), QObject::tr("the decompiler")},
    };
    QStringList out;
    for (int r = 0; r < table_->rowCount(); ++r) {
        const Row& row = rows_.at(r);
        if (row.kind == Row::Kind::Value || table_->item(r, NameColumn)->checkState() != Qt::Checked) continue;
        QStringList uses;
        for (const auto& [text, what] : features) {
            if (row.script.text.contains(text) && !uses.contains(what)) uses << what;
        }
        if (!uses.isEmpty()) out << tr("%1: %2").arg(row.script.name, uses.join(QStringLiteral(", ")));
    }
    return out;
}

QString ExportTrainerDialog::runtimePath() {
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("MMOD-Trainer.exe"));
}

ExportTrainerDialog::ExportTrainerDialog(const AddressListModel& entries, const QList<ScriptsPanel::Script>& scripts,
                                         const QString& processName, QWidget* parent)
    : QDialog(parent) {
    for (int i = 0; i < entries.rowCount(); ++i) entries_.append(entries.entry(i));
    setObjectName(QStringLiteral("exportTrainerDialog"));
    setWindowTitle(tr("Export trainer"));
    resize(720, 480);

    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("A trainer is a small program, separate from MMOD, that switches these cheats on and "
                                "off with checkboxes or hotkeys. It waits for the game and works on its own. Tick what "
                                "goes in. Values are kept at what you enter; scripts are switched on and off. A game "
                                "update can stop a trainer from working."));
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* form = new QFormLayout;
    QString game = processName;
    if (game.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)) game.chop(4);
    title_ = new QLineEdit(game.isEmpty() ? tr("My trainer") : tr("%1 trainer").arg(game));
    title_->setObjectName(QStringLiteral("trainerTitle"));
    form->addRow(tr("Title:"), title_);
    process_ = new QLineEdit(processName);
    process_->setObjectName(QStringLiteral("trainerProcess"));
    process_->setPlaceholderText(tr("e.g. Game.exe"));
    process_->setToolTip(tr("The game's program name; the trainer waits for it to start."));
    form->addRow(tr("Game:"), process_);
    layout->addLayout(form);

    table_ = new QTableWidget(0, 5);
    table_->setObjectName(QStringLiteral("trainerCheats"));
    table_->setHorizontalHeaderLabels({tr("Cheat"), tr("Kind"), tr("Value"), tr("Hotkey"), tr("When off")});
    table_->horizontalHeader()->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    table_->verticalHeader()->hide();
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
                            QAbstractItemView::SelectedClicked);

    int nextKey = 1;
    QStringList valueNames;  // value rows sharing a name become one cheat: only the first gets a hotkey
    auto addRow = [&](const Row& row, const QString& name, const QString& kind, const QString& value, bool include,
                      const QString& problem) {
        const bool another = row.kind == Row::Kind::Value && valueNames.contains(name.trimmed(), Qt::CaseInsensitive);
        if (row.kind == Row::Kind::Value && problem.isEmpty()) valueNames << name.trimmed();
        const int r = table_->rowCount();
        table_->insertRow(r);
        auto* nameItem = new QTableWidgetItem(name);
        nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable | Qt::ItemIsUserCheckable);
        nameItem->setCheckState(include && problem.isEmpty() ? Qt::Checked : Qt::Unchecked);
        auto* kindItem = new QTableWidgetItem(kind);
        kindItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto* valueItem = new QTableWidgetItem(value);
        valueItem->setFlags(row.kind == Row::Kind::Value ? Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable
                                                         : Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        auto* keyItem = new QTableWidgetItem(problem.isEmpty() && !another && nextKey <= 12
                                                 ? QStringLiteral("F%1").arg(nextKey++)
                                                 : QString());
        keyItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
        keyItem->setToolTip(tr("e.g. F5, Ctrl+Shift+H, Numpad1, Insert, Minus. Leave empty for none."));
        auto* restoreItem = new QTableWidgetItem;
        if (row.kind == Row::Kind::Value) {
            restoreItem->setText(tr("Put back"));
            restoreItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            restoreItem->setCheckState(Qt::Unchecked);
            restoreItem->setToolTip(tr("Ticked: switching the cheat off puts back the value from before (e.g. gravity "
                                       "for Fly). Unticked: the value is just no longer kept (e.g. health stays where "
                                       "it is)."));
        } else {
            restoreItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        }
        if (!problem.isEmpty()) {
            for (auto* item : {nameItem, kindItem, valueItem, keyItem, restoreItem}) {
                item->setFlags(Qt::NoItemFlags);
                item->setToolTip(problem);
            }
        }
        table_->setItem(r, NameColumn, nameItem);
        table_->setItem(r, KindColumn, kindItem);
        table_->setItem(r, ValueColumn, valueItem);
        table_->setItem(r, HotkeyColumn, keyItem);
        table_->setItem(r, RestoreColumn, restoreItem);
        rows_.append(row);
    };

    for (int i = 0; i < entries.rowCount(); ++i) {
        const AddressEntry& e = entries.entry(i);
        QString value;
        if (e.frozen && e.frozenBytes.size() == e.length) {
            value = QString::fromStdString(mmod::format_value(
                e.type, std::span(reinterpret_cast<const std::byte*>(e.frozenBytes.constData()), e.frozenBytes.size())));
        } else {
            value = entries.data(entries.index(i, AddressListModel::ValueColumn), Qt::DisplayRole).toString();
            if (value == QLatin1String("??") || value == QStringLiteral("—")) value.clear();
        }
        Row row;
        row.kind = Row::Kind::Value;
        row.entry = i;
        const QString name = e.description.isEmpty() ? addressText(e) : e.description;
        addRow(row, name, tr("Keep at value (%1)").arg(typeLabel(e.type, e.length)), value, e.frozen, unusable(e));
    }
    for (const auto& s : scripts) {
        Row row;
        row.kind = s.lua ? Row::Kind::Lua : Row::Kind::AutoAssembler;
        row.script = s;
        addRow(row, s.name, s.lua ? tr("Lua script") : tr("Auto Assembler script"), {}, true, {});
    }
    table_->resizeColumnsToContents();
    table_->horizontalHeader()->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    layout->addWidget(table_, 1);

    auto* hint = new QLabel(tr("Double-click a name, value or hotkey to change it. Values with the same name become "
                               "one cheat that switches them all together (e.g. \"Fly\": no gravity and extra jumps), "
                               "with the first one's hotkey. Hotkeys work while the trainer is "
                               "open and the game (or any other window but the trainer's own) is in front, and "
                               "people can change them in the trainer if a key is taken in their game.\n"
                               "Test each cheat in the game: some games only redraw a value on screen (a health "
                               "bar, say) when they change it themselves, so a cheat can work before it shows."));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* exportButton = buttons->addButton(tr("Export…"), QDialogButtonBox::AcceptRole);
    exportButton->setObjectName(QStringLiteral("exportTrainerButton"));
    exportButton->setDefault(true);
    connect(exportButton, &QPushButton::clicked, this, &ExportTrainerDialog::exportClicked);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

std::optional<mmod::trainer::Spec> ExportTrainerDialog::spec(QString* error) const {
    auto fail = [&](const QString& why) -> std::optional<mmod::trainer::Spec> {
        if (error) *error = why;
        return std::nullopt;
    };
    mmod::trainer::Spec spec;
    spec.title = title_->text().trimmed().toStdString();
    spec.process = process_->text().trimmed().toStdWString();
    if (spec.title.empty()) return fail(tr("Give the trainer a title."));
    if (spec.process.empty()) return fail(tr("Enter the game's program name (e.g. Game.exe)."));
    std::vector<std::pair<std::vector<int>, QString>> keysUsed;  // as keys: "Ctrl+F1" is "F1+Control"
    std::vector<std::pair<QString, std::size_t>> valueCheats;  // a value cheat's name -> where it is in spec.cheats
    for (int r = 0; r < table_->rowCount(); ++r) {
        if (table_->item(r, NameColumn)->checkState() != Qt::Checked) continue;
        const Row& row = rows_.at(r);
        mmod::trainer::Cheat cheat;
        const QString name = table_->item(r, NameColumn)->text().trimmed();
        cheat.name = name.isEmpty() ? tr("Cheat %1").arg(r + 1).toStdString() : name.toStdString();
        // A value with the same name as an earlier one joins its cheat.
        mmod::trainer::Cheat* joins = nullptr;
        if (row.kind == Row::Kind::Value && !name.isEmpty()) {
            for (const auto& [other, at] : valueCheats) {
                if (other.compare(name, Qt::CaseInsensitive) == 0) joins = &spec.cheats[at];
            }
        }
        const QString key = table_->item(r, HotkeyColumn)->text().trimmed();
        if (!key.isEmpty() && (!joins || joins->hotkey.empty())) {
            std::string problem;
            auto keys = mmod::scripting::parse_hotkey(key.toStdString(), &problem);
            if (keys.empty()) return fail(tr("%1: %2").arg(name, QString::fromStdString(problem)));
            std::sort(keys.begin(), keys.end());
            keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
            for (const auto& [used, by] : keysUsed) {
                if (used == keys) return fail(tr("%1: the hotkey %2 is already %3's.").arg(name, key, by));
            }
            keysUsed.emplace_back(keys, name);
            (joins ? joins->hotkey : cheat.hotkey) = key.toStdString();
        }
        if (row.kind == Row::Kind::Value) {
            const AddressEntry& e = entries_.at(row.entry);
            const QString value = table_->item(r, ValueColumn)->text().trimmed();
            if (value.isEmpty()) return fail(tr("%1: enter the value to keep.").arg(name));
            mmod::trainer::HeldValue held;
            try {
                const auto parsed = mmod::parse_value(e.type, value.toStdString());
                held.bytes.resize(parsed.bytes.size());
                std::memcpy(held.bytes.data(), parsed.bytes.data(), parsed.bytes.size());
                if (parsed.has_wildcards()) return fail(tr("%1: a value to keep can't have ?? in it.").arg(name));
            } catch (const std::exception& ex) {
                return fail(tr("%1: %2").arg(name, QString::fromUtf8(ex.what())));
            }
            held.path = e.path();
            held.type = e.type;
            held.restore = table_->item(r, RestoreColumn)->checkState() == Qt::Checked;
            if (joins) {
                joins->values.push_back(std::move(held));
                continue;
            }
            cheat.kind = mmod::trainer::Cheat::Kind::Value;
            cheat.values.push_back(std::move(held));
            valueCheats.emplace_back(name, spec.cheats.size());
        } else {
            cheat.kind = row.kind == Row::Kind::Lua ? mmod::trainer::Cheat::Kind::Lua : mmod::trainer::Cheat::Kind::AutoAssembler;
            cheat.script = row.script.text.toStdString();
        }
        spec.cheats.push_back(std::move(cheat));
    }
    if (spec.cheats.empty()) return fail(tr("Tick at least one cheat to put in the trainer."));
    return spec;
}

bool ExportTrainerDialog::exportTo(const QString& path, QString* error) const {
    const auto made = spec(error);
    if (!made) return false;
    if (!QFileInfo::exists(runtimePath())) {
        if (error) *error = tr("MMOD-Trainer.exe is missing from MMOD's folder, so trainers can't be made.");
        return false;
    }
    std::string problem;
    if (!mmod::trainer::make_trainer(runtimePath().toStdWString(), *made, path.toStdWString(), &problem)) {
        if (error) *error = QString::fromStdString(problem);
        return false;
    }
    return true;
}

void ExportTrainerDialog::exportClicked() {
    QString error;
    if (!spec(&error)) {
        QMessageBox::warning(this, windowTitle(), error);
        return;
    }
    if (const QStringList missing = unsupported(); !missing.isEmpty()) {
        const auto answer = QMessageBox::question(
            this, windowTitle(),
            tr("Some scripts use things a trainer can't do on its own, so those parts will fail in the trainer:\n\n%1\n\n"
               "Export anyway?")
                .arg(missing.join('\n')));
        if (answer != QMessageBox::Yes) return;
    }
    QString name = title_->text().trimmed();
    for (const QChar bad : QStringLiteral("\\/:*?\"<>|")) name.replace(bad, QLatin1Char('_'));
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString path = QFileDialog::getSaveFileName(this, tr("Export trainer"), QDir(folder).filePath(name + QStringLiteral(".exe")),
                                                      tr("Programs (*.exe)"));
    if (path.isEmpty()) return;
    if (!exportTo(path, &error)) {
        QMessageBox::warning(this, windowTitle(), error);
        return;
    }
    QMessageBox::information(this, windowTitle(),
                             tr("Saved %1.\n\nRun it, then start the game (or the other way round). Closing the trainer "
                                "switches every cheat off.")
                                 .arg(QDir::toNativeSeparators(path)));
    accept();
}

}  // namespace mmod::app
