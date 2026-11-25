#pragma once

#include <QList>
#include <QMainWindow>
#include <QString>

#include <cstdint>
#include <optional>

#include <mmod/core/process.hpp>
#include <mmod/core/value.hpp>

class QAction;
class QCheckBox;
class QDockWidget;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QSortFilterProxyModel;
class QStandardItemModel;
class QTabWidget;
class QTableView;
class QTimer;

namespace mmod::app {

class AddressListPanel;
class AssistantPanel;
class PointerScanDialog;
class ScanPanel;
class UnrealPanel;

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);

    // Adds a timestamped line to the Log panel.
    void log(const QString& message);

    // Project files (*.mmod). These don't ask questions; the menu actions wrap them with
    // file dialogs and "save changes?" prompts.
    void newProject();
    bool openProject(const QString& path, QString* error = nullptr);
    bool saveProject(const QString& path, QString* error = nullptr);
    QString projectPath() const { return projectPath_; }

    // Opens the pointer scanner, optionally aimed at an address.
    PointerScanDialog* showPointerScanner(quint64 target = 0, mmod::ValueType type = mmod::ValueType::Int32,
                                          int length = 4);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildActions();
    void buildDocks();
    void buildMenus();
    void buildToolbar();

    // Menu actions.
    void newProjectAction();
    void openProjectAction();
    bool saveProjectAction();
    bool saveProjectAsAction();
    bool maybeSave();  // false = the user cancelled
    void addRecentProject(const QString& path);
    void updateRecentMenu();

    void refreshProcesses();
    void attachSelected();
    void attachTo(std::uint32_t pid);
    void detach();
    void refreshModules();
    void updateOverview();
    void updateTitle();
    void checkProcessAlive();
    std::optional<std::uint32_t> selectedPid() const;

    std::optional<mmod::Process> process_;
    QString projectPath_;
    QString lastProcessName_;  // saved in the project so it can suggest what to attach to
    int aliveTicks_ = 0;

    QTabWidget* tabs_ = nullptr;     // Processes | Scanner | Unreal | Assistant
    bool autoShowUnreal_ = false;    // switch to Unreal once it's recognised after attaching
    ScanPanel* scanPanel_ = nullptr;
    AddressListPanel* addressPanel_ = nullptr;
    UnrealPanel* unrealPanel_ = nullptr;
    AssistantPanel* assistantPanel_ = nullptr;
    PointerScanDialog* pointerDialog_ = nullptr;  // created on first use

    QStandardItemModel* processModel_ = nullptr;
    QSortFilterProxyModel* processProxy_ = nullptr;
    QTableView* processView_ = nullptr;
    QCheckBox* hideSystemCheck_ = nullptr;

    QStandardItemModel* moduleModel_ = nullptr;
    QSortFilterProxyModel* moduleProxy_ = nullptr;
    QTableView* moduleView_ = nullptr;

    QPlainTextEdit* log_ = nullptr;
    QLineEdit* search_ = nullptr;

    QLabel* overviewName_ = nullptr;
    QLabel* overviewPid_ = nullptr;
    QLabel* overviewPath_ = nullptr;
    QLabel* overviewModules_ = nullptr;
    QLabel* overviewMemory_ = nullptr;
    QLabel* statusLabel_ = nullptr;

    QAction* attachAction_ = nullptr;
    QAction* detachAction_ = nullptr;
    QAction* refreshAction_ = nullptr;
    QMenu* recentMenu_ = nullptr;

    QList<QDockWidget*> docks_;
    QTimer* aliveTimer_ = nullptr;
    QByteArray defaultState_;
};

}  // namespace mmod::app
