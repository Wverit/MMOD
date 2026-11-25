#include "main_window.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDockWidget>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTableView>
#include <QTableWidget>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

#include <system_error>

#include "format.hpp"
#include "scan_panel.hpp"

namespace mmod::app {
namespace {

// Each cell stores a sort key (number or lower-case text) under this role, so columns like
// PID, address and size sort numerically while the cell shows formatted text.
constexpr int kSortRole = Qt::UserRole + 1;
constexpr int kPidRole = Qt::UserRole + 2;

QStandardItem* cell(const QString& text, const QVariant& sortKey) {
    auto* item = new QStandardItem(text);
    item->setData(sortKey, kSortRole);
    item->setEditable(false);
    return item;
}

QSortFilterProxyModel* makeProxy(QStandardItemModel* source, QObject* parent) {
    auto* proxy = new QSortFilterProxyModel(parent);
    proxy->setSourceModel(source);
    proxy->setSortRole(kSortRole);
    proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxy->setFilterKeyColumn(-1);  // search every column
    return proxy;
}

QTableView* makeTable(QAbstractItemModel* model, QWidget* parent) {
    auto* view = new QTableView(parent);
    view->setModel(model);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setSortingEnabled(true);
    view->setAlternatingRowColors(true);
    view->setWordWrap(false);
    view->verticalHeader()->hide();
    view->verticalHeader()->setDefaultSectionSize(22);
    view->horizontalHeader()->setStretchLastSection(true);
    view->horizontalHeader()->setHighlightSections(false);
    return view;
}

QLabel* valueLabel(const QString& objectName) {
    auto* label = new QLabel(QStringLiteral("—"));
    label->setObjectName(objectName);  // object names let the GUI tests find widgets
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    resize(1440, 900);
    setDockOptions(AnimatedDocks | AllowTabbedDocks | AllowNestedDocks);

    buildActions();

    scanPanel_ = new ScanPanel(this);
    scanPanel_->setObjectName(QStringLiteral("scanPanel"));
    connect(scanPanel_, &ScanPanel::logMessage, this, &MainWindow::log);
    setCentralWidget(scanPanel_);

    buildDocks();
    buildMenus();
    buildToolbar();

    statusLabel_ = new QLabel(tr("Not attached"));
    statusLabel_->setObjectName(QStringLiteral("statusLabel"));
    statusBar()->addWidget(statusLabel_, 1);

    aliveTimer_ = new QTimer(this);
    aliveTimer_->setInterval(1000);
    connect(aliveTimer_, &QTimer::timeout, this, &MainWindow::checkProcessAlive);

    defaultState_ = saveState();
    QSettings settings;
    restoreGeometry(settings.value("window/geometry").toByteArray());
    restoreState(settings.value("window/state").toByteArray());
    hideSystemCheck_->setChecked(settings.value("processes/hideSystem", true).toBool());

    updateTitle();
    updateOverview();
    refreshProcesses();
}

void MainWindow::log(const QString& message) {
    log_->appendPlainText(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")) +
                          QStringLiteral("  ") + message);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    scanPanel_->setProcess(nullptr);  // stop a running scan before the process handle goes away
    QSettings settings;
    settings.setValue("window/geometry", saveGeometry());
    settings.setValue("window/state", saveState());
    settings.setValue("processes/hideSystem", hideSystemCheck_->isChecked());
    QMainWindow::closeEvent(event);
}

// ---- UI construction ------------------------------------------------------------------

void MainWindow::buildActions() {
    refreshAction_ = new QAction(tr("&Refresh processes"), this);
    refreshAction_->setShortcut(QKeySequence::Refresh);
    connect(refreshAction_, &QAction::triggered, this, &MainWindow::refreshProcesses);

    attachAction_ = new QAction(tr("&Attach"), this);
    attachAction_->setObjectName(QStringLiteral("attachAction"));
    attachAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
    attachAction_->setToolTip(tr("Attach to the selected process (or double-click it)"));
    attachAction_->setEnabled(false);
    connect(attachAction_, &QAction::triggered, this, &MainWindow::attachSelected);

    detachAction_ = new QAction(tr("&Detach"), this);
    detachAction_->setObjectName(QStringLiteral("detachAction"));
    detachAction_->setEnabled(false);
    connect(detachAction_, &QAction::triggered, this, &MainWindow::detach);
}

void MainWindow::buildDocks() {
    auto makeDock = [this](const QString& title, const QString& name, QWidget* widget,
                           Qt::DockWidgetArea area) {
        auto* dock = new QDockWidget(title, this);
        dock->setObjectName(name);  // needed so saveState()/restoreState() can find it
        dock->setWidget(widget);
        addDockWidget(area, dock);
        docks_.append(dock);
        return dock;
    };

    // Processes (left), with a filter for Windows components and services
    processModel_ = new QStandardItemModel(0, 4, this);
    processModel_->setHorizontalHeaderLabels({tr("Name"), tr("PID"), tr("Arch"), tr("Path")});
    processProxy_ = makeProxy(processModel_, this);
    processView_ = makeTable(processProxy_, this);
    processView_->setObjectName(QStringLiteral("processView"));
    processView_->setColumnWidth(0, 190);
    processView_->setColumnWidth(1, 60);
    processView_->setColumnWidth(2, 55);
    processView_->sortByColumn(0, Qt::AscendingOrder);
    connect(processView_, &QTableView::doubleClicked, this, &MainWindow::attachSelected);
    connect(processView_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { attachAction_->setEnabled(selectedPid().has_value()); });

    hideSystemCheck_ = new QCheckBox(tr("Hide Windows components and services"));
    hideSystemCheck_->setObjectName(QStringLiteral("hideSystemCheck"));
    hideSystemCheck_->setChecked(true);
    connect(hideSystemCheck_, &QCheckBox::toggled, this, &MainWindow::refreshProcesses);

    auto* processesWidget = new QWidget(this);
    auto* processesLayout = new QVBoxLayout(processesWidget);
    processesLayout->setContentsMargins(0, 0, 0, 0);
    processesLayout->setSpacing(4);
    processesLayout->addWidget(hideSystemCheck_);
    processesLayout->addWidget(processView_, 1);
    auto* processesDock = makeDock(tr("Processes"), QStringLiteral("processesDock"),
                                   processesWidget, Qt::LeftDockWidgetArea);

    // Address list (filled in milestone 3)
    auto* addresses = new QTableWidget(0, 4, this);
    addresses->setHorizontalHeaderLabels({tr("Description"), tr("Address"), tr("Type"), tr("Value")});
    addresses->horizontalHeader()->setStretchLastSection(true);
    addresses->verticalHeader()->hide();
    addresses->setToolTip(tr("Saved addresses appear here (coming in milestone 3)."));
    auto* addressDock = makeDock(tr("Address List"), QStringLiteral("addressListDock"), addresses,
                                 Qt::BottomDockWidgetArea);

    // Summary of the attached process
    auto* overview = new QWidget(this);
    auto* form = new QFormLayout(overview);
    overviewName_ = valueLabel(QStringLiteral("overviewName"));
    overviewPid_ = valueLabel(QStringLiteral("overviewPid"));
    overviewPath_ = valueLabel(QStringLiteral("overviewPath"));
    overviewModules_ = valueLabel(QStringLiteral("overviewModules"));
    overviewMemory_ = valueLabel(QStringLiteral("overviewMemory"));
    form->addRow(tr("Name:"), overviewName_);
    form->addRow(tr("PID:"), overviewPid_);
    form->addRow(tr("Path:"), overviewPath_);
    form->addRow(tr("Modules:"), overviewModules_);
    form->addRow(tr("Memory:"), overviewMemory_);
    auto* processDock = makeDock(tr("Process"), QStringLiteral("processDock"), overview,
                                 Qt::BottomDockWidgetArea);

    // Modules of the attached process
    moduleModel_ = new QStandardItemModel(0, 4, this);
    moduleModel_->setHorizontalHeaderLabels({tr("Name"), tr("Base"), tr("Size"), tr("Path")});
    moduleProxy_ = makeProxy(moduleModel_, this);
    moduleView_ = makeTable(moduleProxy_, this);
    moduleView_->setObjectName(QStringLiteral("moduleView"));
    moduleView_->setColumnWidth(0, 200);
    moduleView_->setColumnWidth(1, 150);
    moduleView_->setColumnWidth(2, 80);
    moduleView_->sortByColumn(0, Qt::AscendingOrder);  // Qt's default indicator is descending
    auto* modulesDock = makeDock(tr("Modules"), QStringLiteral("modulesDock"), moduleView_,
                                 Qt::BottomDockWidgetArea);

    // Log
    log_ = new QPlainTextEdit(this);
    log_->setObjectName(QStringLiteral("logView"));
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(5000);
    auto* logDock = makeDock(tr("Log"), QStringLiteral("logDock"), log_, Qt::BottomDockWidgetArea);

    tabifyDockWidget(addressDock, processDock);
    tabifyDockWidget(processDock, modulesDock);
    tabifyDockWidget(modulesDock, logDock);
    logDock->raise();

    resizeDocks({processesDock}, {400}, Qt::Horizontal);
    resizeDocks({logDock}, {230}, Qt::Vertical);
}

void MainWindow::buildMenus() {
    auto* file = menuBar()->addMenu(tr("&File"));
    file->addAction(refreshAction_);
    file->addAction(attachAction_);
    file->addAction(detachAction_);
    file->addSeparator();
    auto* quit = file->addAction(tr("E&xit"), this, &QWidget::close);
    quit->setShortcut(QKeySequence::Quit);

    auto* view = menuBar()->addMenu(tr("&View"));
    for (auto* dock : docks_) view->addAction(dock->toggleViewAction());
    view->addSeparator();
    view->addAction(tr("&Reset layout"), this, [this] { restoreState(defaultState_); });

    auto* help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&About MMOD"), this, [this] {
        QMessageBox::about(this, tr("About MMOD"),
                           tr("<b>MMOD %1</b><br>Game modding and runtime-analysis tool "
                              "for single-player and offline games.")
                               .arg(QApplication::applicationVersion()));
    });
}

void MainWindow::buildToolbar() {
    auto* toolbar = addToolBar(tr("Main"));
    toolbar->setObjectName(QStringLiteral("mainToolbar"));
    toolbar->setMovable(false);
    toolbar->addAction(refreshAction_);
    toolbar->addAction(attachAction_);
    toolbar->addAction(detachAction_);
    toolbar->addSeparator();

    search_ = new QLineEdit(toolbar);
    search_->setObjectName(QStringLiteral("searchBox"));
    search_->setPlaceholderText(tr("Search processes and modules (Ctrl+F)"));
    search_->setClearButtonEnabled(true);
    search_->setMaximumWidth(420);
    toolbar->addWidget(search_);
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) {
        processProxy_->setFilterFixedString(text);
        moduleProxy_->setFilterFixedString(text);
    });

    auto* focusSearch = new QAction(this);
    focusSearch->setShortcut(QKeySequence::Find);
    connect(focusSearch, &QAction::triggered, this, [this] {
        search_->setFocus();
        search_->selectAll();
    });
    addAction(focusSearch);
}

// ---- Behaviour ------------------------------------------------------------------------

void MainWindow::refreshProcesses() {
    const auto keep = selectedPid();

    std::vector<mmod::ProcessInfo> processes;
    try {
        processes = mmod::list_processes();
    } catch (const std::system_error& e) {
        log(tr("Could not list processes: %1").arg(QString::fromLocal8Bit(e.what())));
        return;
    }

    const bool hideSystem = hideSystemCheck_->isChecked();
    processModel_->setRowCount(0);
    QFileIconProvider iconProvider;
    QHash<QString, QIcon> icons;
    for (const auto& p : processes) {
        if (hideSystem && p.is_system) continue;
        const QString name = QString::fromStdWString(p.name);
        const QString path = QString::fromStdWString(p.path);

        auto* nameCell = cell(name, name.toLower());
        nameCell->setData(p.pid, kPidRole);
        if (!path.isEmpty()) {
            auto icon = icons.find(path);
            if (icon == icons.end()) icon = icons.insert(path, iconProvider.icon(QFileInfo(path)));
            nameCell->setIcon(*icon);
        }
        processModel_->appendRow({
            nameCell,
            cell(QString::number(p.pid), p.pid),
            cell(p.is64bit ? QStringLiteral("x64") : QStringLiteral("x86"), p.is64bit),
            cell(path, path.toLower()),
        });
    }

    if (keep) {
        for (int row = 0; row < processProxy_->rowCount(); ++row) {
            if (processProxy_->index(row, 0).data(kPidRole).toUInt() == *keep) {
                processView_->selectRow(row);
                break;
            }
        }
    }
    log(hideSystem ? tr("Found %1 processes (%2 shown; Windows components and services hidden).")
                         .arg(processes.size())
                         .arg(processModel_->rowCount())
                   : tr("Found %1 processes.").arg(processes.size()));
}

std::optional<std::uint32_t> MainWindow::selectedPid() const {
    const auto rows = processView_->selectionModel()->selectedRows(0);
    if (rows.isEmpty()) return std::nullopt;
    return rows.first().data(kPidRole).toUInt();
}

void MainWindow::attachSelected() {
    if (const auto pid = selectedPid()) attachTo(*pid);
}

void MainWindow::attachTo(std::uint32_t pid) {
    if (process_ && process_->pid() == pid) {
        log(tr("Already attached to PID %1.").arg(pid));
        return;
    }

    mmod::Process opened;
    try {
        opened = mmod::Process::open(pid);
    } catch (const std::system_error& e) {
        const QString reason = QString::fromLocal8Bit(e.what());
        log(tr("Could not attach to PID %1: %2").arg(pid).arg(reason));
        QMessageBox::warning(
            this, tr("Could not attach"),
            tr("MMOD could not open process %1.\n\n%2\n\n"
               "Some processes (system services, or games started as administrator) can only "
               "be opened when MMOD runs as administrator.")
                .arg(pid)
                .arg(reason));
        return;
    }

    detach();
    process_.emplace(std::move(opened));
    scanPanel_->setProcess(&*process_);
    refreshModules();
    updateOverview();
    updateTitle();
    detachAction_->setEnabled(true);
    aliveTimer_->start();

    const QString name = QString::fromStdWString(process_->name());
    statusLabel_->setText(tr("Attached: %1 (PID %2)").arg(name).arg(pid));
    log(tr("Attached to %1 (PID %2), %3 modules loaded.")
            .arg(name)
            .arg(pid)
            .arg(moduleModel_->rowCount()));
}

void MainWindow::detach() {
    if (!process_) return;
    log(tr("Detached from %1 (PID %2).")
            .arg(QString::fromStdWString(process_->name()))
            .arg(process_->pid()));
    scanPanel_->setProcess(nullptr);  // must stop using the handle before it closes
    process_.reset();
    aliveTimer_->stop();
    moduleModel_->setRowCount(0);
    detachAction_->setEnabled(false);
    statusLabel_->setText(tr("Not attached"));
    updateOverview();
    updateTitle();
}

void MainWindow::refreshModules() {
    moduleModel_->setRowCount(0);
    if (!process_) return;
    for (const auto& m : process_->modules()) {
        const QString name = QString::fromStdWString(m.name);
        const QString path = QString::fromStdWString(m.path);
        moduleModel_->appendRow({
            cell(name, name.toLower()),
            cell(formatAddress(m.base), static_cast<qulonglong>(m.base)),
            cell(formatSize(m.size), static_cast<qulonglong>(m.size)),
            cell(path, path.toLower()),
        });
    }
}

void MainWindow::updateOverview() {
    if (!process_) {
        for (auto* label : {overviewName_, overviewPid_, overviewPath_, overviewModules_,
                            overviewMemory_}) {
            label->setText(QStringLiteral("—"));
        }
        return;
    }

    overviewName_->setText(QString::fromStdWString(process_->name()));
    overviewPid_->setText(QString::number(process_->pid()));
    overviewPath_->setText(QString::fromStdWString(process_->path()));
    overviewModules_->setText(QString::number(moduleModel_->rowCount()));

    quint64 committed = 0;
    quint64 writable = 0;
    const auto regions = process_->regions();
    for (const auto& r : regions) {
        committed += r.size;
        if (r.writable()) writable += r.size;
    }
    overviewMemory_->setText(tr("%1 committed in %2 regions (%3 writable)")
                                 .arg(formatSize(committed))
                                 .arg(regions.size())
                                 .arg(formatSize(writable)));
}

void MainWindow::updateTitle() {
    if (process_) {
        setWindowTitle(QStringLiteral("MMOD — %1 (PID %2)")
                           .arg(QString::fromStdWString(process_->name()))
                           .arg(process_->pid()));
    } else {
        setWindowTitle(QStringLiteral("MMOD"));
    }
}

void MainWindow::checkProcessAlive() {
    if (process_ && !process_->is_running()) {
        log(tr("%1 has exited.").arg(QString::fromStdWString(process_->name())));
        detach();
        refreshProcesses();
    }
}

}  // namespace mmod::app
