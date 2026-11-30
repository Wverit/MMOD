#include "pointer_scan_dialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

#include "address_list.hpp"
#include "format.hpp"

namespace mmod::app {
namespace {

QString offsetText(qint64 o) {
    return o < 0 ? QStringLiteral("-") + QString::number(-o, 16).toUpper() : QString::number(o, 16).toUpper();
}

}  // namespace

PointerScanDialog::PointerScanDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("pointerScanDialog"));
    setWindowTitle(tr("Pointer Scanner"));
    resize(900, 600);

    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(
        tr("Finds chains of pointers from a game file to an address, so the value can be found again "
           "after a restart. Scan once, restart the game, find the value again, enter its new address "
           "and press Rescan to keep only the chains that still work."));
    intro->setWordWrap(true);
    intro->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(intro);

    auto* form = new QFormLayout;
    targetEdit_ = new QLineEdit;
    targetEdit_->setObjectName(QStringLiteral("pointerTargetEdit"));
    targetEdit_->setPlaceholderText(tr("Address the pointers should lead to, e.g. 1F2A3B4C5D0"));
    depthSpin_ = new QSpinBox;
    depthSpin_->setObjectName(QStringLiteral("pointerDepthSpin"));
    depthSpin_->setRange(1, 8);
    depthSpin_->setValue(5);
    depthSpin_->setToolTip(tr("How many pointers a chain may follow. More finds more, but takes longer."));
    offsetSpin_ = new QSpinBox;
    offsetSpin_->setObjectName(QStringLiteral("pointerOffsetSpin"));
    offsetSpin_->setDisplayIntegerBase(16);
    offsetSpin_->setPrefix(QStringLiteral("0x"));
    offsetSpin_->setRange(0x8, 0x10000);
    offsetSpin_->setSingleStep(0x100);
    offsetSpin_->setValue(0x1000);
    offsetSpin_->setToolTip(tr("Largest offset added after each pointer (the size of the objects involved)."));
    typeCombo_ = new QComboBox;
    for (const auto t : {mmod::ValueType::Int8, mmod::ValueType::Int16, mmod::ValueType::Int32,
                         mmod::ValueType::Int64, mmod::ValueType::Float, mmod::ValueType::Double}) {
        typeCombo_->addItem(typeLabel(t, 0), static_cast<int>(t));
    }
    typeCombo_->setCurrentIndex(typeCombo_->findData(static_cast<int>(mmod::ValueType::Int32)));
    form->addRow(tr("Target address:"), targetEdit_);
    form->addRow(tr("Max depth:"), depthSpin_);
    form->addRow(tr("Max offset:"), offsetSpin_);
    form->addRow(tr("Value type (for the address list):"), typeCombo_);
    layout->addLayout(form);

    auto* buttons = new QHBoxLayout;
    scanButton_ = new QPushButton(tr("Scan"));
    scanButton_->setObjectName(QStringLiteral("pointerScanButton"));
    rescanButton_ = new QPushButton(tr("Rescan"));
    rescanButton_->setObjectName(QStringLiteral("pointerRescanButton"));
    cancelButton_ = new QPushButton(tr("Cancel"));
    progressBar_ = new QProgressBar;
    progressBar_->setRange(0, 1000);
    progressBar_->setTextVisible(false);
    buttons->addWidget(scanButton_);
    buttons->addWidget(rescanButton_);
    buttons->addWidget(progressBar_, 1);
    buttons->addWidget(cancelButton_);
    layout->addLayout(buttons);

    statusLabel_ = new QLabel;
    statusLabel_->setObjectName(QStringLiteral("pointerStatusLabel"));
    statusLabel_->setWordWrap(true);
    layout->addWidget(statusLabel_);

    results_ = new QTableWidget(0, 0, this);
    results_->setObjectName(QStringLiteral("pointerResultsTable"));
    results_->setSelectionBehavior(QAbstractItemView::SelectRows);
    results_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    results_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    results_->setAlternatingRowColors(true);
    results_->verticalHeader()->hide();
    results_->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(results_, 1);

    auto* bottom = new QHBoxLayout;
    addButton_ = new QPushButton(tr("Add selected to address list"));
    addButton_->setObjectName(QStringLiteral("pointerAddButton"));
    saveButton_ = new QPushButton(tr("Save results…"));
    saveButton_->setObjectName(QStringLiteral("pointerSaveButton"));
    saveButton_->setToolTip(tr("Save the chains to a file, to rescan them after the game restarts"));
    loadButton_ = new QPushButton(tr("Load results…"));
    loadButton_->setObjectName(QStringLiteral("pointerLoadButton"));
    bottom->addWidget(saveButton_);
    bottom->addWidget(loadButton_);
    bottom->addStretch();
    surviveCheck_ = new QCheckBox(tr("Survive game updates"));
    surviveCheck_->setObjectName(QStringLiteral("pointerSurviveCheck"));
    surviveCheck_->setToolTip(tr("Also remember the game code that uses each chain's start, so the chain keeps working "
                                 "after an update moves it (Find it by code too)"));
    surviveCheck_->setChecked(QSettings().value(QStringLiteral("pointerScan/surviveUpdates"), true).toBool());
    connect(surviveCheck_, &QCheckBox::toggled, this,
            [](bool on) { QSettings().setValue(QStringLiteral("pointerScan/surviveUpdates"), on); });
    bottom->addWidget(surviveCheck_);
    bottom->addWidget(addButton_);
    layout->addLayout(bottom);

    watcher_ = new QFutureWatcher<Outcome>(this);
    progressTimer_ = new QTimer(this);
    progressTimer_->setInterval(100);

    connect(scanButton_, &QPushButton::clicked, this, [this] { start(false); });
    connect(saveButton_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Save pointer scan results"), QString(),
                                                          tr("MMOD pointer scans (*.mmodptr)"));
        if (path.isEmpty()) return;
        QString error;
        if (!saveResults(path, &error)) QMessageBox::warning(this, tr("Save results"), error);
    });
    connect(loadButton_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Load pointer scan results"), QString(),
                                                          tr("MMOD pointer scans (*.mmodptr);;All files (*)"));
        if (path.isEmpty()) return;
        QString error;
        if (!loadResults(path, &error)) QMessageBox::warning(this, tr("Load results"), error);
    });
    connect(rescanButton_, &QPushButton::clicked, this, [this] { start(true); });
    connect(cancelButton_, &QPushButton::clicked, this, [this] { progress_.cancel = true; });
    connect(watcher_, &QFutureWatcher<Outcome>::finished, this, &PointerScanDialog::finish);
    connect(progressTimer_, &QTimer::timeout, this, [this] {
        const auto total = progress_.total.load();
        progressBar_->setValue(total ? static_cast<int>(progress_.done.load() * 1000 / total) : 0);
    });
    connect(results_, &QTableWidget::itemSelectionChanged, this, &PointerScanDialog::updateControls);
    connect(results_, &QTableWidget::cellDoubleClicked, this, [this] { addButton_->click(); });
    connect(addButton_, &QPushButton::clicked, this, [this] {
        const auto& all = scanner_ ? scanner_->results() : kept_;
        QList<mmod::PointerPath> chosen;
        for (const auto& index : results_->selectionModel()->selectedRows()) {
            if (index.row() < static_cast<int>(all.size())) chosen.append(all[static_cast<std::size_t>(index.row())]);
        }
        if (!chosen.isEmpty()) {
            emit addPaths(chosen, static_cast<mmod::ValueType>(typeCombo_->currentData().toInt()), length_);
        }
    });

    updateControls();
}

PointerScanDialog::~PointerScanDialog() {
    cancelRunning();
}

void PointerScanDialog::cancelRunning() {
    if (!scanning_) return;
    progress_.cancel = true;
    watcher_->waitForFinished();
    ignoreFinish_ = true;
    scanning_ = false;
    progressTimer_->stop();
}

void PointerScanDialog::setProcess(mmod::Process* process) {
    cancelRunning();
    if (scanner_) kept_ = scanner_->results();
    scanner_.reset();
    process_ = process;
    if (process_) {
        scanner_ = std::make_unique<mmod::PointerScanner>(*process_);
        scanner_->set_results(kept_);
    }
    updateControls();
}

void PointerScanDialog::setTarget(quint64 address, mmod::ValueType type, int length) {
    targetEdit_->setText(QString::number(address, 16).toUpper());
    const int index = typeCombo_->findData(static_cast<int>(type));
    if (index >= 0) typeCombo_->setCurrentIndex(index);
    length_ = length;
}

std::optional<quint64> PointerScanDialog::target() const {
    QString text = targetEdit_->text().trimmed();
    if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) text = text.mid(2);
    bool ok = false;
    const quint64 value = text.toULongLong(&ok, 16);
    if (!ok || value == 0) return std::nullopt;
    return value;
}

void PointerScanDialog::start(bool rescan) {
    if (!scanner_ || scanning_) return;
    const auto address = target();
    if (!address) {
        statusLabel_->setText(tr("Enter the target address in hex."));
        return;
    }
    mmod::PointerScanOptions options;
    options.max_depth = depthSpin_->value();
    options.max_offset = static_cast<std::uint32_t>(offsetSpin_->value());

    progress_.done = 0;
    progress_.total = 0;
    progress_.cancel = false;
    scanning_ = true;
    ignoreFinish_ = false;
    lastWasRescan_ = rescan;
    statusLabel_->setText(rescan ? tr("Checking the saved chains…")
                                 : tr("Indexing every pointer in the game's memory, then following them back…"));
    progressTimer_->start();
    updateControls();

    mmod::PointerScanner* scanner = scanner_.get();
    mmod::ScanProgress* progress = &progress_;
    const auto targetAddress = static_cast<mmod::Address>(*address);
    watcher_->setFuture(QtConcurrent::run([=]() -> Outcome {
        Outcome outcome;
        try {
            outcome.stats = rescan ? scanner->rescan(targetAddress, progress)
                                   : scanner->scan(targetAddress, options, progress);
        } catch (const std::exception& e) {
            outcome.error = QString::fromUtf8(e.what());
        }
        return outcome;
    }));
}

void PointerScanDialog::finish() {
    if (ignoreFinish_) {
        ignoreFinish_ = false;
        return;
    }
    progressTimer_->stop();
    scanning_ = false;
    const Outcome outcome = watcher_->result();
    QString text;
    if (!outcome.error.isEmpty()) {
        text = tr("Pointer scan failed: %1").arg(outcome.error);
    } else if (outcome.stats.cancelled) {
        text = tr("Cancelled.");
    } else if (lastWasRescan_) {
        text = tr("%L1 chains still lead to the address (%2 s).")
                   .arg(outcome.stats.results)
                   .arg(outcome.stats.seconds, 0, 'f', 2);
    } else {
        text = tr("Found %L1 chains in %2 s (%L3 pointers indexed).")
                   .arg(outcome.stats.results)
                   .arg(outcome.stats.seconds, 0, 'f', 1)
                   .arg(outcome.stats.pointers_indexed);
        if (outcome.stats.truncated) text += tr(" A limit was reached, so there may be more.");
    }
    statusLabel_->setText(text);
    emit logMessage(tr("Pointer scanner: %1").arg(text));
    fillResults();
    updateControls();
}

void PointerScanDialog::fillResults() {
    const auto& all = scanner_ ? scanner_->results() : kept_;
    std::size_t columns = 0;
    for (std::size_t i = 0; i < all.size() && i < kMaxShown; ++i) columns = std::max(columns, all[i].offsets.size());

    results_->clear();
    results_->setColumnCount(static_cast<int>(columns) + 1);
    QStringList headers{tr("Base")};
    for (std::size_t c = 1; c <= columns; ++c) headers << tr("Offset %1").arg(c);
    results_->setHorizontalHeaderLabels(headers);
    const int rows = static_cast<int>(std::min<std::size_t>(all.size(), kMaxShown));
    results_->setRowCount(rows);
    for (int r = 0; r < rows; ++r) {
        const auto& path = all[static_cast<std::size_t>(r)];
        const QString base = path.module.empty()
                                 ? formatAddress(path.base)
                                 : formatModuleOffset(QString::fromStdWString(path.module), path.base);
        results_->setItem(r, 0, new QTableWidgetItem(base));
        for (std::size_t c = 0; c < path.offsets.size(); ++c) {
            results_->setItem(r, static_cast<int>(c) + 1, new QTableWidgetItem(offsetText(path.offsets[c])));
        }
    }
    results_->setColumnWidth(0, 300);
}

bool PointerScanDialog::saveResults(const QString& path, QString* error) {
    mmod::PointerFile file;
    file.paths = scanner_ ? scanner_->results() : kept_;
    file.target = target().value_or(0);
    file.value_type = std::string(mmod::to_string(static_cast<mmod::ValueType>(typeCombo_->currentData().toInt())));
    std::string problem;
    if (!mmod::save_pointer_file(path.toStdWString(), file, &problem)) {
        if (error) *error = QString::fromStdString(problem);
        return false;
    }
    statusLabel_->setText(tr("Saved %L1 chains to %2.").arg(file.paths.size()).arg(QDir::toNativeSeparators(path)));
    emit logMessage(statusLabel_->text());
    return true;
}

bool PointerScanDialog::loadResults(const QString& path, QString* error) {
    if (scanning_) return false;
    std::string problem;
    auto file = mmod::load_pointer_file(path.toStdWString(), &problem);
    if (!file) {
        if (error) *error = QString::fromStdString(problem);
        return false;
    }
    if (const auto type = mmod::value_type_from_string(file->value_type)) {
        const int index = typeCombo_->findData(static_cast<int>(*type));
        if (index >= 0) typeCombo_->setCurrentIndex(index);
    }
    kept_ = file->paths;
    if (scanner_) scanner_->set_results(kept_);
    fillResults();
    updateControls();
    statusLabel_->setText(tr("Loaded %L1 chains. Find the value again, enter its address above and press Rescan to "
                             "keep the chains that still lead to it.")
                              .arg(kept_.size()));
    emit logMessage(tr("Pointer scanner: loaded %L1 chains from %2.").arg(kept_.size()).arg(QDir::toNativeSeparators(path)));
    return true;
}

void PointerScanDialog::updateControls() {
    const bool idle = process_ && !scanning_;
    const auto& all = scanner_ ? scanner_->results() : kept_;
    scanButton_->setEnabled(idle);
    rescanButton_->setEnabled(idle && !all.empty());
    depthSpin_->setEnabled(!scanning_);
    offsetSpin_->setEnabled(!scanning_);
    targetEdit_->setEnabled(!scanning_);
    cancelButton_->setVisible(scanning_);
    progressBar_->setVisible(scanning_);
    addButton_->setEnabled(!results_->selectionModel()->selectedRows().isEmpty());
    saveButton_->setEnabled(!scanning_ && !all.empty());
    loadButton_->setEnabled(!scanning_);
}

bool PointerScanDialog::surviveUpdates() const {
    return surviveCheck_ && surviveCheck_->isChecked();
}

}  // namespace mmod::app
