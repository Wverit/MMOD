#include "main_window.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

#include <system_error>

#include "address_list.hpp"
#include "assistant_panel.hpp"
#include "format.hpp"
#include "pointer_scan_dialog.hpp"
#include "scan_panel.hpp"
#include "theme.hpp"
#include "unreal_panel.hpp"

namespace mmod::app {
namespace {

// Each cell stores a sort key (number or lower-case text) under this role, so columns like
// PID, address and size sort numerically while the cell shows formatted text.
constexpr int kSortRole = Qt::UserRole + 1;
constexpr int kPidRole = Qt::UserRole + 2;
constexpr int kMaxRecent = 8;
constexpr int kLayoutVersion = 2;  // bump when the docks change, so old saved layouts are dropped
constexpr auto kProjectFilter = "MMOD projects (*.mmod);;All files (*)";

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
    resize(1600, 950);
    setDockOptions(AnimatedDocks | AllowTabbedDocks | AllowNestedDocks);

    buildActions();

    // The main work areas are full-width tabs; Processes and Unreal are added in buildDocks().
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("mainTabs"));
    tabs_->setDocumentMode(true);
    scanPanel_ = new ScanPanel(this);
    scanPanel_->setObjectName(QStringLiteral("scanPanel"));
    connect(scanPanel_, &ScanPanel::logMessage, this, &MainWindow::log);
    tabs_->addTab(scanPanel_, tr("Scanner"));
    setCentralWidget(tabs_);
    // Picking a tab yourself cancels the automatic switch to Unreal after attaching.
    connect(tabs_->tabBar(), &QTabBar::tabBarClicked, this, [this] { autoShowUnreal_ = false; });

    buildDocks();
    buildMenus();
    buildToolbar();

    connect(scanPanel_, &ScanPanel::addToAddressList, addressPanel_, &AddressListPanel::addFromScan);
    connect(addressPanel_, &AddressListPanel::logMessage, this, &MainWindow::log);
    connect(addressPanel_, &AddressListPanel::pointerScanRequested, this,
            [this](quint64 address, mmod::ValueType type, int length) { showPointerScanner(address, type, length); });
    connect(unrealPanel_, &UnrealPanel::addPath, addressPanel_, &AddressListPanel::addPath);
    connect(unrealPanel_, &UnrealPanel::logMessage, this, &MainWindow::log);
    connect(assistantPanel_, &AssistantPanel::logMessage, this, &MainWindow::log);
    connect(unrealPanel_, &UnrealPanel::ready, this, [this] {
        assistantPanel_->toolbox()->setReader(unrealPanel_->reader());
        if (autoShowUnreal_ && tabs_->currentWidget() == scanPanel_) tabs_->setCurrentWidget(unrealPanel_);
        autoShowUnreal_ = false;
    });
    connect(addressPanel_->model(), &AddressListModel::modifiedChanged, this, &MainWindow::updateTitle);

    for (int i = 0; i < tabs_->count(); ++i) {
        auto* shortcut = new QAction(this);
        shortcut->setShortcut(QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i)));
        connect(shortcut, &QAction::triggered, this, [this, i] { tabs_->setCurrentIndex(i); });
        addAction(shortcut);
        tabs_->setTabToolTip(i, tr("Ctrl+%1").arg(i + 1));
    }

    statusLabel_ = new QLabel(tr("Not attached"));
    statusLabel_->setObjectName(QStringLiteral("statusLabel"));
    statusBar()->addWidget(statusLabel_, 1);

    aliveTimer_ = new QTimer(this);
    aliveTimer_->setInterval(1000);
    connect(aliveTimer_, &QTimer::timeout, this, &MainWindow::checkProcessAlive);

    defaultState_ = saveState(kLayoutVersion);
    QSettings settings;
    restoreGeometry(settings.value("window/geometry").toByteArray());
    restoreState(settings.value("window/state").toByteArray(), kLayoutVersion);  // older layouts are ignored
    hideSystemCheck_->setChecked(settings.value("processes/hideSystem", true).toBool());

    updateRecentMenu();
    updateTitle();
    updateOverview();
    refreshProcesses();
}

void MainWindow::log(const QString& message) {
    log_->appendPlainText(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")) +
                          QStringLiteral("  ") + message);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!maybeSave()) {
        event->ignore();
        return;
    }
    // Stop background work before the process handle goes away.
    assistantPanel_->assistant()->stop();
    scanPanel_->setProcess(nullptr);
    unrealPanel_->setProcess(nullptr, {});
    if (pointerDialog_) pointerDialog_->setProcess(nullptr);
    QSettings settings;
    settings.setValue("window/geometry", saveGeometry());
    settings.setValue("window/state", saveState(kLayoutVersion));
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
    processesLayout->setContentsMargins(8, 8, 8, 8);
    processesLayout->setSpacing(6);
    auto* processesHint = new QLabel(tr("Double-click a game to attach to it."));
    processesHint->setForegroundRole(QPalette::PlaceholderText);
    auto* processesTop = new QHBoxLayout;
    processesTop->addWidget(hideSystemCheck_);
    processesTop->addStretch();
    processesTop->addWidget(processesHint);
    processesLayout->addLayout(processesTop);
    processesLayout->addWidget(processView_, 1);
    tabs_->insertTab(0, processesWidget, tr("Processes"));
    tabs_->setCurrentIndex(0);

    // Unreal Engine browser
    unrealPanel_ = new UnrealPanel(this);
    unrealPanel_->setObjectName(QStringLiteral("unrealPanel"));
    tabs_->addTab(unrealPanel_, tr("Unreal"));

    // Address list
    addressPanel_ = new AddressListPanel(this);

    // AI assistant
    assistantPanel_ = new AssistantPanel(this);
    assistantPanel_->setObjectName(QStringLiteral("assistantPanel"));
    assistantPanel_->toolbox()->setAddressList(addressPanel_);
    tabs_->addTab(assistantPanel_, tr("Assistant"));
    auto* addressDock = makeDock(tr("Address List"), QStringLiteral("addressListDock"), addressPanel_,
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
    addressDock->raise();

    resizeDocks({addressDock}, {280}, Qt::Vertical);
}

void MainWindow::buildMenus() {
    auto* file = menuBar()->addMenu(tr("&File"));
    file->addAction(tr("&New Project"), QKeySequence::New, this, &MainWindow::newProjectAction);
    file->addAction(tr("&Open Project…"), QKeySequence::Open, this, &MainWindow::openProjectAction);
    recentMenu_ = file->addMenu(tr("Open &Recent"));
    file->addAction(tr("&Save Project"), QKeySequence::Save, this, &MainWindow::saveProjectAction);
    file->addAction(tr("Save Project &As…"), QKeySequence::SaveAs, this, &MainWindow::saveProjectAsAction);
    file->addSeparator();
    file->addAction(refreshAction_);
    file->addAction(attachAction_);
    file->addAction(detachAction_);
    file->addSeparator();
    auto* quit = file->addAction(tr("E&xit"), this, &QWidget::close);
    quit->setShortcut(QKeySequence::Quit);

    auto* tools = menuBar()->addMenu(tr("&Tools"));
    tools->addAction(tr("&Pointer Scanner…"), QKeySequence(Qt::CTRL | Qt::Key_P), this,
                     [this] { showPointerScanner(); });

    auto* view = menuBar()->addMenu(tr("&View"));
    auto* themeMenu = view->addMenu(tr("&Theme"));
    auto* themeGroup = new QActionGroup(this);
    const QString current = QSettings().value("ui/theme", defaultThemeId()).toString();
    for (const auto& theme : themes()) {
        auto* action = themeMenu->addAction(theme.name);
        action->setCheckable(true);
        action->setChecked(theme.id == current);
        themeGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, id = theme.id, name = theme.name] {
            applyTheme(id);
            QSettings().setValue("ui/theme", id);
            log(tr("Theme: %1").arg(name));
        });
    }
    view->addSeparator();
    for (auto* dock : docks_) view->addAction(dock->toggleViewAction());
    view->addSeparator();
    view->addAction(tr("&Reset layout"), this, [this] { restoreState(defaultState_, kLayoutVersion); });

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

PointerScanDialog* MainWindow::showPointerScanner(quint64 target, mmod::ValueType type, int length) {
    if (!pointerDialog_) {
        pointerDialog_ = new PointerScanDialog(this);
        pointerDialog_->setProcess(process_ ? &*process_ : nullptr);
        connect(pointerDialog_, &PointerScanDialog::logMessage, this, &MainWindow::log);
        connect(pointerDialog_, &PointerScanDialog::addPaths, this,
                [this](const QList<mmod::PointerPath>& paths, mmod::ValueType t, int len) {
                    for (const auto& path : paths) addressPanel_->addPath(path, t, len, tr("Pointer"));
                });
    }
    if (target) pointerDialog_->setTarget(target, type, length);
    pointerDialog_->show();
    pointerDialog_->raise();
    pointerDialog_->activateWindow();
    return pointerDialog_;
}

// ---- Projects -------------------------------------------------------------------------

void MainWindow::newProject() {
    addressPanel_->model()->setEntries({});
    addressPanel_->model()->setModified(false);
    projectPath_.clear();
    updateTitle();
}

bool MainWindow::openProject(const QString& path, QString* error) {
    QString problem;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        problem = tr("Can't open %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
    } else {
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
        const QJsonObject root = doc.object();
        if (doc.isNull() || root.value(QStringLiteral("format")).toString() != QLatin1String("mmod-project")) {
            problem = tr("%1 isn't an MMOD project file.").arg(QFileInfo(path).fileName());
        } else if (root.value(QStringLiteral("version")).toInt() > 1) {
            problem = tr("%1 was saved by a newer version of MMOD.").arg(QFileInfo(path).fileName());
        } else if (!addressPanel_->model()->fromJson(root.value(QStringLiteral("entries")).toArray(), &problem)) {
            problem = tr("%1: %2").arg(QFileInfo(path).fileName(), problem);
        } else {
            lastProcessName_ = root.value(QStringLiteral("process")).toString();
        }
    }
    if (!problem.isEmpty()) {
        log(problem);
        if (error) *error = problem;
        return false;
    }

    projectPath_ = QFileInfo(path).absoluteFilePath();
    addressPanel_->model()->setModified(false);
    addRecentProject(projectPath_);
    updateTitle();
    log(tr("Opened %1 (%n address(es)).", nullptr, addressPanel_->model()->rowCount())
            .arg(QDir::toNativeSeparators(projectPath_)));
    if (!process_ && !lastProcessName_.isEmpty()) {
        log(tr("This project is for %1. Attach to it to see the values.").arg(lastProcessName_));
    }
    return true;
}

bool MainWindow::saveProject(const QString& path, QString* error) {
    if (process_) lastProcessName_ = QString::fromStdWString(process_->name());
    QJsonObject root;
    root[QStringLiteral("format")] = QStringLiteral("mmod-project");
    root[QStringLiteral("version")] = 1;
    root[QStringLiteral("process")] = lastProcessName_;
    root[QStringLiteral("entries")] = addressPanel_->model()->toJson();

    QSaveFile file(path);  // writes to a temporary file, then replaces: no half-written projects
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0 || !file.commit()) {
        const QString problem =
            tr("Can't save %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
        log(problem);
        if (error) *error = problem;
        return false;
    }
    projectPath_ = QFileInfo(path).absoluteFilePath();
    addressPanel_->model()->setModified(false);
    addRecentProject(projectPath_);
    updateTitle();
    log(tr("Saved %1.").arg(QDir::toNativeSeparators(projectPath_)));
    return true;
}

void MainWindow::newProjectAction() {
    if (maybeSave()) newProject();
}

void MainWindow::openProjectAction() {
    if (!maybeSave()) return;
    const QString start = projectPath_.isEmpty()
                              ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                              : QFileInfo(projectPath_).absolutePath();
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Project"), start, tr(kProjectFilter));
    if (path.isEmpty()) return;
    QString error;
    if (!openProject(path, &error)) QMessageBox::warning(this, tr("Open Project"), error);
}

bool MainWindow::saveProjectAction() {
    if (projectPath_.isEmpty()) return saveProjectAsAction();
    QString error;
    if (saveProject(projectPath_, &error)) return true;
    QMessageBox::warning(this, tr("Save Project"), error);
    return false;
}

bool MainWindow::saveProjectAsAction() {
    QString suggested = projectPath_;
    if (suggested.isEmpty()) {
        QString name = lastProcessName_;
        if (process_) name = QString::fromStdWString(process_->name());
        name = QFileInfo(name).completeBaseName();
        if (name.isEmpty()) name = QStringLiteral("project");
        suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                        .filePath(name + QStringLiteral(".mmod"));
    }
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Project As"), suggested, tr(kProjectFilter));
    if (path.isEmpty()) return false;
    QString error;
    if (saveProject(path, &error)) return true;
    QMessageBox::warning(this, tr("Save Project"), error);
    return false;
}

bool MainWindow::maybeSave() {
    if (!addressPanel_->model()->isModified()) return true;
    const auto answer = QMessageBox::question(
        this, tr("Unsaved changes"), tr("Save the changes to the address list first?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Cancel) return false;
    if (answer == QMessageBox::Save) return saveProjectAction();
    return true;
}

void MainWindow::addRecentProject(const QString& path) {
    QSettings settings;
    QStringList recent = settings.value("projects/recent").toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > kMaxRecent) recent.removeLast();
    settings.setValue("projects/recent", recent);
    updateRecentMenu();
}

void MainWindow::updateRecentMenu() {
    recentMenu_->clear();
    const QStringList recent = QSettings().value("projects/recent").toStringList();
    for (const QString& path : recent) {
        recentMenu_->addAction(QDir::toNativeSeparators(path), this, [this, path] {
            if (!maybeSave()) return;
            QString error;
            if (!openProject(path, &error)) QMessageBox::warning(this, tr("Open Project"), error);
        });
    }
    recentMenu_->setEnabled(!recent.isEmpty());
}

// ---- Processes ------------------------------------------------------------------------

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

    processView_->resizeColumnsToContents();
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
    lastProcessName_ = QString::fromStdWString(process_->name());
    scanPanel_->setProcess(&*process_);
    refreshModules();
    unrealPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    assistantPanel_->toolbox()->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    // Go to the scanner; if this turns out to be an Unreal game, the Unreal tab follows.
    tabs_->setCurrentWidget(scanPanel_);
    autoShowUnreal_ = true;
    if (pointerDialog_) pointerDialog_->setProcess(&*process_);
    updateOverview();
    updateTitle();
    detachAction_->setEnabled(true);
    aliveTicks_ = 0;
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
    // Everything that uses the handle must let go of it before it closes.
    scanPanel_->setProcess(nullptr);
    addressPanel_->setProcess(nullptr, {});
    unrealPanel_->setProcess(nullptr, {});
    assistantPanel_->assistant()->stop();  // a tool may be using the process
    assistantPanel_->toolbox()->setProcess(nullptr, {});
    if (pointerDialog_) pointerDialog_->setProcess(nullptr);  // keeps its results for a rescan
    process_.reset();
    aliveTimer_->stop();
    moduleModel_->setRowCount(0);
    detachAction_->setEnabled(false);
    statusLabel_->setText(tr("Not attached"));
    updateOverview();
    updateTitle();
}

void MainWindow::refreshModules() {
    const int previousCount = moduleModel_->rowCount();
    moduleModel_->setRowCount(0);
    if (!process_) return;
    const mmod::ModuleMap map(process_->modules());
    for (const auto& m : map.modules()) {
        const QString name = QString::fromStdWString(m.name);
        const QString path = QString::fromStdWString(m.path);
        moduleModel_->appendRow({
            cell(name, name.toLower()),
            cell(formatAddress(m.base), static_cast<qulonglong>(m.base)),
            cell(formatSize(m.size), static_cast<qulonglong>(m.size)),
            cell(path, path.toLower()),
        });
    }
    // Fit the columns when the list changes (not on every periodic refresh, which would undo
    // a column the user resized).
    if (moduleModel_->rowCount() != previousCount) moduleView_->resizeColumnsToContents();
    scanPanel_->setModules(map);
    addressPanel_->setProcess(&*process_, map);
    unrealPanel_->setModules(map);
    assistantPanel_->toolbox()->setModules(map);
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
    QString title = QStringLiteral("MMOD");
    if (process_) {
        title += QStringLiteral(" — %1 (PID %2)")
                     .arg(QString::fromStdWString(process_->name()))
                     .arg(process_->pid());
    }
    if (!projectPath_.isEmpty() || addressPanel_->model()->isModified()) {
        const QString name = projectPath_.isEmpty() ? tr("Untitled") : QFileInfo(projectPath_).fileName();
        title += QStringLiteral(" — ") + name;
        if (addressPanel_->model()->isModified()) title += QLatin1Char('*');
    }
    setWindowTitle(title);
}

void MainWindow::checkProcessAlive() {
    if (!process_) return;
    if (!process_->is_running()) {
        log(tr("%1 has exited.").arg(QString::fromStdWString(process_->name())));
        detach();
        refreshProcesses();
        return;
    }
    // Games load DLLs as they go; pick up new modules every few seconds.
    if (++aliveTicks_ % 5 == 0) {
        const auto count = moduleModel_->rowCount();
        refreshModules();
        if (moduleModel_->rowCount() != count) updateOverview();
    }
}

}  // namespace mmod::app
