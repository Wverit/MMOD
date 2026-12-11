#include "export_trainer.hpp"

#include <QSettings>
#include <QJsonObject>
#include <QJsonDocument>
#include <QMenu>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cstring>
#include <span>

#include <mmod/scripting/lua_engine.hpp>

#include "address_list.hpp"
#include "mono_link.hpp"

namespace mmod::app {
namespace {

enum Column { NameColumn, KindColumn, ValueColumn, HotkeyColumn, RestoreColumn, EditableColumn };

// The keys a Lua script listens for itself (createHotkey('F8', ...)), sorted as parse_hotkey's.
std::vector<std::vector<int>> scriptHotkeys(const QString& script) {
    static const QRegularExpression call(QStringLiteral(R"(createHotkey\s*\(\s*(['"])([^'"\r\n]+)\1)"));
    std::vector<std::vector<int>> out;
    for (auto it = call.globalMatch(script); it.hasNext();) {
        auto keys = mmod::scripting::parse_hotkey(it.next().captured(2).toStdString());
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        if (!keys.empty()) out.push_back(std::move(keys));
    }
    return out;
}

std::vector<int> sortedKeys(const QString& text) {
    auto keys = mmod::scripting::parse_hotkey(text.toStdString());
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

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
    // What only MMOD's window offers (see LuaHost; trainers do reach Unity games' C# code, through
    // the helper they carry).
    static const std::vector<std::pair<QString, QString>> features = {
        {QStringLiteral("mono.source("), QObject::tr("C# source (mono.source)")},
        {QStringLiteral("mono.rename("), QObject::tr("renaming C# names (mono.rename)")},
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
    : QDialog(parent), processName_(processName) {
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

    table_ = new QTableWidget(0, 6);
    table_->setObjectName(QStringLiteral("trainerCheats"));
    table_->setHorizontalHeaderLabels({tr("Cheat"), tr("Kind"), tr("Value"), tr("Hotkey"), tr("When off"), tr("Player")});
    table_->horizontalHeader()->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    table_->verticalHeader()->hide();
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
                            QAbstractItemView::SelectedClicked);

    addRow_ = [this](const Row& row, const QString& name, const QString& kind, const QString& value, bool include,
                     const QString& problem) {
        const bool another = row.kind == Row::Kind::Value && valueNames_.contains(name.trimmed(), Qt::CaseInsensitive);
        if (row.kind == Row::Kind::Value && problem.isEmpty()) valueNames_ << name.trimmed();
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
        // F1, F2, ... in order, but not a key a script listens for itself (Save spot's F6 and F7): one press
        // would do both. A script added later takes its keys back from the cheats that had them.
        const auto ownKeys = row.kind == Row::Kind::Lua ? scriptHotkeys(row.script.text)
                                                        : std::vector<std::vector<int>>{};
        auto scriptsUse = [&](const std::vector<int>& keys) {
            if (std::find(ownKeys.begin(), ownKeys.end(), keys) != ownKeys.end()) return true;
            for (const Row& other : rows_) {
                if (other.kind != Row::Kind::Lua) continue;
                const auto used = scriptHotkeys(other.script.text);
                if (std::find(used.begin(), used.end(), keys) != used.end()) return true;
            }
            return false;
        };
        auto nextFree = [&]() -> QString {
            for (; nextKey_ <= 12; ++nextKey_) {
                const QString key = QStringLiteral("F%1").arg(nextKey_);
                if (!scriptsUse(sortedKeys(key))) return QStringLiteral("F%1").arg(nextKey_++);
            }
            return {};
        };
        for (int other = 0; other < table_->rowCount(); ++other) {
            QTableWidgetItem* theirs = table_->item(other, HotkeyColumn);
            if (!theirs || theirs->text().isEmpty()) continue;
            if (std::find(ownKeys.begin(), ownKeys.end(), sortedKeys(theirs->text())) != ownKeys.end()) {
                theirs->setText(nextFree());
            }
        }
        auto* keyItem = new QTableWidgetItem(problem.isEmpty() && !another ? nextFree() : QString());
        keyItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
        keyItem->setToolTip(tr("e.g. F5, Ctrl+Shift+H, Numpad1, Insert, Minus. Leave empty for none."));
        auto* restoreItem = new QTableWidgetItem;
        auto* editableItem = new QTableWidgetItem;
        editableItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (row.kind == Row::Kind::Value) {
            editableItem->setText(tr("Can change"));
            editableItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            editableItem->setCheckState(Qt::Unchecked);
            editableItem->setToolTip(tr("Ticked: people can type their own value for it in the trainer (numbers, or tick true/false)."));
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
            for (auto* item : {nameItem, kindItem, valueItem, keyItem, restoreItem, editableItem}) {
                item->setFlags(Qt::NoItemFlags);
                item->setToolTip(problem);
            }
        }
        table_->setItem(r, NameColumn, nameItem);
        table_->setItem(r, KindColumn, kindItem);
        table_->setItem(r, ValueColumn, valueItem);
        table_->setItem(r, HotkeyColumn, keyItem);
        table_->setItem(r, RestoreColumn, restoreItem);
        table_->setItem(r, EditableColumn, editableItem);
        Row added = row;
        added.ownName = name;
        rows_.append(added);
    };
    const auto& addRow = addRow_;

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
        // A true/false value is a switch: off puts back what the game had.
        if (e.type == mmod::ValueType::Bool && unusable(e).isEmpty()) {
            table_->item(table_->rowCount() - 1, RestoreColumn)->setCheckState(Qt::Checked);
        }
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

    auto* tools = new QHBoxLayout;
    combineButton_ = new QPushButton(tr("Combine…"));
    combineButton_->setObjectName(QStringLiteral("combineButton"));
    combineButton_->setToolTip(tr("Makes the selected values one cheat, switched on and off together (e.g. \"Fly\": no "
                                  "gravity and extra jumps)."));
    separateButton_ = new QPushButton(tr("Separate"));
    separateButton_->setToolTip(tr("Makes the selected values cheats of their own again."));
    choicesButton_ = new QPushButton(tr("Choices…"));
    choicesButton_->setObjectName(QStringLiteral("choicesButton"));
    choicesButton_->setToolTip(tr("Settings people pick from in the trainer, e.g. Speed: 1.5x, 2x, 5x."));
    tools->addWidget(combineButton_);
    tools->addWidget(separateButton_);
    tools->addWidget(choicesButton_);
    tools->addStretch(1);
    functionButton_ = new QPushButton(tr("Game function…"));
    functionButton_->setObjectName(QStringLiteral("gameFunctionButton"));
    functionButton_->setToolTip(tr("A cheat that runs one of the game's own C# functions (Unity games), "
                                   "e.g. one of the game's debug commands. Select one to change it."));
    tools->addWidget(functionButton_);
    connect(functionButton_, &QPushButton::clicked, this, &ExportTrainerDialog::editGameFunction);
    auto* readyMade = new QPushButton(tr("Add a ready-made cheat…"));
    readyMade->setObjectName(QStringLiteral("readyMadeCheatButton"));
    readyMade->setToolTip(tr("Unreal games: a console command, fly, or a teleport, as a cheat with a hotkey"));
    auto* readyMenu = new QMenu(readyMade);
    readyMenu->addAction(tr("Console command…"), this, [this] {
        bool ok = false;
        const QString command = QInputDialog::getText(this, tr("Console command"), tr("Command to run when it's switched on:"),
                                                      QLineEdit::Normal, QStringLiteral("stat fps"), &ok);
        if (!ok || command.trimmed().isEmpty()) return;
        const QString off = QInputDialog::getText(this, tr("Console command"),
                                                  tr("Command to run when it's switched off (empty: none):"), QLineEdit::Normal,
                                                  command, &ok);
        if (!ok) return;
        addConsoleCheat(command.trimmed(), command.trimmed(), off.trimmed());
    });
    readyMenu->addAction(tr("Fly"), this, [this] { addFlyCheat(false); });
    readyMenu->addAction(tr("Fly through walls"), this, [this] { addFlyCheat(true); });
    readyMenu->addAction(tr("Teleport to a saved spot…"), this, [this] {
        const auto spots = QJsonDocument::fromJson(QSettings().value("teleport/" + processName_).toByteArray()).array();
        if (spots.isEmpty()) {
            QMessageBox::information(this, tr("Teleport"), tr("Save spots for %1 first: Unreal tab > Teleport… > Save this spot.")
                                                               .arg(processName_));
            return;
        }
        QStringList names;
        for (const auto& v : spots) names << v.toObject().value("name").toString();
        bool ok = false;
        const QString chosen = QInputDialog::getItem(this, tr("Teleport"), tr("Spot:"), names, 0, false, &ok);
        if (!ok) return;
        const QJsonObject spot = spots.at(names.indexOf(chosen)).toObject();
        addTeleportCheat(tr("Teleport: %1").arg(chosen), spot.value("x").toDouble(), spot.value("y").toDouble(),
                         spot.value("z").toDouble(), spot.value("level").toString());
    });
    readyMade->setMenu(readyMenu);
    tools->addWidget(readyMade);
    layout->addLayout(tools);
    connect(combineButton_, &QPushButton::clicked, this, [this] {
        const QList<int> rows = selectedRows();
        bool ok = false;
        const QString first = rows.isEmpty() ? QString() : table_->item(rows.front(), NameColumn)->text().trimmed();
        const QString name = QInputDialog::getText(this, tr("Combine"), tr("Name of the combined cheat:"), QLineEdit::Normal,
                                                   first, &ok);
        if (!ok) return;
        QString error;
        if (!combine(rows, name, &error)) QMessageBox::warning(this, windowTitle(), error);
    });
    connect(separateButton_, &QPushButton::clicked, this, [this] { separate(selectedRows()); });
    connect(choicesButton_, &QPushButton::clicked, this, &ExportTrainerDialog::editChoices);
    connect(table_, &QTableWidget::itemSelectionChanged, this, &ExportTrainerDialog::updateButtons);
    connect(table_, &QTableWidget::itemChanged, this, &ExportTrainerDialog::updateButtons);
    updateButtons();

    auto* hint = new QLabel(tr("Double-click a name, value or hotkey to change it. Values with the same name become "
                               "one cheat that switches them all together (select them and press Combine), with the "
                               "first one's hotkey. Choices are settings people pick from in the trainer, and "
                               "\"Can change\" lets them type their own value. Hotkeys work while the trainer is "
                               "open and the game (or any other window but the trainer's own) is in front, and "
                               "people can change them in the trainer if a key is taken in their game. A hotkey "
                               "can be controller buttons too: Pad Back+Pad A (A, B, X, Y, LB, RB, LT, RT, Back, "
                               "Start, LS, RS and the d-pad's Up, Down, Left, Right).\n"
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
    QMap<std::size_t, QList<int>> rowsOf;                      // ... and its rows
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
            for (int s = 0; s < table_->rowCount(); ++s) {
                if (rows_.at(s).kind != Row::Kind::Lua || table_->item(s, NameColumn)->checkState() != Qt::Checked) continue;
                const auto inside = scriptHotkeys(rows_.at(s).script.text);
                if (std::find(inside.begin(), inside.end(), keys) == inside.end()) continue;
                const QString by = table_->item(s, NameColumn)->text().trimmed();
                return fail(tr("%1: %2 uses the key %3 itself, so one press would do both. Pick another hotkey.")
                                .arg(name, by.isEmpty() ? rows_.at(s).script.name : by, key));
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
            held.backups.assign(e.backups.begin(), e.backups.end());
            held.type = e.type;
            held.bitMask = e.type == mmod::ValueType::Bool ? e.bitMask : 0;
            held.restore = table_->item(r, RestoreColumn)->checkState() == Qt::Checked;
            held.editable = table_->item(r, EditableColumn)->checkState() == Qt::Checked;
            held.label = (e.description.isEmpty() ? addressText(e) : e.description).toStdString();
            if (held.editable && (e.type == mmod::ValueType::Text || e.type == mmod::ValueType::Text16 ||
                                  e.type == mmod::ValueType::Bytes)) {
                return fail(tr("%1: only numbers and true/false can be changed in the trainer.").arg(name));
            }
            if (joins) {
                for (auto it = rowsOf.begin(); it != rowsOf.end(); ++it) {
                    if (&spec.cheats[it.key()] == joins) it.value().append(r);
                }
                joins->values.push_back(std::move(held));
                continue;
            }
            cheat.kind = mmod::trainer::Cheat::Kind::Value;
            cheat.values.push_back(std::move(held));
            rowsOf[spec.cheats.size()] = {r};
            valueCheats.emplace_back(name, spec.cheats.size());
        } else if (row.kind == Row::Kind::Call) {
            cheat.kind = mmod::trainer::Cheat::Kind::Call;
            const GameFunction& f = row.function;
            cheat.method = f.method.toStdString();
            cheat.on = f.on.toStdString();
            if (f.arguments.isEmpty()) return fail(tr("%1: the game function has no arguments set.").arg(name));
            for (const QString& a : f.arguments.front()) cheat.arguments.push_back(a.toStdString());
            if (f.arguments.size() > 1) {
                for (int k = 0; k < f.arguments.size(); ++k) {
                    mmod::trainer::Choice choice;
                    choice.label = f.labels.value(k).toStdString();
                    for (const QString& a : f.arguments[k]) choice.arguments.push_back(a.toStdString());
                    if (choice.arguments.size() != cheat.arguments.size()) {
                        return fail(tr("%1: each choice needs all of the function's arguments.").arg(name));
                    }
                    cheat.choices.push_back(std::move(choice));
                }
            }
        } else {
            cheat.kind = row.kind == Row::Kind::Lua ? mmod::trainer::Cheat::Kind::Lua : mmod::trainer::Cheat::Kind::AutoAssembler;
            cheat.script = row.script.text.toStdString();
        }
        spec.cheats.push_back(std::move(cheat));
    }
    if (spec.cheats.empty()) return fail(tr("Tick at least one cheat to put in the trainer."));

    // Choices, made for a cheat's rows: refused if those changed since (renamed, ticked, combined).
    for (auto it = choices_.cbegin(); it != choices_.cend(); ++it) {
        const Choices& c = it.value();
        const QString name = table_->item(it.key(), NameColumn)->text().trimmed();
        std::optional<std::size_t> at;
        for (auto r = rowsOf.cbegin(); r != rowsOf.cend(); ++r) {
            if (r.value().front() == it.key()) at = r.key();
        }
        const bool anyTicked = std::any_of(c.rows.begin(), c.rows.end(), [&](int r) {
            return table_->item(r, NameColumn)->checkState() == Qt::Checked;
        });
        if (!at) {
            if (!anyTicked) continue;  // the cheat isn't going in
            return fail(tr("The choices for %1 were made for other values: open Choices… for it again.").arg(name));
        }
        if (rowsOf.value(*at) != c.rows) {
            return fail(tr("The choices for %1 were made for other values: open Choices… for it again.").arg(name));
        }
        mmod::trainer::Cheat& cheat = spec.cheats[*at];
        for (int k = 0; k < c.labels.size(); ++k) {
            mmod::trainer::Choice choice;
            choice.label = c.labels[k].toStdString();
            for (int v = 0; v < c.rows.size(); ++v) {
                const AddressEntry& e = entries_.at(rows_.at(c.rows[v]).entry);
                try {
                    const auto parsed = mmod::parse_value(e.type, c.values[k][v].trimmed().toStdString());
                    if (parsed.has_wildcards() || parsed.bytes.size() != cheat.values[v].bytes.size()) {
                        throw std::invalid_argument("not a value of its type");
                    }
                    std::vector<std::uint8_t> bytes(parsed.bytes.size());
                    std::memcpy(bytes.data(), parsed.bytes.data(), bytes.size());
                    choice.bytes.push_back(std::move(bytes));
                } catch (const std::exception&) {
                    return fail(tr("%1, choice \"%2\": \"%3\" isn't a value for %4.")
                                    .arg(name, c.labels[k], c.values[k][v], QString::fromStdString(cheat.values[v].label)));
                }
            }
            cheat.choices.push_back(std::move(choice));
        }
        // The trainer starts with the first choice.
        if (!cheat.choices.empty()) {
            for (std::size_t v = 0; v < cheat.values.size(); ++v) cheat.values[v].bytes = cheat.choices.front().bytes[v];
        }
    }
    return spec;
}

namespace {

QString describeCall(const ExportTrainerDialog::GameFunction& f) {
    const QString method = f.method.section(QLatin1Char(':'), 1);
    if (f.arguments.size() > 1) return QObject::tr("%1, %n choice(s)", nullptr, static_cast<int>(f.arguments.size())).arg(method);
    return QStringLiteral("%1(%2)").arg(method, f.arguments.value(0).join(QStringLiteral(", ")));
}

}  // namespace

int ExportTrainerDialog::setGameFunction(const GameFunction& function, int row) {
    if (row >= 0 && row < rows_.size() && rows_[row].kind == Row::Kind::Call) {
        rows_[row].function = function;
        table_->item(row, NameColumn)->setText(function.name);
        table_->item(row, ValueColumn)->setText(describeCall(function));
        return row;
    }
    Row r;
    r.kind = Row::Kind::Call;
    r.function = function;
    addRow_(r, function.name, tr("Game function"), describeCall(function), true, {});
    return table_->rowCount() - 1;
}

void ExportTrainerDialog::addLuaCheat(const QString& name, const QString& script) {
    Row row;
    row.kind = Row::Kind::Lua;
    row.script = {name, script, false, true, {}};
    row.readyMade = true;
    addRow_(row, name, tr("Lua script"), {}, true, {});
    table_->resizeColumnsToContents();
    table_->horizontalHeader()->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    updateButtons();
}

namespace {

QString luaText(const QString& text) {
    QString t = text;
    t.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + t + QLatin1Char('"');
}

}  // namespace

void ExportTrainerDialog::addConsoleCheat(const QString& name, const QString& command, const QString& offCommand) {
    QString script = QStringLiteral("assert(unreal.console(%1))\n").arg(luaText(command));
    if (!offCommand.isEmpty()) {
        script += QStringLiteral("function onDisable() unreal.console(%1) end\n").arg(luaText(offCommand));
    }
    addLuaCheat(name, script);
}

void ExportTrainerDialog::addFlyCheat(bool throughWalls) {
    // Space goes up and Ctrl down while it's on (in games where flying only follows the camera
    // sideways), as in MMOD's own Fly.
    addLuaCheat(throughWalls ? tr("Fly through walls") : tr("Fly"),
                QStringLiteral("assert(unreal.fly(true%1))\n"
                               "createTimer(15, function()\n"
                               "  local up, down = isKeyDown('Space'), isKeyDown('Ctrl')\n"
                               "  if up ~= down then unreal.flyVertical(up and 1 or -1) end\n"
                               "end)\n"
                               "function onDisable() unreal.fly(false) end\n")
                    .arg(throughWalls ? QStringLiteral(", true") : QString()));
}

void ExportTrainerDialog::addTeleportCheat(const QString& name, double x, double y, double z, const QString& level) {
    QString script;
    if (!level.isEmpty()) {
        // The spot's coordinates are only right in its own level.
        script = QStringLiteral("if unreal.level() ~= %1 then error(%2, 0) end\n")
                     .arg(luaText(level), luaText(tr("This spot is in %1.").arg(level)));
    }
    script += QStringLiteral("assert(unreal.teleport(%1, %2, %3))\n").arg(x, 0, 'g', 17).arg(y, 0, 'g', 17).arg(z, 0, 'g', 17);
    addLuaCheat(name, script);
}

void ExportTrainerDialog::editGameFunction() {
    const QList<int> selected = selectedRows();
    const int editing = selected.size() == 1 && rows_.at(selected.front()).kind == Row::Kind::Call ? selected.front() : -1;
    GameFunction f = editing >= 0 ? rows_.at(editing).function : GameFunction{};

    QDialog dialog(this);
    dialog.setWindowTitle(editing >= 0 ? tr("Change game function") : tr("Add game function"));
    dialog.resize(620, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(tr("A cheat that runs one of the game's own static C# functions each time it's switched on "
                                "(Unity games), such as one of the game's debug commands. Find them in "
                                "the Unity tab or with the assistant. Arguments, one per parameter: numbers, true/false, "
                                "text, null, 1,2,3 for a Vector3, or the name of a Unity object (an item, say). With "
                                "several rows, people pick one in the trainer's Setting dropdown."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(f.name);
    name->setPlaceholderText(tr("What the trainer calls it, e.g. Give gold"));
    name->setObjectName(QStringLiteral("functionName"));
    auto* method = new QLineEdit(f.method);
    method->setObjectName(QStringLiteral("functionMethod"));
    method->setPlaceholderText(tr("Namespace.Class:Method, e.g. Game.Shop:Buy(Item,int)"));
    auto* on = new QLineEdit(f.on);
    on->setObjectName(QStringLiteral("functionOn"));
    on->setPlaceholderText(tr("Only for functions that aren't static, e.g. mono:Game.GameManager.instance.player"));
    on->setToolTip(tr("The object to call it on: a mono: path to a field that holds it (found again each time, so "
                      "it works after the game restarts), or a Unity object's name."));
    auto* count = new QSpinBox;
    count->setRange(0, 8);
    count->setValue(f.arguments.isEmpty() ? 1 : static_cast<int>(f.arguments.front().size()));
    form->addRow(tr("Name:"), name);
    form->addRow(tr("Function:"), method);
    form->addRow(tr("On object:"), on);
    form->addRow(tr("Arguments:"), count);
    layout->addLayout(form);
    auto* grid = new QTableWidget(0, 1, &dialog);
    grid->setObjectName(QStringLiteral("functionChoices"));
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto setColumns = [grid](int n) {
        grid->setColumnCount(1 + n);
        QStringList headers{tr("Choice")};
        for (int i = 1; i <= n; ++i) headers << tr("Argument %1").arg(i);
        grid->setHorizontalHeaderLabels(headers);
    };
    setColumns(count->value());
    auto addLine = [grid](const QString& label, const QStringList& args) {
        const int at = grid->rowCount();
        grid->insertRow(at);
        grid->setItem(at, 0, new QTableWidgetItem(label));
        for (int i = 0; i < args.size() && i + 1 < grid->columnCount(); ++i) grid->setItem(at, i + 1, new QTableWidgetItem(args[i]));
    };
    if (f.arguments.isEmpty()) {
        addLine(QString(), {});
    } else {
        for (int k = 0; k < f.arguments.size(); ++k) addLine(f.labels.value(k), f.arguments[k]);
    }
    connect(count, &QSpinBox::valueChanged, &dialog, setColumns);
    layout->addWidget(grid, 1);
    auto* rowButtons = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add choice"));
    auto* remove = new QPushButton(tr("Remove choice"));
    auto* tryIt = new QPushButton(tr("Try it"));
    tryIt->setToolTip(tr("Runs the selected row's call in the game now (connect in the Unity tab first)."));
    tryIt->setEnabled(pid_ != 0);
    rowButtons->addWidget(add);
    rowButtons->addWidget(remove);
    rowButtons->addStretch(1);
    rowButtons->addWidget(tryIt);
    layout->addLayout(rowButtons);
    auto* status = new QLabel;
    status->setWordWrap(true);
    layout->addWidget(status);
    connect(add, &QPushButton::clicked, &dialog, [&] {
        addLine(tr("Choice %1").arg(grid->rowCount() + 1), {});
        grid->editItem(grid->item(grid->rowCount() - 1, 0));
    });
    connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (grid->rowCount() > 1 && grid->currentRow() >= 0) grid->removeRow(grid->currentRow());
    });
    auto argsOf = [&](int r) {
        QStringList args;
        for (int c = 1; c < grid->columnCount(); ++c) args << (grid->item(r, c) ? grid->item(r, c)->text().trimmed() : QString());
        return args;
    };
    connect(tryIt, &QPushButton::clicked, &dialog, [&] {
        const auto client = MonoLink::instance().client(pid_);
        if (!client) {
            status->setText(tr("Not connected to the game's C# code: press Connect in the Unity tab first."));
            return;
        }
        const int r = std::max(0, grid->currentRow());
        std::vector<std::string> args;
        for (const QString& a : argsOf(r)) args.push_back(a.toStdString());
        std::string error;
        const QString onText = on->text().trimmed();
        std::optional<std::string> result;
        if (onText.isEmpty()) {
            result = client->call(method->text().trimmed().toStdString(), args, &error);
        } else {
            auto process = mmod::Process::open(pid_);
            result = client->call_on(process, onText.toStdString(), method->text().trimmed().toStdString(), args, &error);
        }
        status->setText(result ? (result->empty() ? tr("It ran.") : tr("It ran and returned %1.").arg(QString::fromStdString(*result)))
                               : QString::fromStdString(error));
    });
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(box);
    connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(box, &QDialogButtonBox::accepted, &dialog, [&] {
        GameFunction made;
        made.name = name->text().trimmed();
        made.method = method->text().trimmed();
        made.on = on->text().trimmed();
        if (made.name.isEmpty() || !made.method.contains(QLatin1Char(':'))) {
            status->setText(tr("Give it a name, and the function as Namespace.Class:Method."));
            return;
        }
        for (int r = 0; r < grid->rowCount(); ++r) {
            const QString label = grid->item(r, 0) ? grid->item(r, 0)->text().trimmed() : QString();
            if (grid->rowCount() > 1 && label.isEmpty()) {
                status->setText(tr("Give each choice a name (it's what people pick in the trainer)."));
                return;
            }
            made.labels << label;
            made.arguments << argsOf(r);
        }
        setGameFunction(made, editing);
        dialog.accept();
    });
    dialog.exec();
}

QString ExportTrainerDialog::rowKey(int row) const {
    const Row& r = rows_.at(row);
    switch (r.kind) {
    case Row::Kind::Value: {
        const AddressEntry& e = entries_.at(r.entry);
        return QStringLiteral("value|%1|%2").arg(addressText(e), typeLabel(e.type, e.length));
    }
    case Row::Kind::Lua: return QStringLiteral("lua|") + r.script.name;
    case Row::Kind::AutoAssembler: return QStringLiteral("aa|") + r.script.name;
    case Row::Kind::Call: return {};
    }
    return {};
}

namespace {

QJsonArray texts(const QStringList& list) {
    QJsonArray a;
    for (const QString& t : list) a.append(t);
    return a;
}
QStringList texts(const QJsonArray& a) {
    QStringList list;
    for (const auto& v : a) list << v.toString();
    return list;
}

}  // namespace

QJsonObject ExportTrainerDialog::settings() const {
    QJsonObject out;
    out[QStringLiteral("title")] = title_->text();
    out[QStringLiteral("game")] = process_->text();
    QJsonArray rows;
    QHash<QString, int> seen;  // the same address twice: told apart by order
    QHash<int, QString> keys;
    for (int r = 0; r < rows_.size(); ++r) {
        QJsonObject o;
        const Row& row = rows_.at(r);
        auto checked = [&](int column) { return table_->item(r, column)->checkState() == Qt::Checked; };
        o[QStringLiteral("name")] = table_->item(r, NameColumn)->text();
        o[QStringLiteral("on")] = checked(NameColumn);
        o[QStringLiteral("hotkey")] = table_->item(r, HotkeyColumn)->text();
        if (row.kind == Row::Kind::Call) {
            QJsonArray args;
            for (const QStringList& set : row.function.arguments) args.append(texts(set));
            o[QStringLiteral("function")] = row.function.method;
            if (!row.function.on.isEmpty()) o[QStringLiteral("on")] = row.function.on;
            o[QStringLiteral("labels")] = texts(row.function.labels);
            o[QStringLiteral("arguments")] = args;
        } else {
            const QString key = rowKey(r) + QStringLiteral("#%1").arg(seen[rowKey(r)]++);
            keys[r] = key;
            o[QStringLiteral("key")] = key;
            if (row.readyMade) o[QStringLiteral("readyMade")] = row.script.text;
            if (row.kind == Row::Kind::Value) {
                o[QStringLiteral("value")] = table_->item(r, ValueColumn)->text();
                o[QStringLiteral("putBack")] = checked(RestoreColumn);
                o[QStringLiteral("canChange")] = checked(EditableColumn);
            }
        }
        rows.append(o);
    }
    out[QStringLiteral("rows")] = rows;
    QJsonArray choices;
    for (auto it = choices_.cbegin(); it != choices_.cend(); ++it) {
        QJsonObject c;
        QJsonArray members;
        for (const int r : it->rows) members.append(keys.value(r));
        QJsonArray values;
        for (const QStringList& set : it->values) values.append(texts(set));
        c[QStringLiteral("rows")] = members;
        c[QStringLiteral("labels")] = texts(it->labels);
        c[QStringLiteral("values")] = values;
        choices.append(c);
    }
    if (!choices.isEmpty()) out[QStringLiteral("choices")] = choices;
    return out;
}

void ExportTrainerDialog::applySettings(const QJsonObject& settings) {
    if (settings.isEmpty()) return;
    if (const QString t = settings.value(QStringLiteral("title")).toString(); !t.isEmpty()) title_->setText(t);
    if (const QString g = settings.value(QStringLiteral("game")).toString(); !g.isEmpty()) process_->setText(g);
    QHash<QString, int> rowOf;  // key -> row, as settings() made them
    QHash<QString, int> seen;
    for (int r = 0; r < rows_.size(); ++r) {
        if (rows_.at(r).kind == Row::Kind::Call) continue;
        rowOf[rowKey(r) + QStringLiteral("#%1").arg(seen[rowKey(r)]++)] = r;
    }
    auto setChecked = [&](int r, int column, const QJsonValue& v) {
        if (v.isBool() && (table_->item(r, column)->flags() & Qt::ItemIsUserCheckable)) {
            table_->item(r, column)->setCheckState(v.toBool() ? Qt::Checked : Qt::Unchecked);
        }
    };
    const QJsonArray rows = settings.value(QStringLiteral("rows")).toArray();
    for (const auto& value : rows) {
        const QJsonObject o = value.toObject();
        int r = -1;
        if (o.contains(QStringLiteral("function"))) {
            GameFunction f;
            f.name = o.value(QStringLiteral("name")).toString();
            f.method = o.value(QStringLiteral("function")).toString();
            f.on = o.value(QStringLiteral("on")).toString();
            f.labels = texts(o.value(QStringLiteral("labels")).toArray());
            for (const auto& set : o.value(QStringLiteral("arguments")).toArray()) f.arguments << texts(set.toArray());
            if (f.method.isEmpty() || f.arguments.isEmpty()) continue;
            r = setGameFunction(f);
        } else if (o.contains(QStringLiteral("readyMade"))) {
            addLuaCheat(o.value(QStringLiteral("name")).toString(), o.value(QStringLiteral("readyMade")).toString());
            r = static_cast<int>(rows_.size()) - 1;
        } else {
            r = rowOf.value(o.value(QStringLiteral("key")).toString(), -1);
            if (r < 0 || !(table_->item(r, NameColumn)->flags() & Qt::ItemIsEnabled)) continue;  // gone, or unusable now
            table_->item(r, NameColumn)->setText(o.value(QStringLiteral("name")).toString());
            if (rows_.at(r).kind == Row::Kind::Value) {
                if (o.contains(QStringLiteral("value"))) table_->item(r, ValueColumn)->setText(o.value(QStringLiteral("value")).toString());
                setChecked(r, RestoreColumn, o.value(QStringLiteral("putBack")));
                setChecked(r, EditableColumn, o.value(QStringLiteral("canChange")));
            }
        }
        setChecked(r, NameColumn, o.value(QStringLiteral("on")));
        table_->item(r, HotkeyColumn)->setText(o.value(QStringLiteral("hotkey")).toString());
    }
    // Choices, for cheats whose rows are all still there (and still make up that cheat).
    for (const auto& value : settings.value(QStringLiteral("choices")).toArray()) {
        const QJsonObject c = value.toObject();
        QList<int> members;
        for (const auto& k : c.value(QStringLiteral("rows")).toArray()) members << rowOf.value(k.toString(), -1);
        if (members.isEmpty() || members.contains(-1) || cheatRows(members.front()) != members) continue;
        QList<QStringList> values;
        for (const auto& set : c.value(QStringLiteral("values")).toArray()) values << texts(set.toArray());
        QString ignored;
        setChoices(members.front(), texts(c.value(QStringLiteral("labels")).toArray()), values, &ignored);
    }
    updateButtons();
}

QList<int> ExportTrainerDialog::selectedRows() const {
    QList<int> rows;
    for (const QModelIndex& index : table_->selectionModel()->selectedRows()) rows << index.row();
    std::sort(rows.begin(), rows.end());
    return rows;
}

QList<int> ExportTrainerDialog::cheatRows(int row) const {
    if (row < 0 || row >= rows_.size() || rows_.at(row).kind != Row::Kind::Value) return {};
    auto ticked = [&](int r) { return table_->item(r, NameColumn)->checkState() == Qt::Checked; };
    if (!ticked(row)) return {};
    const QString name = table_->item(row, NameColumn)->text().trimmed();
    QList<int> out;
    for (int r = 0; r < rows_.size(); ++r) {
        if (rows_.at(r).kind != Row::Kind::Value || !ticked(r)) continue;
        if (table_->item(r, NameColumn)->text().trimmed().compare(name, Qt::CaseInsensitive) == 0) out << r;
    }
    if (name.isEmpty() || out.isEmpty() || out.front() != row) return {};
    return out;
}

bool ExportTrainerDialog::combine(const QList<int>& rows, const QString& name, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    QList<int> values;
    for (const int r : rows) {
        if (r >= 0 && r < rows_.size() && rows_.at(r).kind == Row::Kind::Value &&
            (table_->item(r, NameColumn)->flags() & Qt::ItemIsEnabled)) {
            values << r;
        }
    }
    if (values.size() < 2) return fail(tr("Select two or more values to combine (scripts can't be combined)."));
    if (name.trimmed().isEmpty()) return fail(tr("Give the combined cheat a name."));
    // One hotkey for all: the first one that has one.
    QString key;
    for (const int r : values) {
        if (key.isEmpty()) key = table_->item(r, HotkeyColumn)->text().trimmed();
    }
    for (int i = 0; i < values.size(); ++i) {
        table_->item(values[i], NameColumn)->setText(name.trimmed());
        table_->item(values[i], NameColumn)->setCheckState(Qt::Checked);
        table_->item(values[i], HotkeyColumn)->setText(i == 0 ? key : QString());
    }
    updateButtons();
    return true;
}

void ExportTrainerDialog::separate(const QList<int>& rows) {
    for (const int r : rows) {
        if (r < 0 || r >= rows_.size() || rows_.at(r).kind != Row::Kind::Value) continue;
        table_->item(r, NameColumn)->setText(rows_.at(r).ownName);
    }
    updateButtons();
}

bool ExportTrainerDialog::setChoices(int row, const QStringList& labels, const QList<QStringList>& values, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    const QList<int> rows = cheatRows(row);
    if (rows.isEmpty()) return fail(tr("Choices are for ticked values (select the first row of a cheat)."));
    if (labels.isEmpty()) {
        choices_.remove(row);
        return true;
    }
    if (values.size() != labels.size()) return fail(tr("Each choice needs its values."));
    for (int k = 0; k < labels.size(); ++k) {
        if (labels[k].trimmed().isEmpty()) return fail(tr("Give each choice a name."));
        if (values[k].size() != rows.size()) return fail(tr("Each choice needs a value for each of the cheat's values."));
        for (int v = 0; v < rows.size(); ++v) {
            const AddressEntry& e = entries_.at(rows_.at(rows[v]).entry);
            try {
                const auto parsed = mmod::parse_value(e.type, values[k][v].trimmed().toStdString());
                if (parsed.has_wildcards()) throw std::invalid_argument("??");
            } catch (const std::exception&) {
                return fail(tr("Choice \"%1\": \"%2\" isn't a value for %3.")
                                .arg(labels[k], values[k][v], table_->item(rows[v], KindColumn)->text()));
            }
        }
    }
    choices_[row] = Choices{rows, labels, values};
    // The cheat starts with the first choice: shown as its values.
    for (int v = 0; v < rows.size(); ++v) table_->item(rows[v], ValueColumn)->setText(values.front()[v].trimmed());
    table_->item(row, KindColumn)->setText(table_->item(row, KindColumn)->text().section(QStringLiteral(" · "), 0, 0) +
                                           tr(" · %n choice(s)", nullptr, static_cast<int>(labels.size())));
    return true;
}

void ExportTrainerDialog::updateButtons() {
    if (!combineButton_) return;
    const QList<int> rows = selectedRows();
    int values = 0;
    for (const int r : rows) values += rows_.at(r).kind == Row::Kind::Value ? 1 : 0;
    combineButton_->setEnabled(values >= 2);
    separateButton_->setEnabled(values >= 1);
    choicesButton_->setEnabled(rows.size() >= 1 && !cheatRows(rows.front()).isEmpty());
}

void ExportTrainerDialog::editChoices() {
    const QList<int> selected = selectedRows();
    if (selected.isEmpty()) return;
    const int first = selected.front();
    const QList<int> rows = cheatRows(first);
    if (rows.isEmpty()) return;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Choices for %1").arg(table_->item(first, NameColumn)->text().trimmed()));
    dialog.resize(560, 320);
    auto* layout = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(tr("People pick one of these in the trainer. Each row is a choice: its name, then what each "
                                "value is set to. The first one is where the trainer starts. No rows: no choices."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* grid = new QTableWidget(0, 1 + static_cast<int>(rows.size()), &dialog);
    grid->setObjectName(QStringLiteral("choicesTable"));
    QStringList headers{tr("Choice")};
    for (const int r : rows) {
        const AddressEntry& e = entries_.at(rows_.at(r).entry);
        headers << (e.description.isEmpty() ? addressText(e) : e.description);
    }
    grid->setHorizontalHeaderLabels(headers);
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto addChoice = [&](const QString& label, const QStringList& values) {
        const int at = grid->rowCount();
        grid->insertRow(at);
        grid->setItem(at, 0, new QTableWidgetItem(label));
        for (int v = 0; v < values.size(); ++v) grid->setItem(at, v + 1, new QTableWidgetItem(values[v]));
    };
    const auto existing = choices_.constFind(first);
    if (existing != choices_.cend() && existing->rows == rows) {
        for (int k = 0; k < existing->labels.size(); ++k) addChoice(existing->labels[k], existing->values[k]);
    } else {
        QStringList now;
        for (const int r : rows) now << table_->item(r, ValueColumn)->text();
        addChoice(tr("Normal"), now);
    }
    layout->addWidget(grid, 1);
    auto* rowButtons = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add choice"));
    auto* remove = new QPushButton(tr("Remove choice"));
    rowButtons->addWidget(add);
    rowButtons->addWidget(remove);
    rowButtons->addStretch(1);
    layout->addLayout(rowButtons);
    connect(add, &QPushButton::clicked, &dialog, [&] {
        QStringList values;
        const int last = grid->rowCount() - 1;
        for (int v = 0; v < rows.size(); ++v) {
            values << (last >= 0 && grid->item(last, v + 1) ? grid->item(last, v + 1)->text() : QString());
        }
        addChoice(tr("Choice %1").arg(grid->rowCount() + 1), values);
        grid->editItem(grid->item(grid->rowCount() - 1, 0));
    });
    connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (grid->currentRow() >= 0) grid->removeRow(grid->currentRow());
    });
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(box);
    connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(box, &QDialogButtonBox::accepted, &dialog, [&] {
        QStringList labels;
        QList<QStringList> values;
        for (int k = 0; k < grid->rowCount(); ++k) {
            labels << (grid->item(k, 0) ? grid->item(k, 0)->text().trimmed() : QString());
            QStringList row;
            for (int v = 0; v < rows.size(); ++v) row << (grid->item(k, v + 1) ? grid->item(k, v + 1)->text() : QString());
            values << row;
        }
        QString error;
        if (!setChoices(first, labels, values, &error)) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), error);
            return;
        }
        dialog.accept();
    });
    dialog.exec();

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
