#include "dissect_panel.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cstring>

#include <mmod/core/unreal_path.hpp>

#include "address_list.hpp"
#include "format.hpp"
#include "target_text.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

constexpr qint64 kHighlightMs = 1500;
constexpr int kFieldRole = Qt::UserRole + 1;  // on the Offset cell: index into def_.fields
constexpr int kMaxSize = 0x4000;

struct TypeChoice {
    const char* label;
    mmod::ValueType type;
    int length;
    bool pointer;
};
constexpr TypeChoice kTypes[] = {
    {"4 Bytes", mmod::ValueType::Int32, 4, false},  {"Float", mmod::ValueType::Float, 4, false},
    {"Double", mmod::ValueType::Double, 8, false},  {"8 Bytes", mmod::ValueType::Int64, 8, false},
    {"Pointer", mmod::ValueType::Int64, 8, true},   {"2 Bytes", mmod::ValueType::Int16, 2, false},
    {"Byte", mmod::ValueType::Int8, 1, false},      {"Text (16 chars)", mmod::ValueType::Text, 16, false},
    {"UTF-16 text (16 chars)", mmod::ValueType::Text16, 32, false}, {"True/false", mmod::ValueType::Bool, 1, false},
};

QString typeName(const mmod::StructField& f) {
    if (f.pointer) return QObject::tr("Pointer");
    QString t = typeLabel(f.type, f.length);
    if (!f.note.empty()) {
        QString note = QString::fromStdString(f.note);
        if (note.endsWith(QLatin1String("Property"))) note.chop(8);
        if (f.type == mmod::ValueType::Bytes) return note;  // Struct, Map, Name...: the engine type says more
        if (note.compare(t, Qt::CaseInsensitive) != 0 && note != QLatin1String("Int")) t += QStringLiteral("  (%1)").arg(note);
    }
    return t;
}

mmod::PointerPath withOffset(mmod::PointerPath path, std::int64_t offset) {
    if (path.offsets.empty()) {
        path.base += static_cast<mmod::Address>(offset);
    } else {
        path.offsets.back() += offset;
    }
    return path;
}

QJsonObject fieldJson(const mmod::StructField& f) {
    QJsonObject o;
    o["offset"] = f.offset;
    o["name"] = QString::fromStdString(f.name);
    o["type"] = QString::fromUtf8(mmod::to_string(f.type).data(), static_cast<qsizetype>(mmod::to_string(f.type).size()));
    o["length"] = f.length;
    if (f.pointer) o["pointer"] = true;
    if (!f.note.empty()) o["note"] = QString::fromStdString(f.note);
    return o;
}

}  // namespace

DissectPanel::DissectPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);

    auto* top = new QHBoxLayout;
    backButton_ = new QPushButton(tr("Back"));
    backButton_->setObjectName(QStringLiteral("dissectBackButton"));
    addressEdit_ = new QLineEdit;
    addressEdit_->setObjectName(QStringLiteral("dissectAddressEdit"));
    addressEdit_->setPlaceholderText(tr("Address, Game.exe+1A2B0, a pointer chain, or an Unreal path like player.PlayerInventory"));
    addressEdit_->setClearButtonEnabled(true);
    auto* go = new QPushButton(tr("Dissect"));
    go->setObjectName(QStringLiteral("dissectGoButton"));
    top->addWidget(backButton_);
    top->addWidget(addressEdit_, 1);
    top->addWidget(go);
    layout->addLayout(top);

    auto* layoutRow = new QHBoxLayout;
    layoutRow->addWidget(new QLabel(tr("Layout:")));
    layoutCombo_ = new QComboBox;
    layoutCombo_->setObjectName(QStringLiteral("dissectLayoutCombo"));
    layoutCombo_->setMinimumWidth(260);
    layoutRow->addWidget(layoutCombo_);
    layoutRow->addWidget(new QLabel(tr("Size:")));
    sizeSpin_ = new QSpinBox;
    sizeSpin_->setObjectName(QStringLiteral("dissectSizeSpin"));
    sizeSpin_->setRange(4, kMaxSize);
    sizeSpin_->setDisplayIntegerBase(16);
    sizeSpin_->setPrefix(QStringLiteral("0x"));
    sizeSpin_->setValue(0x100);
    sizeSpin_->setToolTip(tr("How many bytes to lay out when guessing"));
    layoutRow->addWidget(sizeSpin_);
    saveButton_ = new QPushButton(tr("Save layout as…"));
    saveButton_->setObjectName(QStringLiteral("dissectSaveButton"));
    deleteButton_ = new QPushButton(tr("Delete layout"));
    deleteButton_->setObjectName(QStringLiteral("dissectDeleteButton"));
    layoutRow->addWidget(saveButton_);
    layoutRow->addWidget(deleteButton_);
    layoutRow->addStretch(1);
    layout->addLayout(layoutRow);

    auto* snapRow = new QHBoxLayout;
    snapAButton_ = new QPushButton(tr("Snapshot A"));
    snapAButton_->setObjectName(QStringLiteral("dissectSnapshotAButton"));
    snapAButton_->setToolTip(tr("Remember the values now (e.g. before something happens in the game)"));
    snapBButton_ = new QPushButton(tr("Snapshot B"));
    snapBButton_->setObjectName(QStringLiteral("dissectSnapshotBButton"));
    snapBButton_->setToolTip(tr("Remember the values again; fields that differ from A are highlighted"));
    clearButton_ = new QPushButton(tr("Clear"));
    clearButton_->setObjectName(QStringLiteral("dissectClearButton"));
    filterCombo_ = new QComboBox;
    filterCombo_->setObjectName(QStringLiteral("dissectFilterCombo"));
    filterCombo_->addItems({tr("Show all fields"), tr("Only changed (A → B)"), tr("Only unchanged (A → B)")});
    statusLabel_ = new QLabel;
    statusLabel_->setObjectName(QStringLiteral("dissectStatusLabel"));
    statusLabel_->setForegroundRole(QPalette::PlaceholderText);
    snapRow->addWidget(snapAButton_);
    snapRow->addWidget(snapBButton_);
    snapRow->addWidget(clearButton_);
    snapRow->addWidget(filterCombo_);
    snapRow->addWidget(statusLabel_, 1);
    layout->addLayout(snapRow);

    table_ = new QTableWidget(0, ColumnCount, this);
    table_->setObjectName(QStringLiteral("dissectTable"));
    table_->setHorizontalHeaderLabels({tr("Offset"), tr("Name"), tr("Type"), tr("Value"), tr("A"), tr("B")});
    table_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->setWordWrap(false);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(20);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(OffsetColumn, 80);
    table_->setColumnWidth(NameColumn, 280);
    table_->setColumnWidth(TypeColumn, 220);
    table_->setColumnWidth(ValueColumn, 260);
    table_->setColumnWidth(AColumn, 200);
    layout->addWidget(table_, 1);

    timer_ = new QTimer(this);
    timer_->setInterval(250);
    connect(timer_, &QTimer::timeout, this, &DissectPanel::refresh);

    connect(go, &QPushButton::clicked, this, [this] {
        QString error;
        if (!dissect(addressEdit_->text(), &error)) QMessageBox::warning(this, tr("Dissect"), error);
    });
    connect(addressEdit_, &QLineEdit::returnPressed, go, &QPushButton::click);
    connect(backButton_, &QPushButton::clicked, this, [this] {
        if (history_.isEmpty()) return;
        const auto [text, at] = history_.takeLast();
        if (!dissect(text)) dissectAddress(at);
        history_.removeLast();  // dissect() pushed the page we just left
        updateControls();
    });
    connect(layoutCombo_, &QComboBox::activated, this, [this](int index) {
        const QString kind = layoutCombo_->itemData(index).toString();
        if (kind == QLatin1String("guess")) {
            guessLayout();
        } else if (kind == QLatin1String("unreal")) {
            if (!useUnrealLayout()) statusLabel_->setText(tr("That address isn't an Unreal object."));
        } else {
            applyLayout(layoutCombo_->itemText(index));
        }
    });
    connect(sizeSpin_, &QSpinBox::editingFinished, this, [this] {
        if (layoutCombo_->currentData().toString() == QLatin1String("guess") && address_) guessLayout();
    });
    connect(saveButton_, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save layout"), tr("Name for this layout:"), QLineEdit::Normal,
                                                   QString::fromStdString(def_.name), &ok);
        if (ok && !name.trimmed().isEmpty()) saveLayout(name.trimmed());
    });
    connect(deleteButton_, &QPushButton::clicked, this, [this] { deleteLayout(layoutCombo_->currentText()); });
    connect(snapAButton_, &QPushButton::clicked, this, [this] { takeSnapshot(false); });
    connect(snapBButton_, &QPushButton::clicked, this, [this] { takeSnapshot(true); });
    connect(clearButton_, &QPushButton::clicked, this, &DissectPanel::clearSnapshots);
    connect(filterCombo_, &QComboBox::currentIndexChanged, this, [this](int i) { setFilter(static_cast<Filter>(i)); });
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (filling_ || item->column() != NameColumn) return;
        rename(fieldOfRow(item->row()), item->text());
    });
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int column) {
        const int field = fieldOfRow(row);
        if (field < 0 || column == NameColumn) return;
        const auto& f = def_.fields[static_cast<std::size_t>(field)];
        if (f.pointer) {
            followPointer(field);
            return;
        }
        if (column != ValueColumn) return;
        bool ok = false;
        const QString text = QInputDialog::getText(this, tr("Change value"), tr("New value for %1:").arg(QString::fromStdString(f.name)),
                                                   QLineEdit::Normal, valueText(field), &ok);
        QString error;
        if (ok && !writeValue(field, text, &error)) QMessageBox::warning(this, tr("Change value"), error);
    });
    connect(table_, &QTableWidget::customContextMenuRequested, this, &DissectPanel::contextMenu);

    layoutCombo_->addItem(tr("Guessed from the memory"), QStringLiteral("guess"));
    layoutCombo_->addItem(tr("Unreal class (named fields)"), QStringLiteral("unreal"));
    updateControls();
}

QString DissectPanel::where(mmod::Address address) const {
    return addressWhere(address, modules_);
}

void DissectPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    properties_.clear();
    if (!process_) {
        timer_->stop();
        reader_.reset();
        address_ = 0;
        def_ = {};
        live_ = a_ = b_ = {};
        history_.clear();
        table_->setRowCount(0);
        statusLabel_->clear();
    }
    updateControls();
}

bool DissectPanel::dissect(const QString& text, QString* error) {
    QString problem;
    const auto at = resolveTargetText(text, process_, modules_, reader_.get(), &problem);
    if (!at) {
        if (error) *error = problem;
        return false;
    }
    if (address_) history_.append({pathText_, address_});
    pathText_ = text.trimmed();
    address_ = *at;
    addressEdit_->setText(pathText_);
    // How to find it again: the pointer chain / Unreal path, or the plain address.
    path_ = {L"", *at, {}};
    std::optional<mmod::StructDef> layout;
    if (isUnrealPathText(text) && reader_) {
        if (const auto t = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.trimmed().toStdString())) {
            path_ = t->path;
            if (t->is_object) {
                layout = mmod::StructDef{reader_->object_name(reader_->class_of(*at)), 0,
                                         mmod::unreal::struct_fields(*reader_, reader_->class_of(*at))};
            } else if (t->property.is_struct()) {
                layout = mmod::StructDef{reader_->object_name(t->property.struct_type), 0,
                                         mmod::unreal::struct_fields(*reader_, t->property.struct_type)};
            } else if (t->property.is_object()) {
                // A field holding an object (player.PlayerInventory): dissect the object itself.
                const auto object = process_->read<mmod::Address>(*at).value_or(0);
                if (object && reader_->is_object(object)) {
                    address_ = object;
                    path_.offsets.push_back(0);
                    layout = mmod::StructDef{reader_->object_name(reader_->class_of(object)), 0,
                                             mmod::unreal::struct_fields(*reader_, reader_->class_of(object))};
                }
            }
        }
    } else {
        AddressEntry e;
        if (parseAddressText(text, &e.module, &e.offset, &e.offsets)) path_ = e.path();
        if (reader_ && reader_->is_object(*at)) {
            layout = mmod::StructDef{reader_->object_name(reader_->class_of(*at)), 0,
                                     mmod::unreal::struct_fields(*reader_, reader_->class_of(*at))};
        }
    }
    clearSnapshots();
    if (layout && !layout->fields.empty()) {
        layout->size = layout->fields.back().end();
        showLayout(*layout, tr("Unreal class %1").arg(QString::fromStdString(layout->name)));
        layoutCombo_->setCurrentIndex(layoutCombo_->findData(QStringLiteral("unreal")));
    } else {
        guessLayout();
    }
    timer_->start();
    updateControls();
    return true;
}

void DissectPanel::dissectAddress(mmod::Address address) {
    dissect(QStringLiteral("0x%1").arg(address, 0, 16).toUpper().replace(QLatin1String("0X"), QLatin1String("0x")));
}

bool DissectPanel::dissectUnrealStruct(mmod::Address address, mmod::Address structType, const QString& label) {
    if (!process_ || !reader_ || !address) return false;
    mmod::StructDef def{reader_->object_name(structType), 0, mmod::unreal::struct_fields(*reader_, structType)};
    if (def.fields.empty()) return false;
    if (address_) history_.append({pathText_, address_});
    address_ = address;
    path_ = {L"", address, {}};
    pathText_ = QStringLiteral("0x%1").arg(address, 0, 16).toUpper().replace(QLatin1String("0X"), QLatin1String("0x"));
    addressEdit_->setText(pathText_);
    clearSnapshots();
    def.size = def.fields.back().end();
    showLayout(def, tr("%1 (Unreal struct %2)").arg(label, QString::fromStdString(def.name)));
    layoutCombo_->setCurrentIndex(layoutCombo_->findData(QStringLiteral("unreal")));
    timer_->start();
    updateControls();
    return true;
}

void DissectPanel::guessLayout() {
    if (!process_ || !address_) return;
    mmod::StructDef def;
    def.name = "Guessed";
    def.size = sizeSpin_->value();
    def.fields = mmod::guess_fields(*process_, address_, def.size);
    showLayout(def, tr("guessed from the memory"));
    layoutCombo_->setCurrentIndex(layoutCombo_->findData(QStringLiteral("guess")));
}

bool DissectPanel::useUnrealLayout() {
    if (!process_ || !reader_ || !reader_->is_object(address_)) return false;
    const mmod::Address cls = reader_->class_of(address_);
    mmod::StructDef def{reader_->object_name(cls), 0, mmod::unreal::struct_fields(*reader_, cls)};
    if (def.fields.empty()) return false;
    def.size = def.fields.back().end();
    showLayout(def, tr("Unreal class %1").arg(QString::fromStdString(def.name)));
    layoutCombo_->setCurrentIndex(layoutCombo_->findData(QStringLiteral("unreal")));
    return true;
}

void DissectPanel::showLayout(mmod::StructDef def, const QString& source) {
    def_ = std::move(def);
    std::stable_sort(def_.fields.begin(), def_.fields.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });
    if (!def_.fields.empty()) def_.size = std::max(def_.size, def_.fields.back().end());
    changedAt_.assign(def_.fields.size(), 0);
    live_ = process_ ? mmod::take_snapshot(*process_, address_, def_.size) : mmod::Snapshot{};
    statusLabel_->setText(tr("%1 at %2: %n field(s), %3", nullptr, static_cast<int>(def_.fields.size()))
                              .arg(pathText_, where(address_), source));
    fillTable();
}

QString DissectPanel::fieldValue(const mmod::StructField& f, const mmod::Snapshot& snap) const {
    if (snap.empty()) return {};
    const auto bytes = snap.field_bytes(f);
    if (bytes.empty()) return QStringLiteral("??");
    QString text = QString::fromStdString(mmod::format_field(f, bytes));
    // Unreal fields read through the engine's own formatting (names, objects, counts...).
    if (f.source && reader_ && &snap == &live_ && (f.type == mmod::ValueType::Bytes || f.pointer)) {
        auto it = properties_.find(f.source);
        if (it == properties_.end()) it = properties_.insert(f.source, reader_->read_property(f.source));
        const std::string engine = reader_->format_value(address_, *it);
        if (!engine.empty()) text = QString::fromStdString(engine);
    } else if (f.pointer) {
        std::uint64_t target = 0;
        std::memcpy(&target, bytes.data(), 8);
        if (const auto* module = modules_.find(target)) {
            text += QStringLiteral("  (%1)").arg(formatModuleOffset(QString::fromStdWString(module->name), target - module->base));
        } else if (reader_ && target && reader_->is_object(target)) {
            text += QStringLiteral("  → %1 (%2)").arg(QString::fromStdString(reader_->object_name(target)),
                                                      QString::fromStdString(reader_->class_name(target)));
        }
    }
    return text;
}

QString DissectPanel::valueText(int fieldIndex) const {
    if (fieldIndex < 0 || fieldIndex >= static_cast<int>(def_.fields.size())) return {};
    return fieldValue(def_.fields[static_cast<std::size_t>(fieldIndex)], live_);
}

void DissectPanel::fillTable() {
    filling_ = true;
    table_->setRowCount(0);
    for (int i = 0; i < static_cast<int>(def_.fields.size()); ++i) {
        const auto& f = def_.fields[static_cast<std::size_t>(i)];
        const bool changed = !a_.empty() && !b_.empty() && mmod::field_changed(f, a_, b_);
        if (filter_ == Filter::Changed && !changed) continue;
        if (filter_ == Filter::Unchanged && (changed || a_.empty() || b_.empty())) continue;
        const int row = table_->rowCount();
        table_->insertRow(row);
        auto* offset = new QTableWidgetItem(QStringLiteral("0x%1").arg(f.offset, 4, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x")));
        offset->setData(kFieldRole, i);
        offset->setFlags(offset->flags() & ~Qt::ItemIsEditable);
        auto* name = new QTableWidgetItem(QString::fromStdString(f.name));
        name->setToolTip(tr("Double-click to rename"));
        auto* type = new QTableWidgetItem(typeName(f));
        type->setFlags(type->flags() & ~Qt::ItemIsEditable);
        table_->setItem(row, OffsetColumn, offset);
        table_->setItem(row, NameColumn, name);
        table_->setItem(row, TypeColumn, type);
        for (const int c : {static_cast<int>(ValueColumn), static_cast<int>(AColumn), static_cast<int>(BColumn)}) {
            auto* item = new QTableWidgetItem;
            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            table_->setItem(row, c, item);
        }
        updateRow(row);
    }
    filling_ = false;
}

void DissectPanel::updateRow(int row) {
    const int field = fieldOfRow(row);
    if (field < 0) return;
    const auto& f = def_.fields[static_cast<std::size_t>(field)];
    const qint64 ms = QDateTime::currentMSecsSinceEpoch();
    const bool recent = ms - changedAt_[static_cast<std::size_t>(field)] < kHighlightMs;
    const bool changed = !a_.empty() && !b_.empty() && mmod::field_changed(f, a_, b_);
    const QColor changeColor = changedValueColor(palette());

    auto set = [&](int column, const QString& text) {
        auto* item = table_->item(row, column);
        if (item && item->text() != text) {
            item->setText(text);
            item->setToolTip(text);
        }
    };
    set(ValueColumn, fieldValue(f, live_));
    set(AColumn, fieldValue(f, a_));
    set(BColumn, fieldValue(f, b_));
    if (auto* value = table_->item(row, ValueColumn)) value->setForeground(recent ? changeColor : palette().color(QPalette::Text));
    for (int c = 0; c < ColumnCount; ++c) {
        if (auto* item = table_->item(row, c)) {
            item->setBackground(changed ? QColor(changeColor.red(), changeColor.green(), changeColor.blue(), 45) : QBrush());
        }
    }
}

void DissectPanel::refresh() {
    if (!process_ || !address_ || def_.fields.empty()) return;
    const auto now = mmod::take_snapshot(*process_, address_, def_.size);
    const qint64 ms = QDateTime::currentMSecsSinceEpoch();
    for (std::size_t i = 0; i < def_.fields.size(); ++i) {
        if (mmod::field_changed(def_.fields[i], live_, now)) changedAt_[i] = ms;
    }
    live_ = now;
    filling_ = true;
    for (int row = 0; row < table_->rowCount(); ++row) updateRow(row);
    filling_ = false;
}

int DissectPanel::fieldOfRow(int row) const {
    const auto* item = row >= 0 ? table_->item(row, OffsetColumn) : nullptr;
    return item ? item->data(kFieldRole).toInt() : -1;
}

int DissectPanel::rowOfOffset(int offset) const {
    for (int row = 0; row < table_->rowCount(); ++row) {
        const int field = fieldOfRow(row);
        if (field >= 0 && def_.fields[static_cast<std::size_t>(field)].offset == offset) return row;
    }
    return -1;
}

void DissectPanel::takeSnapshot(bool b) {
    if (!process_ || !address_) return;
    (b ? b_ : a_) = mmod::take_snapshot(*process_, address_, def_.size);
    if (!a_.empty() && !b_.empty()) {
        int changed = 0;
        for (const auto& f : def_.fields) changed += mmod::field_changed(f, a_, b_) ? 1 : 0;
        statusLabel_->setText(tr("%n field(s) changed between A and B.", nullptr, changed));
        emit logMessage(tr("Dissect %1: %n field(s) changed between snapshots A and B.", nullptr, changed).arg(pathText_));
    } else {
        statusLabel_->setText(b ? tr("Snapshot B taken. Take A too to compare.")
                                : tr("Snapshot A taken. Do something in the game, then take Snapshot B."));
    }
    fillTable();
    updateControls();
}

void DissectPanel::clearSnapshots() {
    a_ = b_ = {};
    if (filter_ != Filter::All) {
        filter_ = Filter::All;
        const QSignalBlocker block(filterCombo_);
        filterCombo_->setCurrentIndex(0);
    }
    fillTable();
    updateControls();
}

void DissectPanel::setFilter(Filter filter) {
    filter_ = filter;
    if (filterCombo_->currentIndex() != static_cast<int>(filter)) {
        const QSignalBlocker block(filterCombo_);
        filterCombo_->setCurrentIndex(static_cast<int>(filter));
    }
    fillTable();
}

void DissectPanel::retype(int index, mmod::ValueType type, int length, bool pointer) {
    if (index < 0 || index >= static_cast<int>(def_.fields.size())) return;
    auto& f = def_.fields[static_cast<std::size_t>(index)];
    const std::int32_t oldEnd = f.end();
    f.type = type;
    f.length = length;
    f.pointer = pointer;
    f.note.clear();
    f.source = 0;
    const std::int32_t newEnd = f.end();
    const std::int32_t start = f.offset;
    // Remove the fields the wider field now covers; fill a gap left by a narrower one.
    std::erase_if(def_.fields, [&](const mmod::StructField& g) { return g.offset > start && g.offset < newEnd; });
    for (std::int32_t at = newEnd; at < oldEnd;) {
        mmod::StructField filler;
        filler.offset = at;
        filler.length = (at % 4 == 0 && at + 4 <= oldEnd) ? 4 : 1;
        filler.type = filler.length == 4 ? mmod::ValueType::Int32 : mmod::ValueType::Int8;
        filler.name = mmod::default_field_name(at);
        def_.fields.push_back(filler);
        at += filler.length;
    }
    std::stable_sort(def_.fields.begin(), def_.fields.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });
    def_.size = std::max(def_.size, newEnd);
    changedAt_.assign(def_.fields.size(), 0);
    live_ = mmod::take_snapshot(*process_, address_, def_.size);
    fillTable();
}

void DissectPanel::rename(int index, const QString& name) {
    if (index < 0 || index >= static_cast<int>(def_.fields.size()) || name.trimmed().isEmpty()) return;
    def_.fields[static_cast<std::size_t>(index)].name = name.trimmed().toStdString();
}

bool DissectPanel::writeValue(int index, const QString& text, QString* error) {
    if (!process_ || index < 0 || index >= static_cast<int>(def_.fields.size())) return false;
    const auto& f = def_.fields[static_cast<std::size_t>(index)];
    try {
        auto type = f.pointer ? mmod::ValueType::Int64 : f.type;
        QString input = text.trimmed();
        if (f.pointer && input.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
            input = QString::number(input.mid(2).toULongLong(nullptr, 16));
        }
        auto parsed = mmod::parse_value(type, input.toStdString());
        if (parsed.has_wildcards()) throw std::invalid_argument("Wildcards can't be written.");
        if (static_cast<int>(parsed.bytes.size()) > f.length) parsed.bytes.resize(static_cast<std::size_t>(f.length));
        if (!process_->write(address_ + static_cast<mmod::Address>(f.offset), parsed.bytes.data(), parsed.bytes.size())) {
            throw std::invalid_argument("The write failed.");
        }
    } catch (const std::invalid_argument& e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
    emit logMessage(tr("Set %1.%2 to %3.").arg(pathText_, QString::fromStdString(f.name), text.trimmed()));
    refresh();
    return true;
}

mmod::PointerPath DissectPanel::fieldPath(const mmod::StructField& f) const {
    return withOffset(path_, f.offset);
}

void DissectPanel::followPointer(int index) {
    const auto& f = def_.fields[static_cast<std::size_t>(index)];
    const auto bytes = live_.field_bytes(f);
    if (bytes.size() < 8) return;
    std::uint64_t target = 0;
    std::memcpy(&target, bytes.data(), 8);
    if (!target) {
        statusLabel_->setText(tr("%1 is null.").arg(QString::fromStdString(f.name)));
        return;
    }
    // Keep a readable path when we have one: Unreal paths get the field name, chains an offset.
    QString next;
    if (isUnrealPathText(pathText_) && f.source && f.note == "ObjectProperty") {
        next = pathText_ + QLatin1Char('.') + QString::fromStdString(f.name);
    } else {
        next = QStringLiteral("0x%1").arg(target, 0, 16).toUpper().replace(QLatin1String("0X"), QLatin1String("0x"));
    }
    QString error;
    if (!dissect(next, &error)) statusLabel_->setText(error);
}

void DissectPanel::contextMenu(const QPoint& position) {
    const int row = table_->rowAt(position.y());
    const int index = fieldOfRow(row);
    if (index < 0) return;
    const auto f = def_.fields[static_cast<std::size_t>(index)];
    const mmod::Address at = address_ + static_cast<mmod::Address>(f.offset);
    QMenu menu(this);
    if (f.pointer) menu.addAction(tr("Dissect what it points to"), this, [this, index] { followPointer(index); });
    menu.addAction(tr("Change value…"), this, [this, row] { emit table_->cellDoubleClicked(row, ValueColumn); })
        ->setEnabled(!f.pointer && f.type != mmod::ValueType::Bytes);
    menu.addAction(tr("Rename…"), this, [this, row] { table_->editItem(table_->item(row, NameColumn)); });
    auto* types = menu.addMenu(tr("Change type"));
    for (const auto& choice : kTypes) {
        types->addAction(tr(choice.label), this, [this, index, choice] { retype(index, choice.type, choice.length, choice.pointer); });
    }
    menu.addSeparator();
    menu.addAction(tr("Add to address list"), this, [this, f] {
        const auto type = f.pointer ? mmod::ValueType::Int64 : f.type;
        emit addRequested(fieldPath(f), type == mmod::ValueType::Bytes ? mmod::ValueType::Bytes : type, f.length,
                          pathText_ + QLatin1Char('.') + QString::fromStdString(f.name));
    });
    menu.addAction(tr("Browse memory here"), this, [this, at] { emit browseMemoryRequested(at); });
    const int size = std::clamp(f.length, 1, 8);
    menu.addAction(tr("Find out what writes to this field"), this, [this, at, size] { emit watchRequested(at, size, mmod::WatchKind::Writes); });
    menu.addAction(tr("Find out what accesses this field"), this, [this, at, size] { emit watchRequested(at, size, mmod::WatchKind::Accesses); });
    menu.addSeparator();
    menu.addAction(tr("Copy address"), this, [this, at] { QApplication::clipboard()->setText(where(at)); });
    menu.exec(table_->viewport()->mapToGlobal(position));
}

// ---- Saved layouts ----------------------------------------------------------------------

bool DissectPanel::saveLayout(const QString& name) {
    if (def_.fields.empty()) return false;
    mmod::StructDef def = def_;
    def.name = name.toStdString();
    for (auto& f : def.fields) f.source = 0;  // engine handles don't survive a restart
    const auto it = std::find_if(saved_.begin(), saved_.end(), [&](const auto& d) { return d.name == def.name; });
    if (it != saved_.end()) {
        *it = def;
    } else {
        saved_.append(def);
        layoutCombo_->addItem(name, QStringLiteral("saved"));
    }
    layoutCombo_->setCurrentIndex(layoutCombo_->findText(name));
    def_.name = def.name;
    emit logMessage(tr("Saved the layout %1 (%n field(s)).", nullptr, static_cast<int>(def.fields.size())).arg(name));
    emit layoutsChanged();
    updateControls();
    return true;
}

bool DissectPanel::applyLayout(const QString& name) {
    const auto it = std::find_if(saved_.begin(), saved_.end(), [&](const auto& d) { return d.name == name.toStdString(); });
    if (it == saved_.end() || !address_) return false;
    showLayout(*it, tr("layout %1").arg(name));
    layoutCombo_->setCurrentIndex(layoutCombo_->findText(name));
    updateControls();
    return true;
}

void DissectPanel::deleteLayout(const QString& name) {
    const auto removed = saved_.removeIf([&](const mmod::StructDef& d) { return d.name == name.toStdString(); });
    if (!removed) return;
    const int index = layoutCombo_->findText(name);
    if (index >= 2) layoutCombo_->removeItem(index);
    emit layoutsChanged();
    updateControls();
}

QStringList DissectPanel::layoutNames() const {
    QStringList out;
    for (const auto& d : saved_) out << QString::fromStdString(d.name);
    return out;
}

std::optional<mmod::StructDef> DissectPanel::savedLayout(const QString& name) const {
    for (const auto& d : saved_) {
        if (QString::fromStdString(d.name).compare(name, Qt::CaseInsensitive) == 0) return d;
    }
    return std::nullopt;
}

QJsonArray DissectPanel::layoutsJson() const {
    QJsonArray out;
    for (const auto& d : saved_) {
        QJsonObject o;
        o["name"] = QString::fromStdString(d.name);
        o["size"] = d.size;
        QJsonArray fields;
        for (const auto& f : d.fields) fields.append(fieldJson(f));
        o["fields"] = fields;
        out.append(o);
    }
    return out;
}

bool DissectPanel::loadLayoutsJson(const QJsonArray& json, QString* error) {
    QList<mmod::StructDef> loaded;
    for (const auto& value : json) {
        const QJsonObject o = value.toObject();
        mmod::StructDef d;
        d.name = o.value("name").toString().toStdString();
        d.size = o.value("size").toInt();
        for (const auto& fv : o.value("fields").toArray()) {
            const QJsonObject fo = fv.toObject();
            mmod::StructField f;
            f.offset = fo.value("offset").toInt();
            f.name = fo.value("name").toString().toStdString();
            const auto type = mmod::value_type_from_string(fo.value("type").toString().toStdString());
            if (!type) {
                if (error) *error = tr("Layout %1 has a field of unknown type.").arg(QString::fromStdString(d.name));
                return false;
            }
            f.type = *type;
            f.length = fo.value("length").toInt(static_cast<int>(mmod::fixed_size(*type)));
            f.pointer = fo.value("pointer").toBool();
            f.note = fo.value("note").toString().toStdString();
            d.fields.push_back(f);
        }
        if (d.name.empty()) continue;
        loaded.append(d);
    }
    saved_ = loaded;
    while (layoutCombo_->count() > 2) layoutCombo_->removeItem(2);
    for (const auto& d : saved_) layoutCombo_->addItem(QString::fromStdString(d.name), QStringLiteral("saved"));
    updateControls();
    return true;
}

void DissectPanel::updateControls() {
    const bool ready = process_ && address_;
    backButton_->setEnabled(!history_.isEmpty());
    addressEdit_->setEnabled(process_ != nullptr);
    layoutCombo_->setEnabled(ready);
    saveButton_->setEnabled(ready && !def_.fields.empty());
    deleteButton_->setEnabled(layoutCombo_->currentData().toString() == QLatin1String("saved"));
    snapAButton_->setEnabled(ready);
    snapBButton_->setEnabled(ready);
    clearButton_->setEnabled(!a_.empty() || !b_.empty());
    filterCombo_->setEnabled(!a_.empty() && !b_.empty());
    if (!process_) statusLabel_->setText(tr("Attach to a game, then enter an address or Unreal path to dissect."));
}

}  // namespace mmod::app
