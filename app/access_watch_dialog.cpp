#include "access_watch_dialog.hpp"

#include <QCloseEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "format.hpp"

namespace mmod::app {
namespace {

enum Column { CountColumn, AddressColumn, InstructionColumn, BlueprintColumn };
constexpr int kAddressRole = Qt::UserRole + 1;

QString kindText(mmod::WatchKind kind) {
    switch (kind) {
        case mmod::WatchKind::Writes: return QObject::tr("writes to");
        case mmod::WatchKind::Accesses: return QObject::tr("reads or writes");
        case mmod::WatchKind::Executes: return QObject::tr("runs the instruction at");
    }
    return {};
}

}  // namespace

AccessWatchDialog::AccessWatchDialog(std::uint32_t pid, const mmod::ModuleMap& modules, mmod::Address address, int size,
                                     mmod::WatchKind kind, std::shared_ptr<mmod::unreal::Reader> reader, QWidget* parent)
    : QDialog(parent), modules_(modules), address_(address), kind_(kind) {
    setObjectName(QStringLiteral("accessWatchDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(kind == mmod::WatchKind::Executes ? tr("When %1 runs").arg(where(address))
                                                     : tr("What %1 %2").arg(kindText(kind), where(address)));
    resize(860, 480);

    auto* layout = new QVBoxLayout(this);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("accessWatchStatus"));
    status_->setWordWrap(true);
    layout->addWidget(status_);

    auto* splitter = new QSplitter(Qt::Vertical, this);
    table_ = new QTableWidget(0, 4, this);
    table_->setObjectName(QStringLiteral("accessWatchTable"));
    table_->setHorizontalHeaderLabels({tr("Count"), tr("Instruction address"), tr("Instruction"), tr("Blueprint function")});
    table_->setColumnWidth(InstructionColumn, 300);
    table_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->setWordWrap(false);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(CountColumn, 90);
    table_->setColumnWidth(AddressColumn, 300);
    registers_ = new QPlainTextEdit(this);
    registers_->setObjectName(QStringLiteral("accessWatchRegisters"));
    registers_->setReadOnly(true);
    registers_->setMinimumHeight(8 * registers_->fontMetrics().height());
    registers_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    registers_->setPlaceholderText(tr("Select an instruction to see the CPU registers the first time it ran."));
    splitter->addWidget(table_);
    splitter->addWidget(registers_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    auto* buttons = new QHBoxLayout;
    showButton_ = new QPushButton(tr("Show code"));
    showButton_->setObjectName(QStringLiteral("accessWatchShowButton"));
    disableButton_ = new QPushButton(tr("Disable instruction…"));
    disableButton_->setObjectName(QStringLiteral("accessWatchDisableButton"));
    disableButton_->setToolTip(tr("Replace the selected instruction with NOPs so the game stops doing it "
                                  "(you can restore it from the Memory tab)."));
    stopButton_ = new QPushButton(tr("Stop"));
    stopButton_->setObjectName(QStringLiteral("accessWatchStopButton"));
    auto* close = new QPushButton(tr("Close"));
    buttons->addWidget(showButton_);
    buttons->addWidget(disableButton_);
    buttons->addStretch(1);
    buttons->addWidget(stopButton_);
    buttons->addWidget(close);
    layout->addLayout(buttons);

    connect(table_, &QTableWidget::itemSelectionChanged, this, &AccessWatchDialog::showRegisters);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this] {
        if (const auto at = selectedInstruction()) emit showCodeRequested(*at);
    });
    connect(showButton_, &QPushButton::clicked, this, [this] {
        if (const auto at = selectedInstruction()) emit showCodeRequested(*at);
    });
    connect(disableButton_, &QPushButton::clicked, this, [this] {
        if (const auto at = selectedInstruction()) emit disableRequested(*at);
    });
    connect(stopButton_, &QPushButton::clicked, this, &AccessWatchDialog::stop);
    connect(close, &QPushButton::clicked, this, &QDialog::close);

    std::string problem;
    mmod::HitAnnotator blueprint;
    if (reader) {
        blueprint = [reader](const mmod::Process&, mmod::Address sp) { return reader->script_frames_text(sp); };
    }
    watcher_ = mmod::AccessWatcher::start(pid, address, static_cast<std::size_t>(size), kind, &problem, blueprint);
    if (!watcher_) {
        error_ = QString::fromStdString(problem);
        status_->setText(tr("Couldn't start watching: %1").arg(error_));
        stopButton_->setEnabled(false);
    } else {
        status_->setText(tr("Watching… do something in the game that changes or uses the value."));
        timer_ = new QTimer(this);
        timer_->setInterval(250);
        connect(timer_, &QTimer::timeout, this, &AccessWatchDialog::refresh);
        timer_->start();
    }
    refresh();
}

AccessWatchDialog::~AccessWatchDialog() {
    stop();
}

QString AccessWatchDialog::where(mmod::Address address) const {
    if (const auto* module = modules_.find(address)) {
        return formatModuleOffset(QString::fromStdWString(module->name), address - module->base);
    }
    return formatAddress(address);
}

std::vector<mmod::AccessHit> AccessWatchDialog::hits() const {
    return watcher_ ? watcher_->hits() : hits_;
}

void AccessWatchDialog::stop() {
    if (!watcher_ || !watcher_->running()) {
        if (timer_) timer_->stop();
        return;
    }
    hits_ = watcher_->hits();
    watcher_->stop();
    if (timer_) timer_->stop();
    refresh();
    emit logMessage(tr("Stopped watching %1 (%n instruction(s) found).", nullptr, static_cast<int>(hits_.size()))
                        .arg(where(address_)));
}

void AccessWatchDialog::closeEvent(QCloseEvent* event) {
    stop();
    QDialog::closeEvent(event);
}

std::optional<mmod::Address> AccessWatchDialog::selectedInstruction() const {
    const auto rows = table_->selectionModel()->selectedRows();
    if (rows.isEmpty()) return std::nullopt;
    const auto* item = table_->item(rows.first().row(), AddressColumn);
    if (!item) return std::nullopt;
    return static_cast<mmod::Address>(item->data(kAddressRole).toULongLong());
}

void AccessWatchDialog::refresh() {
    if (watcher_) hits_ = watcher_->hits();
    const auto selected = selectedInstruction();
    const bool running = watcher_ && watcher_->running();
    if (watcher_) {
        QString text;
        if (running) {
            text = hits_.empty() ? tr("Watching… nothing yet. Do something in the game that changes or uses the value.")
                                 : tr("Watching… %n instruction(s) so far, %1 hit(s) in total.", nullptr,
                                      static_cast<int>(hits_.size()))
                                       .arg(watcher_->total());
        } else {
            text = tr("Stopped. %n instruction(s), %1 hit(s) in total.", nullptr, static_cast<int>(hits_.size()))
                       .arg(watcher_->total());
            const auto problem = watcher_->problem();
            if (!problem.empty()) text += QStringLiteral(" ") + QString::fromStdString(problem);
            if (timer_) timer_->stop();
        }
        status_->setText(text);
    }
    stopButton_->setEnabled(running);

    const QSignalBlocker block(table_);
    table_->setRowCount(static_cast<int>(hits_.size()));
    int selectRow = -1;
    for (int row = 0; row < static_cast<int>(hits_.size()); ++row) {
        const auto& hit = hits_[static_cast<std::size_t>(row)];
        auto* count = new QTableWidgetItem(QString::number(hit.count));
        count->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto* address = new QTableWidgetItem(where(hit.instruction));
        address->setData(kAddressRole, static_cast<qulonglong>(hit.instruction));
        address->setToolTip(formatAddress(hit.instruction));
        table_->setItem(row, CountColumn, count);
        table_->setItem(row, AddressColumn, address);
        table_->setItem(row, InstructionColumn, new QTableWidgetItem(QString::fromStdString(hit.text)));
        QString blueprint = hit.notes.empty() ? QString() : QString::fromStdString(hit.notes.front().first);
        if (hit.notes.size() > 1) blueprint += tr("  (+%n more)", nullptr, static_cast<int>(hit.notes.size() - 1));
        table_->setItem(row, BlueprintColumn, new QTableWidgetItem(blueprint));
        if (selected && *selected == hit.instruction) selectRow = row;
    }
    if (selectRow < 0 && !hits_.empty() && !selected) selectRow = 0;
    if (selectRow >= 0) table_->selectRow(selectRow);
    showButton_->setEnabled(!hits_.empty());
    disableButton_->setEnabled(!hits_.empty());
    showRegisters();
}

void AccessWatchDialog::showRegisters() {
    const auto at = selectedInstruction();
    if (!at) {
        registers_->clear();
        return;
    }
    for (const auto& hit : hits_) {
        if (hit.instruction != *at) continue;
        const auto& r = hit.registers;
        auto reg = [](const char* name, std::uint64_t value) {
            return QStringLiteral("%1 = %2").arg(QLatin1String(name), -3).arg(value, 16, 16, QLatin1Char('0')).toUpper();
        };
        QStringList lines;
        lines << QStringLiteral("%1    %2    %3    %4").arg(reg("rax", r.rax), reg("rbx", r.rbx), reg("rcx", r.rcx), reg("rdx", r.rdx));
        lines << QStringLiteral("%1    %2    %3    %4").arg(reg("rsi", r.rsi), reg("rdi", r.rdi), reg("rbp", r.rbp), reg("rsp", r.rsp));
        lines << QStringLiteral("%1    %2    %3    %4").arg(reg("r8", r.r8), reg("r9", r.r9), reg("r10", r.r10), reg("r11", r.r11));
        lines << QStringLiteral("%1    %2    %3    %4").arg(reg("r12", r.r12), reg("r13", r.r13), reg("r14", r.r14), reg("r15", r.r15));
        lines << reg("rip", r.rip);
        QString text = tr("%1   %2\n").arg(where(hit.instruction), QString::fromStdString(hit.text));
        const auto* module = modules_.find(hit.instruction);
        if (module && mmod::is_shared_system_module(*module)) {
            text += tr("Shared code in %1 that the whole game uses (it can't be disabled). The callers below show "
                       "which game code used it.\n")
                        .arg(QString::fromStdWString(module->name));
        }
        if (!hit.notes.empty()) {
            text += tr("\nBlueprint functions running (most frequent first):\n");
            for (const auto& [note, count] : hit.notes) text += QStringLiteral("  %1  %2x\n").arg(QString::fromStdString(note)).arg(count);
        }
        if (!hit.callers.empty()) {
            text += tr("\nCalled from (most frequent first):\n");
            for (const auto& [caller, count] : hit.callers) text += QStringLiteral("  %1  %2x\n").arg(where(caller)).arg(count);
        }
        if (!hit.stack.empty()) {
            text += tr("\nProbable call stack the first time (nearest first):\n");
            for (const auto caller : hit.stack) text += QStringLiteral("  %1\n").arg(where(caller));
        }
        registers_->setPlainText(text + tr("\nRegisters the first time:\n") + lines.join(QLatin1Char('\n')));
        return;
    }
}

}  // namespace mmod::app
