#include "debugger_dialog.hpp"

#include <QCloseEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <mmod/core/disasm.hpp>

#include <system_error>

#include "format.hpp"

namespace mmod::app {
namespace {

constexpr int kAddressRole = Qt::UserRole + 1;
constexpr int kBefore = 4;  // instructions shown before the current one
constexpr int kAfter = 14;

}  // namespace

DebuggerDialog::DebuggerDialog(std::uint32_t pid, const mmod::ModuleMap& modules, mmod::Address breakpoint,
                               QWidget* parent)
    : QDialog(parent), modules_(modules) {
    setObjectName(QStringLiteral("debuggerDialog"));
    setWindowTitle(tr("Debugger: pause at %1").arg(where(breakpoint)));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(this);

    auto* intro = new QLabel(tr("The game pauses when it reaches the breakpoint. While it's paused the whole game "
                                "is paused; closing this window lets it carry on."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("debugStatus"));
    status_->setWordWrap(true);
    layout->addWidget(status_);
    breakpoint_ = new QLabel;
    breakpoint_->setObjectName(QStringLiteral("debugBreakpoint"));
    layout->addWidget(breakpoint_);

    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    auto* splitter = new QSplitter;
    code_ = new QTableWidget(0, 2);
    code_->setObjectName(QStringLiteral("debugCode"));
    code_->setHorizontalHeaderLabels({tr("Address"), tr("Instruction")});
    code_->horizontalHeader()->setStretchLastSection(true);
    code_->verticalHeader()->hide();
    code_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    code_->setSelectionBehavior(QAbstractItemView::SelectRows);
    code_->setSelectionMode(QAbstractItemView::SingleSelection);
    code_->setFont(mono);
    code_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(code_, &QTableWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        const auto* item = code_->itemAt(pos);
        if (!item || !stepper_) return;
        const auto at = static_cast<mmod::Address>(code_->item(item->row(), 0)->data(kAddressRole).toULongLong());
        QMenu menu(this);
        menu.addAction(tr("Move the breakpoint here"), this, [this, at] {
            stepper_->set_breakpoint(at);
            breakpoint_->setText(tr("Breakpoint: %1").arg(where(at)));
        });
        menu.addAction(tr("Show in the Memory tab"), this, [this, at] { emit showCodeRequested(at); });
        menu.exec(code_->viewport()->mapToGlobal(pos));
    });
    splitter->addWidget(code_);
    registers_ = new QTableWidget(0, 2);
    registers_->setObjectName(QStringLiteral("debugRegisters"));
    registers_->setHorizontalHeaderLabels({tr("Register"), tr("Value")});
    registers_->horizontalHeader()->setStretchLastSection(true);
    registers_->verticalHeader()->hide();
    registers_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    registers_->setFont(mono);
    splitter->addWidget(registers_);
    for (auto* table : {code_, registers_}) {
        table->verticalHeader()->setDefaultSectionSize(QFontMetrics(mono).height() + 6);
    }
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    auto* buttons = new QHBoxLayout;
    stepInto_ = new QPushButton(tr("Step into (F7)"));
    stepInto_->setObjectName(QStringLiteral("debugStepInto"));
    stepInto_->setToolTip(tr("Run one instruction, going into calls"));
    stepOver_ = new QPushButton(tr("Step over (F8)"));
    stepOver_->setObjectName(QStringLiteral("debugStepOver"));
    stepOver_->setToolTip(tr("Run one instruction; a call runs to its end"));
    run_ = new QPushButton(tr("Run (F9)"));
    run_->setObjectName(QStringLiteral("debugRun"));
    run_->setToolTip(tr("Let the game carry on until it reaches the breakpoint again"));
    auto* stop = new QPushButton(tr("Stop debugging"));
    stop->setObjectName(QStringLiteral("debugStop"));
    stop->setToolTip(tr("Remove the breakpoint and let the game carry on"));
    buttons->addWidget(stepInto_);
    buttons->addWidget(stepOver_);
    buttons->addWidget(run_);
    buttons->addStretch();
    buttons->addWidget(stop);
    layout->addLayout(buttons);
    connect(stepInto_, &QPushButton::clicked, this, [this] { if (stepper_) stepper_->step_into(); setPaused(false); });
    connect(stepOver_, &QPushButton::clicked, this, [this] { if (stepper_) stepper_->step_over(); setPaused(false); });
    connect(run_, &QPushButton::clicked, this, [this] { if (stepper_) stepper_->run(); setPaused(false); });
    connect(stop, &QPushButton::clicked, this, &QDialog::close);
    new QShortcut(QKeySequence(Qt::Key_F7), this, [this] { if (stepInto_->isEnabled()) stepInto_->click(); });
    new QShortcut(QKeySequence(Qt::Key_F8), this, [this] { if (stepOver_->isEnabled()) stepOver_->click(); });
    new QShortcut(QKeySequence(Qt::Key_F9), this, [this] { if (run_->isEnabled()) run_->click(); });

    try {
        process_ = mmod::Process::open(pid);
    } catch (const std::system_error& e) {
        error_ = QString::fromLocal8Bit(e.what());
    }
    std::string problem;
    if (error_.isEmpty()) stepper_ = mmod::CodeStepper::start(pid, breakpoint, &problem);
    if (!stepper_) {
        if (error_.isEmpty()) error_ = QString::fromStdString(problem);
        status_->setText(tr("Couldn't start debugging: %1").arg(error_));
        setPaused(false);
        running_ = false;
    } else {
        status_->setText(tr("Waiting for the game to reach %1…").arg(where(breakpoint)));
        breakpoint_->setText(tr("Breakpoint: %1").arg(where(breakpoint)));
        setPaused(false);
        timer_ = new QTimer(this);
        connect(timer_, &QTimer::timeout, this, &DebuggerDialog::poll);
        timer_->start(50);
    }
    resize(900, 560);
}

DebuggerDialog::~DebuggerDialog() = default;

void DebuggerDialog::closeEvent(QCloseEvent* event) {
    if (stepper_) {
        stepper_->stop();  // lets the game carry on
        emit logMessage(tr("Stopped debugging; the game carries on."));
        stepper_.reset();
    }
    QDialog::closeEvent(event);
}

QString DebuggerDialog::where(mmod::Address address) const {
    if (const auto* m = modules_.find(address)) {
        return QString::fromStdWString(m->name) + QLatin1Char('+') +
               QString::number(address - m->base, 16).toUpper();
    }
    return formatAddress(address);
}

void DebuggerDialog::setPaused(bool paused) {
    stepInto_->setEnabled(paused);
    stepOver_->setEnabled(paused);
    run_->setEnabled(paused);
    if (!paused && stepper_ && running_) status_->setText(tr("Running…"));
}

void DebuggerDialog::poll() {
    if (!stepper_) return;
    if (!stepper_->running()) {
        if (running_) {
            running_ = false;
            const QString why = QString::fromStdString(stepper_->problem());
            status_->setText(why.isEmpty() ? tr("Debugging stopped.") : tr("Debugging stopped: %1").arg(why));
            setPaused(false);
        }
        return;
    }
    const auto state = stepper_->state();
    if (state.paused && state.pauses != shownPauses_) {
        shownPauses_ = state.pauses;
        showPause(state);
    }
}

void DebuggerDialog::showPause(const mmod::StepperState& state) {
    status_->setText(tr("Paused at %1 (game thread %2, %3). The game is paused.")
                         .arg(where(state.ip))
                         .arg(state.thread)
                         .arg(state.why == "breakpoint" ? tr("reached the breakpoint") : tr("after a step")));

    // The code: a few instructions before (if they can be worked out) and the ones after.
    std::vector<mmod::Instruction> before;
    mmod::Address at = state.ip;
    for (int i = 0; i < kBefore; ++i) {
        const auto previous = mmod::instruction_before(process_, at);
        if (!previous) break;
        before.insert(before.begin(), *previous);
        at = previous->address;
    }
    auto lines = before;
    const auto after = mmod::disassemble(process_, state.ip, kAfter);
    lines.insert(lines.end(), after.begin(), after.end());
    code_->setRowCount(static_cast<int>(lines.size()));
    int current = -1;
    for (int r = 0; r < static_cast<int>(lines.size()); ++r) {
        const auto& line = lines[static_cast<std::size_t>(r)];
        auto* address = new QTableWidgetItem(where(line.address));
        address->setData(kAddressRole, QVariant::fromValue<qulonglong>(line.address));
        auto* text = new QTableWidgetItem(QString::fromStdString(line.text));
        if (line.address == state.ip) {
            current = r;
            QFont bold = code_->font();
            bold.setBold(true);
            address->setFont(bold);
            text->setFont(bold);
            address->setText(QStringLiteral("▶ ") + address->text());
        }
        code_->setItem(r, 0, address);
        code_->setItem(r, 1, text);
    }
    code_->resizeColumnToContents(0);
    if (current >= 0) {
        code_->selectRow(current);
        code_->scrollToItem(code_->item(current, 0), QAbstractItemView::PositionAtCenter);
    }

    // Registers; the ones that changed since the last stop in bold.
    const auto& r = state.registers;
    const bool is32 = process_.pointer_size() == 4;
    struct Reg {
        const char* name64;
        const char* name32;
        std::uint64_t now;
        std::uint64_t before;
    };
    const auto& p = lastRegisters_;
    std::vector<Reg> regs = {
        {"rax", "eax", r.rax, p.rax}, {"rbx", "ebx", r.rbx, p.rbx}, {"rcx", "ecx", r.rcx, p.rcx},
        {"rdx", "edx", r.rdx, p.rdx}, {"rsi", "esi", r.rsi, p.rsi}, {"rdi", "edi", r.rdi, p.rdi},
        {"rbp", "ebp", r.rbp, p.rbp}, {"rsp", "esp", r.rsp, p.rsp},
    };
    if (!is32) {
        regs.insert(regs.end(), {{"r8", "", r.r8, p.r8},    {"r9", "", r.r9, p.r9},    {"r10", "", r.r10, p.r10},
                                 {"r11", "", r.r11, p.r11}, {"r12", "", r.r12, p.r12}, {"r13", "", r.r13, p.r13},
                                 {"r14", "", r.r14, p.r14}, {"r15", "", r.r15, p.r15}});
    }
    regs.push_back({"rip", "eip", r.rip, p.rip});
    const bool first = shownPauses_ <= 1;
    registers_->setRowCount(static_cast<int>(regs.size()) + 1);
    for (int i = 0; i < static_cast<int>(regs.size()); ++i) {
        const auto& g = regs[static_cast<std::size_t>(i)];
        auto* name = new QTableWidgetItem(QString::fromLatin1(is32 ? g.name32 : g.name64));
        auto* value = new QTableWidgetItem(is32 ? QStringLiteral("%1").arg(g.now, 8, 16, QLatin1Char('0')).toUpper()
                                                : QStringLiteral("%1").arg(g.now, 16, 16, QLatin1Char('0')).toUpper());
        if (!first && g.now != g.before) {
            QFont bold = registers_->font();
            bold.setBold(true);
            name->setFont(bold);
            value->setFont(bold);
        }
        registers_->setItem(i, 0, name);
        registers_->setItem(i, 1, value);
    }
    const int f = static_cast<int>(regs.size());
    registers_->setItem(f, 0, new QTableWidgetItem(tr("flags")));
    QStringList set;
    const std::pair<std::uint32_t, const char*> bits[] = {{0x1, "CF"}, {0x4, "PF"}, {0x40, "ZF"}, {0x80, "SF"}, {0x800, "OF"}};
    for (const auto& [bit, label] : bits) {
        if (state.flags & bit) set << QString::fromLatin1(label);
    }
    registers_->setItem(f, 1, new QTableWidgetItem(set.isEmpty() ? QStringLiteral("-") : set.join(QLatin1Char(' '))));
    registers_->resizeColumnToContents(0);
    lastRegisters_ = r;
    setPaused(true);
    raise();
}

}  // namespace mmod::app
