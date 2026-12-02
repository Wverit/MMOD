#include "memory_panel.hpp"

#include <mmod/core/symbols.hpp>

#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>

#include <windows.h>

#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

#include <mmod/core/unreal_path.hpp>
#include <mmod/core/autoassembler.hpp>

#include "address_list.hpp"
#include "format.hpp"
#include "hex_view.hpp"
#include "target_text.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

constexpr int kCodeRows = 120;
enum CodeColumn { AddressColumn, BytesColumn, InstructionColumn };
constexpr int kAddressRole = Qt::UserRole + 1;


QString protectionText(std::uint32_t protect) {
    switch (protect & 0xFF) {
        case PAGE_READONLY: return QStringLiteral("read");
        case PAGE_READWRITE: return QStringLiteral("read/write");
        case PAGE_WRITECOPY: return QStringLiteral("read/copy-on-write");
        case PAGE_EXECUTE: return QStringLiteral("execute");
        case PAGE_EXECUTE_READ: return QStringLiteral("read/execute (code)");
        case PAGE_EXECUTE_READWRITE: return QStringLiteral("read/write/execute");
        case PAGE_EXECUTE_WRITECOPY: return QStringLiteral("read/execute/copy-on-write");
        default: return QStringLiteral("no access");
    }
}

}  // namespace

MemoryPanel::MemoryPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);

    auto* top = new QHBoxLayout;
    backButton_ = new QPushButton(tr("Back"));
    backButton_->setObjectName(QStringLiteral("memoryBackButton"));
    backButton_->setEnabled(false);
    addressEdit_ = new QLineEdit;
    addressEdit_->setObjectName(QStringLiteral("memoryAddressEdit"));
    addressEdit_->setPlaceholderText(tr("Address, Game.exe+1A2B0, a pointer chain, or an Unreal path like player.Health"));
    addressEdit_->setClearButtonEnabled(true);
    auto* go = new QPushButton(tr("Go"));
    go->setObjectName(QStringLiteral("memoryGoButton"));
    top->addWidget(backButton_);
    top->addWidget(addressEdit_, 1);
    top->addWidget(go);
    layout->addLayout(top);

    regionLabel_ = new QLabel;
    regionLabel_->setObjectName(QStringLiteral("memoryRegionLabel"));
    regionLabel_->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(regionLabel_);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    hex_ = new HexView(this);
    hex_->setObjectName(QStringLiteral("memoryHexView"));

    auto* codeBox = new QWidget(this);
    auto* codeLayout = new QVBoxLayout(codeBox);
    codeLayout->setContentsMargins(0, 0, 0, 0);
    auto* codeButtons = new QHBoxLayout;
    auto* earlier = new QPushButton(tr("Earlier"));
    earlier->setObjectName(QStringLiteral("codeEarlierButton"));
    auto* later = new QPushButton(tr("Later"));
    later->setObjectName(QStringLiteral("codeLaterButton"));
    auto* codeHint = new QLabel(tr("Double-click a jump or call to follow it. Right-click for more."));
    codeHint->setForegroundRole(QPalette::PlaceholderText);
    codeButtons->addWidget(earlier);
    codeButtons->addWidget(later);
    codeButtons->addWidget(codeHint, 1);
    codeLayout->addLayout(codeButtons);
    codeTable_ = new QTableWidget(0, 3, this);
    codeTable_->setObjectName(QStringLiteral("memoryCodeTable"));
    codeTable_->setHorizontalHeaderLabels({tr("Address"), tr("Bytes"), tr("Instruction")});
    codeTable_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    codeTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    codeTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    codeTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    codeTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    codeTable_->setWordWrap(false);
    codeTable_->verticalHeader()->hide();
    codeTable_->verticalHeader()->setDefaultSectionSize(20);
    codeTable_->horizontalHeader()->setStretchLastSection(true);
    codeTable_->setColumnWidth(AddressColumn, 300);
    codeTable_->setColumnWidth(BytesColumn, 190);
    codeLayout->addWidget(codeTable_, 1);

    splitter->addWidget(hex_);
    splitter->addWidget(codeBox);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter, 1);

    connect(go, &QPushButton::clicked, this, [this] {
        QString error;
        if (!goTo(addressEdit_->text(), &error)) QMessageBox::warning(this, tr("Memory"), error);
    });
    connect(addressEdit_, &QLineEdit::returnPressed, go, &QPushButton::click);
    connect(backButton_, &QPushButton::clicked, this, [this] {
        if (history_.size() < 2) return;
        history_.removeLast();
        const mmod::Address previous = history_.takeLast();
        showMemory(previous);
    });
    connect(earlier, &QPushButton::clicked, this, [this] {
        // Step back about a screen: find instruction boundaries before the current start.
        mmod::Address at = codeStart_;
        for (int i = 0; i < 40 && process_; ++i) {
            const auto before = mmod::instruction_before(*process_, at);
            if (!before) break;
            at = before->address;
        }
        if (at == codeStart_) at = codeStart_ - 64;
        showCode(at);
    });
    connect(later, &QPushButton::clicked, this, [this] {
        if (!code_.empty()) showCode(code_.back().address + code_.back().length);
    });
    connect(codeTable_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < static_cast<int>(code_.size()) && code_[static_cast<std::size_t>(row)].target) {
            showCode(*code_[static_cast<std::size_t>(row)].target);
        }
    });
    connect(codeTable_, &QTableWidget::customContextMenuRequested, this, &MemoryPanel::codeContextMenu);
    connect(hex_, &HexView::disassembleRequested, this, &MemoryPanel::showCode);
    connect(hex_, &HexView::watchRequested, this, &MemoryPanel::watchRequested);
    connect(hex_, &HexView::dissectRequested, this, &MemoryPanel::dissectRequested);
    connect(hex_, &HexView::logMessage, this, &MemoryPanel::logMessage);
    connect(hex_, &HexView::selectionChanged, this, &MemoryPanel::updateRegionLabel);
    connect(hex_, &HexView::addRequested, this, [this](mmod::Address at, mmod::ValueType type) {
        mmod::PointerPath path{L"", at, {}};
        if (const auto* module = modules_.find(at)) path = {module->name, at - module->base, {}};
        emit addRequested(path, type, static_cast<int>(mmod::fixed_size(type)), QString());
    });
}

void MemoryPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    hex_->setProcess(process, modules);
    if (!process) {
        reader_.reset();
        code_.clear();
        codeTable_->setRowCount(0);
        history_.clear();
        backButton_->setEnabled(false);
        regionLabel_->clear();
        if (!patches_.isEmpty()) {
            emit logMessage(tr("Detached with %n instruction(s) still disabled in the game (until it restarts).", nullptr,
                               static_cast<int>(patches_.size())));
        }
        patches_.clear();
        return;
    }
    // Start at the game's own code.
    for (const auto& m : modules.modules()) {
        if (_wcsicmp(m.name.c_str(), process->name().c_str()) == 0) {
            showMemory(m.base);
            showCode(m.base + 0x1000);
            break;
        }
    }
}

void MemoryPanel::setModules(const mmod::ModuleMap& modules) {
    modules_ = modules;
    hex_->setModules(modules);
}

QString MemoryPanel::where(mmod::Address address) const {
    if (const auto* module = modules_.find(address)) {
        return formatModuleOffset(QString::fromStdWString(module->name), address - module->base);
    }
    return formatAddress(address);
}

QString MemoryPanel::symbolText(mmod::Address address) const {
    const auto* module = modules_.find(address);
    if (!module) return {};
    if (!mmod::pdb_tried(*module)) {
        // Load its .pdb (if it has one) off the window's thread; large ones take a while. The code
        // is filled again with names once it's there.
        const QString key = QString::fromStdWString(module->path);
        if (!pdbLoading_.contains(key)) {
            pdbLoading_.insert(key);
            const mmod::ModuleInfo copy = *module;
            auto* self = const_cast<MemoryPanel*>(this);
            auto* watcher = new QFutureWatcher<bool>(self);
            connect(watcher, &QFutureWatcher<bool>::finished, self, [self, watcher] {
                watcher->deleteLater();
                if (watcher->result() && self->process_) self->fillCode();
            });
            watcher->setFuture(QtConcurrent::run([copy] { return mmod::has_pdb(copy); }));
        }
        return {};
    }
    const auto symbol = mmod::pdb_symbol(*module, address, false);
    if (!symbol) return {};
    QString name = QString::fromStdString(symbol->name);
    if (symbol->displacement) name += QStringLiteral("+0x") + QString::number(symbol->displacement, 16).toUpper();
    return name;
}

std::optional<mmod::Address> MemoryPanel::resolve(const QString& text, QString* error) const {
    return resolveTargetText(text, process_, modules_, reader_.get(), error);
}

bool MemoryPanel::goTo(const QString& text, QString* error) {
    QString problem;
    const auto at = resolve(text, &problem);
    if (!at) {
        if (error) *error = problem;
        return false;
    }
    showMemory(*at);
    addressEdit_->setText(text.trimmed());  // keep what was typed (a path stays a path)
    // If it's in code, show the instructions there too.
    for (const auto& r : process_->regions()) {
        if (*at >= r.base && *at < r.base + r.size && r.executable()) {
            showCode(*at);
            break;
        }
    }
    return true;
}

void MemoryPanel::showMemory(mmod::Address address) {
    hex_->goTo(address);
    addressEdit_->setText(where(address));
    if (history_.isEmpty() || history_.last() != address) history_.append(address);
    backButton_->setEnabled(history_.size() > 1);
    updateRegionLabel(address);
}

void MemoryPanel::updateRegionLabel(mmod::Address address) {
    if (!process_) return;
    for (const auto& r : process_->regions()) {
        if (address < r.base || address >= r.base + r.size) continue;
        QString text = tr("%1: in a %2 region %3–%4 (%5)")
                           .arg(where(address), protectionText(r.protect), formatAddress(r.base),
                                formatAddress(r.base + r.size), formatSize(r.size));
        if (const auto* module = modules_.find(address)) text += tr(", part of %1").arg(QString::fromStdWString(module->name));
        regionLabel_->setText(text);
        return;
    }
    regionLabel_->setText(tr("%1: not mapped (nothing there)").arg(formatAddress(address)));
}

void MemoryPanel::showCode(mmod::Address address) {
    codeStart_ = address;
    fillCode();
}

void MemoryPanel::fillCode() {
    code_ = process_ ? mmod::disassemble(*process_, codeStart_, kCodeRows) : std::vector<mmod::Instruction>{};
    codeTable_->setRowCount(static_cast<int>(code_.size()));
    const QColor accent = palette().color(QPalette::Link);
    const QColor warn = changedValueColor(palette());
    for (int row = 0; row < static_cast<int>(code_.size()); ++row) {
        const auto& i = code_[static_cast<std::size_t>(row)];
        QString bytes;
        for (int b = 0; b < i.length; ++b) bytes += QStringLiteral("%1 ").arg(i.bytes[b], 2, 16, QLatin1Char('0')).toUpper();
        QString text = QString::fromStdString(i.text);
        if (i.target) {
            text += QStringLiteral("    ; %1").arg(where(*i.target));
            if (const QString name = symbolText(*i.target); !name.isEmpty()) text += QLatin1Char(' ') + name;
        }
        auto* address = new QTableWidgetItem(where(i.address));
        address->setData(kAddressRole, static_cast<qulonglong>(i.address));
        const QString inside = symbolText(i.address);
        address->setToolTip(inside.isEmpty() ? formatAddress(i.address)
                                             : tr("%1\nin %2 (from the game's debug symbols)").arg(formatAddress(i.address), inside));
        if (!inside.isEmpty() && !inside.contains(QLatin1Char('+'))) {
            // The start of a named function: say so on its first line.
            text = QStringLiteral("%1:    %2").arg(inside, text);
        }
        auto* instruction = new QTableWidgetItem(text);
        // Disabled instructions show as NOPs; mark them so they're easy to spot.
        const bool disabled = patches_.contains(i.address);
        bool insidePatch = false;
        for (auto it = patches_.begin(); it != patches_.end(); ++it) {
            insidePatch = insidePatch || (i.address >= it.key() && i.address < it.key() + it.value().size());
        }
        if (disabled || insidePatch) {
            instruction->setText(text + tr("    (changed by MMOD)"));
            for (auto* item : {address, instruction}) item->setForeground(warn);
        } else if (i.target) {
            instruction->setForeground(accent);
            instruction->setToolTip(tr("Double-click to follow"));
        }
        codeTable_->setItem(row, AddressColumn, address);
        codeTable_->setItem(row, BytesColumn, new QTableWidgetItem(bytes.trimmed()));
        codeTable_->setItem(row, InstructionColumn, instruction);
    }
    if (code_.empty() && process_) {
        codeTable_->setRowCount(1);
        codeTable_->setItem(0, InstructionColumn, new QTableWidgetItem(tr("No readable code at %1.").arg(where(codeStart_))));
    }
}

bool MemoryPanel::disableInstruction(mmod::Address address, QString* error) {
    if (!process_) return false;
    if (patches_.contains(address)) return true;
    const auto code = mmod::disassemble(*process_, address, 1);
    if (code.empty()) {
        if (error) *error = tr("There's no valid instruction at %1.").arg(where(address));
        return false;
    }
    if (const auto* module = modules_.find(address); module && mmod::is_shared_system_module(*module)) {
        if (error) {
            *error = tr("%1 is shared code in %2 that the whole game (and Windows) uses. Disabling it would break "
                        "everything, so MMOD won't. Look at who calls it (the watch window lists callers), or freeze "
                        "the value in the address list instead.")
                         .arg(where(address), QString::fromStdWString(module->name));
        }
        return false;
    }
    const QByteArray original(reinterpret_cast<const char*>(code[0].bytes.data()), code[0].length);
    const QByteArray nops(code[0].length, '\x90');
    if (!mmod::write_code(*process_, address, nops.constData(), static_cast<std::size_t>(nops.size()))) {
        if (error) *error = tr("Couldn't write to %1.").arg(where(address));
        return false;
    }
    patches_.insert(address, original);
    emit logMessage(tr("Disabled the instruction at %1 (%2).").arg(where(address), QString::fromStdString(code[0].text)));
    fillCode();
    return true;
}

bool MemoryPanel::assembleAt(mmod::Address address, const QString& code, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    if (!process_) return fail(tr("Attach to a game first."));
    if (const auto* module = modules_.find(address); module && mmod::is_shared_system_module(*module)) {
        return fail(tr("%1 is shared code in %2 that the whole game (and Windows) uses; MMOD won't change it.")
                        .arg(where(address), QString::fromStdWString(module->name)));
    }
    // Assemble with the Auto Assembler (hex numbers, symbols), without writing yet.
    mmod::AutoAssembler aa(*process_);
    aa.set_modules(modules_);
    const std::string script = QStringLiteral("%1:\n%2\n").arg(address, 0, 16).arg(code).toStdString();
    const auto r = aa.run(script, mmod::ScriptSection::Enable, "assemble-here", true);
    if (!r.ok) return fail(QString::fromStdString(r.error));
    std::vector<std::uint8_t> bytes = r.writes.empty() ? std::vector<std::uint8_t>{} : r.writes.front().bytes;
    if (bytes.empty()) return fail(tr("There's no code to write."));
    // Cover whole instructions, and pad the rest with NOPs.
    std::size_t covered = 0;
    for (const auto& i : mmod::disassemble(*process_, address, 16)) {
        if (covered >= bytes.size()) break;
        covered += i.length;
    }
    if (covered < bytes.size()) return fail(tr("There isn't enough valid code at %1 to replace.").arg(where(address)));
    bytes.resize(covered, 0x90);
    QByteArray original(static_cast<qsizetype>(covered), '\0');
    if (process_->read(address, original.data(), covered) != covered) return fail(tr("Can't read the code there."));
    if (!mmod::write_code(*process_, address, bytes.data(), bytes.size())) return fail(tr("Couldn't write to %1.").arg(where(address)));
    if (!patches_.contains(address)) patches_.insert(address, original);  // keep the first original for restoring
    emit logMessage(tr("Assembled %1 bytes at %2: %3").arg(bytes.size()).arg(where(address), code.simplified()));
    fillCode();
    return true;
}

bool MemoryPanel::restoreInstruction(mmod::Address address) {
    if (!process_ || !patches_.contains(address)) return false;
    const QByteArray original = patches_.take(address);
    mmod::write_code(*process_, address, original.constData(), static_cast<std::size_t>(original.size()));
    emit logMessage(tr("Restored the instruction at %1.").arg(where(address)));
    fillCode();
    return true;
}

void MemoryPanel::codeContextMenu(const QPoint& position) {
    const int row = codeTable_->rowAt(position.y());
    if (row < 0 || row >= static_cast<int>(code_.size())) return;
    const auto& i = code_[static_cast<std::size_t>(row)];
    const mmod::Address at = i.address;
    QMenu menu(this);
    if (patches_.contains(at)) {
        menu.addAction(tr("Restore the original instruction"), this, [this, at] { restoreInstruction(at); });
    } else {
        menu.addAction(tr("Disable this instruction (replace with NOPs)…"), this, [this, at, i] {
            const auto answer = QMessageBox::question(
                this, tr("Disable instruction"),
                tr("Replace %1 at %2 with %3 NOPs?\n\nThe game stops doing whatever this instruction does (for "
                   "example, draining a value) until you restore it or restart the game. It can also make the game "
                   "misbehave or crash.")
                    .arg(QString::fromStdString(i.text), where(at))
                    .arg(i.length));
            if (answer != QMessageBox::Yes) return;
            QString error;
            if (!disableInstruction(at, &error)) QMessageBox::warning(this, tr("Disable instruction"), error);
        });
    }
    menu.addAction(tr("Assemble here (replace this instruction)…"), this, [this, at, i] {
        bool ok = false;
        const QString code = QInputDialog::getMultiLineText(
            this, tr("Assemble"),
            tr("New code at %1 (one instruction per line; numbers are hex unless #decimal).\nIt replaces %2 and is "
               "padded with NOPs; if it's longer, it also replaces the instructions after it.")
                .arg(where(at), QString::fromStdString(i.text)),
            QString::fromStdString(i.text), &ok);
        if (!ok) return;
        QString error;
        if (!assembleAt(at, code, &error)) QMessageBox::warning(this, tr("Assemble"), error);
    });
    menu.addAction(tr("Decompile this function"), this, [this, at] { emit decompileRequested(at); });
    menu.addSeparator();
    menu.addAction(tr("Create a code injection script here"), this, [this, at] { emit injectionRequested(at, false); });
    menu.addAction(tr("Create an AOB injection script here (survives updates)"), this, [this, at] { emit injectionRequested(at, true); });
    menu.addSeparator();
    menu.addAction(tr("Watch when this instruction runs (count + registers)…"), this,
                   [this, at] { emit watchRequested(at, 1, mmod::WatchKind::Executes); });
    menu.addAction(tr("Pause the game here (step through the code)…"), this, [this, at] { emit debugRequested(at); });
    if (i.target) menu.addAction(tr("Follow the jump/call"), this, [this, i] { showCode(*i.target); });
    menu.addAction(tr("Show in hex view"), this, [this, at] { showMemory(at); });
    menu.addSeparator();
    menu.addAction(tr("Copy address"), this, [this, at] { QApplication::clipboard()->setText(where(at)); });
    menu.addAction(tr("Copy instruction"), this, [i] { QApplication::clipboard()->setText(QString::fromStdString(i.text)); });
    menu.exec(codeTable_->viewport()->mapToGlobal(position));
}

}  // namespace mmod::app
