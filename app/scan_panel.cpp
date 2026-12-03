#include "scan_panel.hpp"

#include <QMap>
#include <QCoreApplication>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QMenu>
#include <QComboBox>
#include <QListWidget>
#include <QDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "format.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

constexpr int kAddressRole = Qt::UserRole + 1;   // on the Address cell: the address
constexpr int kPreviousRole = Qt::UserRole + 2;  // on the Previous cell: the bytes

struct ScanTypeInfo {
    mmod::ScanType type;
    const char* label;
};

const ScanTypeInfo kScanTypes[] = {
    {mmod::ScanType::Exact, QT_TRANSLATE_NOOP("ScanPanel", "Exact value")},
    {mmod::ScanType::Bigger, QT_TRANSLATE_NOOP("ScanPanel", "Bigger than…")},
    {mmod::ScanType::Smaller, QT_TRANSLATE_NOOP("ScanPanel", "Smaller than…")},
    {mmod::ScanType::Between, QT_TRANSLATE_NOOP("ScanPanel", "Value between…")},
    {mmod::ScanType::Unknown, QT_TRANSLATE_NOOP("ScanPanel", "Unknown initial value")},
    {mmod::ScanType::Increased, QT_TRANSLATE_NOOP("ScanPanel", "Increased value")},
    {mmod::ScanType::IncreasedBy, QT_TRANSLATE_NOOP("ScanPanel", "Increased value by…")},
    {mmod::ScanType::Decreased, QT_TRANSLATE_NOOP("ScanPanel", "Decreased value")},
    {mmod::ScanType::DecreasedBy, QT_TRANSLATE_NOOP("ScanPanel", "Decreased value by…")},
    {mmod::ScanType::Changed, QT_TRANSLATE_NOOP("ScanPanel", "Changed value")},
    {mmod::ScanType::Unchanged, QT_TRANSLATE_NOOP("ScanPanel", "Unchanged value")},
};

struct ValueTypeInfo {
    mmod::ValueType type;
    const char* label;
};

const ValueTypeInfo kValueTypes[] = {
    {mmod::ValueType::Int8, QT_TRANSLATE_NOOP("ScanPanel", "Byte")},
    {mmod::ValueType::Int16, QT_TRANSLATE_NOOP("ScanPanel", "2 Bytes")},
    {mmod::ValueType::Int32, QT_TRANSLATE_NOOP("ScanPanel", "4 Bytes")},
    {mmod::ValueType::Int64, QT_TRANSLATE_NOOP("ScanPanel", "8 Bytes")},
    {mmod::ValueType::Float, QT_TRANSLATE_NOOP("ScanPanel", "Float")},
    {mmod::ValueType::Double, QT_TRANSLATE_NOOP("ScanPanel", "Double")},
    {mmod::ValueType::Text, QT_TRANSLATE_NOOP("ScanPanel", "Text")},
    {mmod::ValueType::Text16, QT_TRANSLATE_NOOP("ScanPanel", "Text (UTF-16)")},
    {mmod::ValueType::Bytes, QT_TRANSLATE_NOOP("ScanPanel", "Array of bytes")},
    {mmod::ValueType::Bool, QT_TRANSLATE_NOOP("ScanPanel", "True/false")},
};

constexpr int kTypeRole = Qt::UserRole + 7;  // a result's type (All number types)

QString typeName(mmod::ValueType type) {
    for (const auto& info : kValueTypes) {
        if (info.type == type) return QCoreApplication::translate("ScanPanel", info.label);
    }
    return {};
}

QString formatValue(mmod::ValueType type, const std::vector<std::byte>& bytes) {
    return QString::fromStdString(mmod::format_value(type, bytes));
}

QByteArray toByteArray(const std::vector<std::byte>& bytes) {
    return QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
}

}  // namespace

ScanPanel::ScanPanel(QWidget* parent) : QWidget(parent) {
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);

    // ---- Results (left) ----
    auto* left = new QVBoxLayout;
    hintLabel_ = new QLabel(tr("Attach to a process to start scanning: pick one in the Processes "
                               "panel, then press Attach or double-click it."));
    hintLabel_->setObjectName(QStringLiteral("attachHint"));
    hintLabel_->setWordWrap(true);
    hintLabel_->setForegroundRole(QPalette::PlaceholderText);
    countLabel_ = new QLabel;
    countLabel_->setObjectName(QStringLiteral("scanCountLabel"));

    results_ = new QTableWidget(0, 3, this);
    results_->setObjectName(QStringLiteral("scanResultsTable"));
    results_->setHorizontalHeaderLabels({tr("Address"), tr("Value"), tr("Previous")});
    results_->setSelectionBehavior(QAbstractItemView::SelectRows);
    results_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    results_->setContextMenuPolicy(Qt::CustomContextMenu);
    results_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    results_->setAlternatingRowColors(true);
    results_->setWordWrap(false);
    results_->verticalHeader()->hide();
    results_->verticalHeader()->setDefaultSectionSize(22);
    results_->horizontalHeader()->setStretchLastSection(true);
    results_->setColumnWidth(0, 170);
    results_->setColumnWidth(1, 150);
    results_->setToolTip(tr("Double-click a result to add it to the address list. "
                            "Right-click for more."));

    addButton_ = new QPushButton(tr("Add to address list"));
    addButton_->setObjectName(QStringLiteral("addToListButton"));
    addButton_->setEnabled(false);
    auto* resultButtons = new QHBoxLayout;
    resultButtons->addStretch();
    resultButtons->addWidget(addButton_);

    left->addWidget(hintLabel_);
    left->addWidget(countLabel_);
    left->addWidget(results_, 1);
    left->addLayout(resultButtons);
    root->addLayout(left, 1);

    // ---- Controls (right) ----
    auto* controls = new QWidget(this);
    controls->setFixedWidth(330);
    auto* column = new QVBoxLayout(controls);
    column->setContentsMargins(8, 0, 0, 0);

    auto* buttons = new QHBoxLayout;
    firstButton_ = new QPushButton(tr("First Scan"));
    firstButton_->setObjectName(QStringLiteral("firstScanButton"));
    nextButton_ = new QPushButton(tr("Next Scan"));
    nextButton_->setObjectName(QStringLiteral("nextScanButton"));
    buttons->addWidget(firstButton_);
    buttons->addWidget(nextButton_);
    column->addLayout(buttons);
    auto* guide = new QPushButton(tr("Find a value…"));
    guide->setObjectName(QStringLiteral("scanGuideButton"));
    guide->setToolTip(tr("A step-by-step guide to finding one value, such as health, ammo or money"));
    connect(guide, &QPushButton::clicked, this, [this] { openGuide(); });
    column->addWidget(guide);

    form_ = new QFormLayout;
    valueEdit_ = new QLineEdit;
    valueEdit_->setObjectName(QStringLiteral("scanValueEdit"));
    valueEdit_->setPlaceholderText(tr("e.g. 100"));
    value2Edit_ = new QLineEdit;
    value2Edit_->setObjectName(QStringLiteral("scanValue2Edit"));
    scanTypeCombo_ = new QComboBox;
    scanTypeCombo_->setObjectName(QStringLiteral("scanTypeCombo"));
    valueTypeCombo_ = new QComboBox;
    valueTypeCombo_->setObjectName(QStringLiteral("valueTypeCombo"));
    for (const auto& info : kValueTypes) {
        valueTypeCombo_->addItem(tr(info.label), static_cast<int>(info.type));
    }
    valueTypeCombo_->addItem(tr("All number types"), kAllTypes);
    valueTypeCombo_->setItemData(valueTypeCombo_->count() - 1,
                                 tr("Looks for the number as a 2, 4 or 8-byte whole number, a float and a double at "
                                    "once, for when you don't know how the game keeps it"),
                                 Qt::ToolTipRole);
    valueTypeCombo_->setCurrentIndex(valueTypeCombo_->findData(static_cast<int>(mmod::ValueType::Int32)));
    form_->addRow(tr("Value:"), valueEdit_);
    form_->addRow(tr("and:"), value2Edit_);
    form_->addRow(tr("Scan type:"), scanTypeCombo_);
    form_->addRow(tr("Value type:"), valueTypeCombo_);
    groupWithin_ = new QSpinBox;
    groupWithin_->setObjectName(QStringLiteral("scanGroupWithin"));
    groupWithin_->setRange(8, 4096);
    groupWithin_->setValue(64);
    groupWithin_->setSuffix(tr(" bytes"));
    groupWithin_->setToolTip(tr("How far apart the values may be (before or after the first one, in any order)"));
    form_->addRow(tr("Within:"), groupWithin_);
    column->addLayout(form_);

    auto* options = new QGroupBox(tr("Memory to scan"));
    auto* optionsLayout = new QVBoxLayout(options);
    alignedCheck_ = new QCheckBox(tr("Fast scan (aligned values only)"));
    alignedCheck_->setChecked(true);
    alignedCheck_->setToolTip(tr("Only look at addresses that are a multiple of the value's size. "
                                 "Much faster, and games almost always store values this way."));
    writableCheck_ = new QCheckBox(tr("Writable memory only"));
    writableCheck_->setChecked(true);
    writableCheck_->setToolTip(tr("Skip code and constants, which game values never live in."));
    mappedCheck_ = new QCheckBox(tr("Include memory-mapped files"));
    optionsLayout->addWidget(alignedCheck_);
    optionsLayout->addWidget(writableCheck_);
    optionsLayout->addWidget(mappedCheck_);
    column->addWidget(options);

    auto* progressRow = new QHBoxLayout;
    progressBar_ = new QProgressBar;
    progressBar_->setRange(0, 1000);
    progressBar_->setTextVisible(false);
    cancelButton_ = new QPushButton(tr("Cancel"));
    cancelButton_->setObjectName(QStringLiteral("cancelScanButton"));
    progressRow->addWidget(progressBar_, 1);
    progressRow->addWidget(cancelButton_);
    column->addLayout(progressRow);

    statsLabel_ = new QLabel;
    statsLabel_->setObjectName(QStringLiteral("scanStatsLabel"));
    statsLabel_->setWordWrap(true);
    column->addWidget(statsLabel_);
    column->addStretch();
    root->addWidget(controls);

    // ---- Behaviour ----
    watcher_ = new QFutureWatcher<Outcome>(this);
    progressTimer_ = new QTimer(this);
    progressTimer_->setInterval(100);
    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(500);

    connect(firstButton_, &QPushButton::clicked, this, &ScanPanel::firstOrNewScan);
    connect(nextButton_, &QPushButton::clicked, this, [this] { startScan(false); });
    connect(cancelButton_, &QPushButton::clicked, this, [this] { progress_.cancel = true; });
    connect(valueEdit_, &QLineEdit::returnPressed, this, [this] {
        if (nextButton_->isEnabled()) {
            startScan(false);
        } else if (firstButton_->isEnabled() && !hasResults()) {
            startScan(true);
        }
    });
    connect(scanTypeCombo_, &QComboBox::currentIndexChanged, this, &ScanPanel::updateControls);
    connect(valueTypeCombo_, &QComboBox::currentIndexChanged, this, &ScanPanel::updateScanTypes);
    connect(results_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        results_->selectRow(row);
        addSelectedToList();
    });
    connect(results_, &QTableWidget::itemSelectionChanged, this, [this] {
        addButton_->setEnabled(!results_->selectionModel()->selectedRows().isEmpty());
    });
    connect(results_, &QTableWidget::customContextMenuRequested, this, &ScanPanel::showContextMenu);
    connect(addButton_, &QPushButton::clicked, this, &ScanPanel::addSelectedToList);
    connect(watcher_, &QFutureWatcher<Outcome>::finished, this, &ScanPanel::finishScan);
    connect(progressTimer_, &QTimer::timeout, this, [this] {
        const auto total = progress_.total.load();
        progressBar_->setValue(total ? static_cast<int>(progress_.done.load() * 1000 / total) : 0);
    });
    connect(refreshTimer_, &QTimer::timeout, this, &ScanPanel::refreshValues);
    refreshTimer_->start();

    fillResults();
    updateScanTypes();
}

ScanPanel::~ScanPanel() {
    cancelRunningScan();
}

void ScanPanel::cancelRunningScan() {
    if (!scanning_) return;
    progress_.cancel = true;
    watcher_->waitForFinished();
    ignoreFinish_ = true;  // its finished signal is still queued
    scanning_ = false;
    progressTimer_->stop();
}

void ScanPanel::setProcess(mmod::Process* process) {
    cancelRunningScan();
    scanner_.reset();
    lanes_.clear();
    process_ = process;
    if (!process_) modules_ = {};
    externalBusy_ = false;
    if (process_) scanner_ = std::make_shared<mmod::Scanner>(*process_);
    statsLabel_->clear();
    fillResults();
    updateScanTypes();
}

QString ScanPanel::busyReason() const {
    if (scanning_) return tr("The user is running a scan in MMOD's Scanner tab; try again when it finishes.");
    return {};
}

void ScanPanel::externalScanStarted(const QString& who) {
    externalBusy_ = true;
    statsLabel_->setStyleSheet({});
    statsLabel_->setText(tr("%1 is scanning…").arg(who));
    updateControls();
}

void ScanPanel::externalScanFinished(const QString& who, const QString& summary) {
    externalBusy_ = false;
    // Show the scan's value type (fixed for the rest of the scan session).
    if (scanner_ && scanner_->has_results()) {
        const int index = valueTypeCombo_->findData(static_cast<int>(scanner_->value_type()));
        if (index >= 0) {
            const QSignalBlocker block(valueTypeCombo_);
            valueTypeCombo_->setCurrentIndex(index);
        }
    }
    statsLabel_->setText(tr("Scan by %1: %2").arg(who, summary));
    fillResults();
    updateScanTypes();
}

void ScanPanel::setModules(const mmod::ModuleMap& modules) {
    modules_ = modules;
}

void ScanPanel::addSelectedToList() {
    if (!hasResults()) return;
    // Grouped by type (All number types: each row has its own).
    QMap<int, QList<quint64>> byType;
    for (const auto& index : results_->selectionModel()->selectedRows()) {
        byType[static_cast<int>(rowType(index.row()))].append(results_->item(index.row(), 0)->data(kAddressRole).toULongLong());
    }
    for (auto it = byType.begin(); it != byType.end(); ++it) {
        auto addresses = it.value();
        std::sort(addresses.begin(), addresses.end());
        const auto type = static_cast<mmod::ValueType>(it.key());
        const std::size_t size = mmod::fixed_size(type) ? mmod::fixed_size(type) : (scanner_ ? scanner_->value_size() : 4);
        emit addToAddressList(addresses, type, static_cast<int>(size));
    }
}

void ScanPanel::showContextMenu(const QPoint& position) {
    const int row = results_->rowAt(position.y());
    if (row < 0) return;
    if (!results_->item(row, 0)->isSelected()) results_->selectRow(row);
    QMenu menu(this);
    menu.addAction(tr("Add to address list"), this, &ScanPanel::addSelectedToList);
    menu.addAction(tr("Change value…"), this, [this, row] { editValue(row); });
    menu.addAction(tr("Copy address"), this, [this, row] {
        QApplication::clipboard()->setText(
            formatAddress(results_->item(row, 0)->data(kAddressRole).toULongLong()));
    });
    menu.addSeparator();
    const quint64 at = results_->item(row, 0)->data(kAddressRole).toULongLong();
    const int size = static_cast<int>(std::clamp<std::size_t>(
        mmod::fixed_size(rowType(row)) ? mmod::fixed_size(rowType(row)) : (scanner_ ? scanner_->value_size() : 4), 1, 8));
    menu.addAction(tr("Browse memory here"), this, [this, at] { emit browseMemoryRequested(at); });
    menu.addAction(tr("Find out what writes to this address"), this,
                   [this, at, size] { emit watchRequested(at, size, mmod::WatchKind::Writes); });
    menu.addAction(tr("Find out what accesses this address"), this,
                   [this, at, size] { emit watchRequested(at, size, mmod::WatchKind::Accesses); });
    menu.exec(results_->viewport()->mapToGlobal(position));
}

mmod::ValueType ScanPanel::valueType() const {
    const int data = valueTypeCombo_->currentData().toInt();
    return data == kAllTypes ? mmod::ValueType::Int32 : static_cast<mmod::ValueType>(data);
}

std::uint64_t ScanPanel::resultCount() const {
    if (allTypes()) {
        std::uint64_t total = 0;
        for (const auto& lane : lanes_) total += lane.scanner->has_results() ? lane.scanner->count() : 0;
        return total;
    }
    return scanner_ && scanner_->has_results() ? scanner_->count() : 0;
}

QDialog* ScanPanel::openGuide() {
    if (!process_) {
        QMessageBox::information(this, tr("Find a value"), tr("Attach to a game first."));
        return nullptr;
    }
    auto* dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("scanGuide"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Find a value"));
    dialog->resize(520, 420);
    auto* layout = new QVBoxLayout(dialog);
    auto* step = new QLabel;
    step->setObjectName(QStringLiteral("guideStep"));
    step->setWordWrap(true);
    layout->addWidget(step);
    auto* name = new QLineEdit;
    name->setObjectName(QStringLiteral("guideName"));
    name->setPlaceholderText(tr("What it is, e.g. Health, Ammo, Money"));
    auto* visible = new QCheckBox(tr("I can see it as a number"));
    visible->setObjectName(QStringLiteral("guideVisible"));
    visible->setChecked(true);
    auto* number = new QLineEdit;
    number->setObjectName(QStringLiteral("guideNumber"));
    number->setPlaceholderText(tr("The number you see now"));
    auto* named = new QListWidget;
    named->setObjectName(QStringLiteral("guideNamed"));
    auto* row = new QHBoxLayout;
    auto* go = new QPushButton(tr("Start"));
    go->setObjectName(QStringLiteral("guideGo"));
    auto* down = new QPushButton(tr("It went down"));
    down->setObjectName(QStringLiteral("guideDown"));
    auto* up = new QPushButton(tr("It went up"));
    up->setObjectName(QStringLiteral("guideUp"));
    auto* same = new QPushButton(tr("It didn't change"));
    same->setObjectName(QStringLiteral("guideSame"));
    auto* scan = new QPushButton(tr("Not these: search memory"));
    scan->setObjectName(QStringLiteral("guideScan"));
    auto* add = new QPushButton(tr("Add to the address list"));
    add->setObjectName(QStringLiteral("guideAdd"));
    for (auto* b : {go, down, up, same, scan, add}) row->addWidget(b);
    layout->addWidget(name);
    layout->addWidget(visible);
    layout->addWidget(number);
    layout->addWidget(named, 1);
    layout->addLayout(row);

    enum class Stage { Ask, Named, Typing, Bar, Done };
    struct State {
        Stage stage = Stage::Ask;
        bool waiting = false;  // a scan is running
    };
    auto state = std::make_shared<State>();
    auto show = [=](Stage s, const QString& text) {
        state->stage = s;
        step->setText(text);
        name->setVisible(s == Stage::Ask);
        visible->setVisible(s == Stage::Ask);
        number->setVisible(s == Stage::Ask || s == Stage::Typing);
        named->setVisible(s == Stage::Named);
        go->setVisible(s == Stage::Ask || s == Stage::Typing);
        go->setText(s == Stage::Ask ? tr("Start") : tr("Next"));
        for (auto* b : {down, up, same}) b->setVisible(s == Stage::Bar);
        scan->setVisible(s == Stage::Named);
        add->setVisible(s == Stage::Named || s == Stage::Done);
        number->clear();
        number->setFocus();
    };
    auto pick = [this](mmod::ScanType type, int valueType) {
        if (valueType != 0) valueTypeCombo_->setCurrentIndex(valueTypeCombo_->findData(valueType));
        updateScanTypes();
        scanTypeCombo_->setCurrentIndex(scanTypeCombo_->findData(static_cast<int>(type)));
    };
    // A scan, then (once it's done) the next step from what it found.
    auto run = [=](bool first, mmod::ScanType type, const QString& value, int valueType) {
        if (first && hasResults()) firstOrNewScan();  // a new scan: the old results go
        pick(type, valueType);
        valueEdit_->setText(value);
        state->waiting = true;
        step->setText(tr("Searching…"));
        startScan(first);
    };
    auto* poll = new QTimer(dialog);
    poll->setInterval(100);
    QObject::connect(poll, &QTimer::timeout, dialog, [=] {
        if (!state->waiting || scanning_) return;
        state->waiting = false;
        const auto found = resultCount();
        const bool bar = state->stage == Stage::Bar;
        if (found == 0) {
            show(Stage::Ask, tr("Nothing matched. Check the number and start again (some games show a rounded "
                                "number, or keep it as a bar: untick the box then)."));
        } else if (found <= 5) {
            show(Stage::Done, tr("Found it: %n place(s) left (in the Scanner tab's list). Add them to the address list, "
                                 "then try changing them there to see which is the real one.",
                                 nullptr, static_cast<int>(found)));
        } else if (bar) {
            show(Stage::Bar, tr("%L1 places still match. Make it change in the game again, then say how.").arg(found));
        } else {
            show(Stage::Typing, tr("%L1 places have that number. Now make it change in the game (take damage, fire a "
                                   "shot, spend some), come back and type the new number.").arg(found));
        }
    });
    poll->start();
    auto startScanning = [=] {
        if (visible->isChecked()) {
            if (number->text().trimmed().isEmpty()) {
                show(Stage::Ask, tr("Type the number you see now, then Start."));
                return;
            }
            state->stage = Stage::Typing;
            run(true, mmod::ScanType::Exact, number->text().trimmed(), kAllTypes);
        } else {
            // A bar: everything remembered now (as decimal numbers, as most bars are), then narrowed by
            // whether it went up or down.
            run(true, mmod::ScanType::Unknown, QString(), static_cast<int>(mmod::ValueType::Float));
            show(Stage::Bar, tr("Remembered. Now make it change in the game (lose some health, say), come back and "
                                "say how it changed."));
            state->stage = Stage::Bar;
            state->waiting = true;
        }
    };
    QObject::connect(go, &QPushButton::clicked, dialog, [=] {
        if (state->stage == Stage::Typing) {
            if (number->text().trimmed().isEmpty()) return;
            run(false, mmod::ScanType::Exact, number->text().trimmed(), 0);
            return;
        }
        // First the player's fields named like it (Unreal games): often found without scanning.
        const QString word = name->text().trimmed();
        const auto fields = findNamed_ && !word.isEmpty() ? findNamed_(word) : QList<QPair<QString, QString>>();
        if (!fields.isEmpty()) {
            named->clear();
            for (const auto& [path, value] : fields) {
                auto* item = new QListWidgetItem(QStringLiteral("%1 = %2").arg(path, value));
                item->setData(Qt::UserRole, path);
                named->addItem(item);
            }
            named->setCurrentRow(0);
            show(Stage::Named, tr("The player has fields named like \"%1\". Pick one and add it, or search memory if "
                                  "none of them is it.").arg(word));
            return;
        }
        startScanning();
    });
    QObject::connect(scan, &QPushButton::clicked, dialog, [=] {
        show(Stage::Ask, tr("Type the number you see now (or untick the box for a bar), then Start."));
        state->stage = Stage::Ask;
        named->clear();
    });
    QObject::connect(down, &QPushButton::clicked, dialog, [=] { run(false, mmod::ScanType::Decreased, QString(), 0); });
    QObject::connect(up, &QPushButton::clicked, dialog, [=] { run(false, mmod::ScanType::Increased, QString(), 0); });
    QObject::connect(same, &QPushButton::clicked, dialog, [=] { run(false, mmod::ScanType::Unchanged, QString(), 0); });
    QObject::connect(add, &QPushButton::clicked, dialog, [=] {
        if (state->stage == Stage::Named) {
            if (!named->currentItem()) return;
            QString error;
            if (!addNamed_ || !addNamed_(named->currentItem()->data(Qt::UserRole).toString(), &error)) {
                step->setText(tr("Couldn't add it: %1").arg(error));
                return;
            }
            step->setText(tr("Added %1 to the address list.").arg(named->currentItem()->data(Qt::UserRole).toString()));
            return;
        }
        results_->selectAll();
        addSelectedToList();
        step->setText(tr("Added to the address list. Change each one there to see which is the real one."));
    });
    show(Stage::Ask, tr("What are you looking for? Give it a name, and say whether the game shows it as a number."));
    dialog->show();
    return dialog;
}

bool ScanPanel::hasResults() const {
    if (allTypes()) {
        for (const auto& lane : lanes_) {
            if (lane.scanner->has_results()) return true;
        }
        return false;
    }
    return scanner_ && scanner_->has_results();
}

mmod::ValueType ScanPanel::rowType(int row) const {
    const QVariant type = row >= 0 && results_->item(row, 0) ? results_->item(row, 0)->data(kTypeRole) : QVariant();
    if (type.isValid()) return static_cast<mmod::ValueType>(type.toInt());
    return scanner_ ? scanner_->value_type() : mmod::ValueType::Int32;
}

mmod::ScanType ScanPanel::scanType() const {
    const QVariant selected = scanTypeCombo_->currentData();
    if (!selected.isValid() || selected.toInt() == kGroupScan) return mmod::ScanType::Exact;
    return static_cast<mmod::ScanType>(selected.toInt());
}

bool ScanPanel::groupScan() const {
    return scanTypeCombo_->currentData().toInt() == kGroupScan && scanTypeCombo_->currentData().isValid();
}

void ScanPanel::firstOrNewScan() {
    if (hasResults()) {
        // "New Scan": forget the results and start over.
        scanner_->reset();
        lanes_.clear();
        statsLabel_->clear();
        fillResults();
        updateScanTypes();
        emit logMessage(tr("Started a new scan."));
        return;
    }
    startScan(true);
}

void ScanPanel::startScan(bool first) {
    if (!scanner_ || scanning_) return;

    const mmod::ScanRequest request{scanType(), valueEdit_->text().toStdString(),
                                    value2Edit_->text().toStdString()};
    mmod::ScanOptions options;
    options.aligned = alignedCheck_->isChecked();
    options.writable_only = writableCheck_->isChecked();
    options.include_mapped = mappedCheck_->isChecked();
    const mmod::ValueType type = valueType();
    const bool group = first && groupScan();
    // All number types: a scanner per type (a first scan), or the ones already going (next scans).
    if (first) lanes_.clear();
    if (first && valueTypeCombo_->currentData().toInt() == kAllTypes && !group) {
        for (const auto t : {mmod::ValueType::Int16, mmod::ValueType::Int32, mmod::ValueType::Int64, mmod::ValueType::Float,
                             mmod::ValueType::Double}) {
            lanes_.append({t, std::make_shared<mmod::Scanner>(*process_)});
        }
    }
    const QList<Lane> lanes = lanes_;
    const std::string groupText = valueEdit_->text().toStdString();
    const std::size_t within = static_cast<std::size_t>(groupWithin_->value());

    progress_.done = 0;
    progress_.total = 0;
    progress_.cancel = false;
    scanning_ = true;
    ignoreFinish_ = false;
    statsLabel_->setStyleSheet({});
    statsLabel_->setText(tr("Scanning…"));
    progressBar_->setValue(0);
    progressTimer_->start();
    updateControls();

    mmod::Scanner* scanner = scanner_.get();
    mmod::ScanProgress* progress = &progress_;
    watcher_->setFuture(QtConcurrent::run([=]() -> Outcome {
        Outcome outcome;
        try {
            if (!lanes.isEmpty()) {
                // Each type on its own; a value that doesn't fit a type (1.5 as a whole number)
                // just leaves that type out.
                QString lastError;
                bool any = false;
                for (const auto& lane : lanes) {
                    if (progress->cancel) break;
                    if (!first && !lane.scanner->has_results()) continue;
                    try {
                        const auto s = first ? lane.scanner->first_scan(lane.type, request, options, progress)
                                             : lane.scanner->next_scan(request, progress);
                        outcome.stats.matches += s.matches;
                        outcome.stats.bytes_scanned += s.bytes_scanned;
                        outcome.stats.seconds += s.seconds;
                        outcome.stats.cancelled = outcome.stats.cancelled || s.cancelled;
                        any = true;
                    } catch (const std::invalid_argument& e) {
                        lastError = QString::fromUtf8(e.what());
                        lane.scanner->reset();
                    }
                }
                if (!any) outcome.error = lastError;
                return outcome;
            }
            outcome.stats = group   ? scanner->group_scan(groupText, within, options, progress)
                            : first ? scanner->first_scan(type, request, options, progress)
                                    : scanner->next_scan(request, progress);
        } catch (const std::exception& e) {
            outcome.error = QString::fromUtf8(e.what());
        }
        return outcome;
    }));
}

void ScanPanel::finishScan() {
    if (ignoreFinish_) {
        ignoreFinish_ = false;
        return;
    }
    progressTimer_->stop();
    scanning_ = false;

    const Outcome outcome = watcher_->result();
    if (!outcome.error.isEmpty()) {
        statsLabel_->setStyleSheet(QStringLiteral("color: #e5534b;"));
        statsLabel_->setText(outcome.error);
        emit logMessage(tr("Scan not started: %1").arg(outcome.error));
    } else if (outcome.stats.cancelled) {
        statsLabel_->setText(tr("Scan cancelled."));
        emit logMessage(tr("Scan cancelled."));
    } else {
        const auto& s = outcome.stats;
        QString summary = tr("%L1 found. Scanned %2 in %3 s.")
                              .arg(s.matches)
                              .arg(formatSize(s.bytes_scanned))
                              .arg(s.seconds, 0, 'f', 2);
        if (s.seconds >= 0.05) {  // speed is meaningless for tiny scans
            summary.chop(1);
            summary += tr(" (%1/s).").arg(formatSize(static_cast<quint64>(s.bytes_scanned / s.seconds)));
        }
        statsLabel_->setText(summary);
        emit logMessage(tr("Scan (%1, %2): %3")
                            .arg(scanTypeCombo_->currentText(), valueTypeCombo_->currentText(), summary));
    }
    // A group scan's results are the first value of the group: show its type.
    if (!allTypes() && scanner_ && scanner_->has_results()) {
        const int index = valueTypeCombo_->findData(static_cast<int>(scanner_->value_type()));
        if (index >= 0) valueTypeCombo_->setCurrentIndex(index);
    }
    fillResults();
    updateScanTypes();
}

void ScanPanel::updateScanTypes() {
    const bool next = hasResults();
    const mmod::ValueType type = next && !allTypes() ? scanner_->value_type() : valueType();
    const QVariant keep = scanTypeCombo_->currentData();

    scanTypeCombo_->blockSignals(true);
    scanTypeCombo_->clear();
    for (const auto& info : kScanTypes) {
        const bool allTypes = !next && valueTypeCombo_->currentData().toInt() == kAllTypes;
        const bool allowed = (next ? mmod::allowed_in_next_scan(info.type)
                                   : mmod::allowed_in_first_scan(info.type)) &&
                             mmod::allowed_for_type(type, info.type) &&
                             !(allTypes && info.type == mmod::ScanType::Unknown);  // five copies of the game's memory
        if (allowed) scanTypeCombo_->addItem(tr(info.label), static_cast<int>(info.type));
    }
    if (!next) scanTypeCombo_->addItem(tr("Group of values (near each other)"), kGroupScan);
    const int index = scanTypeCombo_->findData(keep);
    scanTypeCombo_->setCurrentIndex(index >= 0 ? index : 0);
    scanTypeCombo_->blockSignals(false);
    updateControls();
}

void ScanPanel::updateControls() {
    const bool attached = process_ != nullptr;
    const bool hasResults = this->hasResults();
    const bool idle = attached && !scanning_ && !externalBusy_;
    const mmod::ScanType type = scanType();

    hintLabel_->setVisible(!attached);
    firstButton_->setText(hasResults ? tr("New Scan") : tr("First Scan"));
    firstButton_->setEnabled(idle);
    nextButton_->setEnabled(idle && hasResults);
    valueEdit_->setEnabled(idle && mmod::needs_value(type));
    form_->setRowVisible(1, mmod::needs_second_value(type));
    const bool group = !hasResults && groupScan();
    form_->setRowVisible(4, group);
    groupWithin_->setEnabled(idle);
    valueEdit_->setPlaceholderText(group ? tr("e.g. 4:100 4:30 f:1.5") : tr("e.g. 100"));
    valueEdit_->setToolTip(group ? tr("Values near each other, separated by spaces, each with its type: 1: 2: 4: 8: "
                                      "(whole numbers of that many bytes), f: (float) or d: (double). The results "
                                      "are where the first one is.")
                                 : QString());
    value2Edit_->setEnabled(idle);
    scanTypeCombo_->setEnabled(idle);
    // The value type and memory options are fixed for a scan session, as in other scanners.
    valueTypeCombo_->setEnabled(idle && !hasResults && !group);
    alignedCheck_->setEnabled(idle && !hasResults);
    writableCheck_->setEnabled(idle && !hasResults);
    mappedCheck_->setEnabled(idle && !hasResults);
    progressBar_->setVisible(scanning_);
    cancelButton_->setVisible(scanning_);
}

void ScanPanel::fillResults() {
    results_->setRowCount(0);
    quint64 total = scanner_ ? scanner_->count() : 0;
    if (allTypes()) {
        total = 0;
        for (const auto& lane : lanes_) total += lane.scanner->has_results() ? lane.scanner->count() : 0;
    }
    if (!hasResults()) {
        countLabel_->setText(process_ ? tr("Enter a value and press First Scan.") : QString());
        return;
    }
    countLabel_->setText(total > kMaxShown
                             ? tr("Found: %L1 (showing the first %L2)").arg(total).arg(kMaxShown)
                             : tr("Found: %L1").arg(total));

    // Each result with its type (All number types: from every type's scanner, the few-result types
    // first, since those are the likely ones).
    std::vector<std::pair<mmod::ValueType, mmod::ScanHit>> hits;
    if (allTypes()) {
        auto lanes = lanes_;
        std::sort(lanes.begin(), lanes.end(), [](const Lane& a, const Lane& b) {
            return (a.scanner->has_results() ? a.scanner->count() : ~0ull) < (b.scanner->has_results() ? b.scanner->count() : ~0ull);
        });
        for (const auto& lane : lanes) {
            if (!lane.scanner->has_results() || hits.size() >= kMaxShown) continue;
            for (auto& h : lane.scanner->results(kMaxShown - hits.size())) hits.emplace_back(lane.type, std::move(h));
        }
    } else {
        for (auto& h : scanner_->results(kMaxShown)) hits.emplace_back(scanner_->value_type(), std::move(h));
    }
    results_->setRowCount(static_cast<int>(hits.size()));
    for (int row = 0; row < static_cast<int>(hits.size()); ++row) {
        const auto type = hits[static_cast<std::size_t>(row)].first;
        const auto& hit = hits[static_cast<std::size_t>(row)].second;
        auto* address = new QTableWidgetItem(formatAddress(hit.address));
        address->setData(kAddressRole, static_cast<qulonglong>(hit.address));
        if (const auto* module = modules_.find(hit.address)) {
            // Inside a game file: the same Module+offset works after a restart.
            address->setText(formatModuleOffset(QString::fromStdWString(module->name),
                                                hit.address - module->base));
            address->setForeground(staticAddressColor(palette()));
            address->setToolTip(formatAddress(hit.address));
        }
        address->setData(kTypeRole, static_cast<int>(type));
        if (allTypes()) address->setText(address->text() + QStringLiteral("  (%1)").arg(typeName(type)));
        auto* previous = new QTableWidgetItem(formatValue(type, hit.previous));
        previous->setData(kPreviousRole, toByteArray(hit.previous));
        results_->setItem(row, 0, address);
        results_->setItem(row, 1, new QTableWidgetItem(previous->text()));
        results_->setItem(row, 2, previous);
    }
    results_->resizeColumnToContents(0);
    results_->setColumnWidth(0, std::max(results_->columnWidth(0), 180));
    refreshValues();
}

void ScanPanel::refreshValues() {
    if (!process_ || !hasResults() || results_->rowCount() == 0) return;

    // Only the rows on screen.
    int first = results_->rowAt(0);
    int last = results_->rowAt(results_->viewport()->height() - 1);
    if (first < 0) first = 0;
    if (last < 0) last = results_->rowCount() - 1;

    for (int row = first; row <= last; ++row) {
        const auto type = rowType(row);
        const std::size_t size = mmod::fixed_size(type) ? mmod::fixed_size(type) : scanner_->value_size();
        std::vector<std::byte> bytes(size);
        const auto address = static_cast<mmod::Address>(results_->item(row, 0)->data(kAddressRole).toULongLong());
        auto* cell = results_->item(row, 1);
        QString text = QStringLiteral("??");
        bool changed = false;
        if (process_->read(address, bytes.data(), size) == size) {
            text = formatValue(type, bytes);
            const QByteArray previous = results_->item(row, 2)->data(kPreviousRole).toByteArray();
            changed = previous != toByteArray(bytes);
        }
        if (cell->text() != text) cell->setText(text);
        cell->setForeground(changed ? QBrush(changedValueColor(palette())) : QBrush());
    }
}

void ScanPanel::editValue(int row) {
    if (!process_ || !hasResults()) return;
    const auto address = static_cast<mmod::Address>(results_->item(row, 0)->data(kAddressRole).toULongLong());
    const auto type = rowType(row);

    bool ok = false;
    const QString text = QInputDialog::getText(
        this, tr("Change value"), tr("New value for %1:").arg(formatAddress(address)),
        QLineEdit::Normal, results_->item(row, 1)->text(), &ok);
    if (!ok) return;

    mmod::ParsedValue value;
    try {
        value = mmod::parse_value(type, text.toStdString());
    } catch (const std::invalid_argument& e) {
        QMessageBox::warning(this, tr("Change value"), QString::fromUtf8(e.what()));
        return;
    }
    if (value.has_wildcards()) {
        QMessageBox::warning(this, tr("Change value"), tr("Wildcards (??) can't be written."));
        return;
    }
    if (process_->write(address, value.bytes.data(), value.bytes.size())) {
        emit logMessage(tr("Wrote %1 to %2.").arg(text, formatAddress(address)));
    } else {
        emit logMessage(tr("Could not write to %1.").arg(formatAddress(address)));
        QMessageBox::warning(this, tr("Change value"),
                             tr("Could not write to %1. The memory may have been freed.")
                                 .arg(formatAddress(address)));
    }
    refreshValues();
}

}  // namespace mmod::app
