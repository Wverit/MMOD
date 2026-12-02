#pragma once

#include <QFutureWatcher>
#include <QString>
#include <QList>
#include <QPair>
#include <QWidget>

#include <functional>
#include <memory>

#include <mmod/core/debugger.hpp>
#include <mmod/core/scanner.hpp>

class QCheckBox;
class QComboBox;
class QSpinBox;
class QFormLayout;
class QDialog;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QTimer;

namespace mmod::app {

// The memory scanner: scan controls on the right, results on the left.
class ScanPanel final : public QWidget {
    Q_OBJECT

public:
    static constexpr int kGroupScan = -1;  // "Group of values" in the scan type list
    static constexpr int kAllTypes = -2;   // "All number types" in the value type list
    explicit ScanPanel(QWidget* parent = nullptr);
    ~ScanPanel() override;

    // The process to scan, or nullptr when detached. Cancels a running scan and clears results.
    void setProcess(mmod::Process* process);

    // Modules of the attached process, so results inside a module show as Module.exe+offset.
    void setModules(const mmod::ModuleMap& modules);

    bool isScanning() const { return scanning_; }

    // The scanner, shared with agents working in this window: their scans show up here.
    std::shared_ptr<mmod::Scanner> sharedScanner() const { return scanner_; }
    // Someone else (an agent) is scanning with the shared scanner, or just finished.
    void externalScanStarted(const QString& who);
    void externalScanFinished(const QString& who, const QString& summary);
    // Why a scan by someone else can't start now ("" if it can).
    QString busyReason() const;

    // Most rows the results table shows; the count label gives the full total.
    static constexpr int kMaxShown = 2000;

    // Find a value…: a guide through the scans for one value (health, ammo, money): the number
    // typed each time it changes, or (for a bar) whether it went up or down, until a few are left.
    // In Unreal games it first looks for the player's fields named like it (see setNamedFields).
    QDialog* openGuide();
    // Where the guide finds fields by name (path and value as text; empty: none) and adds one.
    void setNamedFields(std::function<QList<QPair<QString, QString>>(const QString& word)> find,
                        std::function<bool(const QString& path, QString* error)> add) {
        findNamed_ = std::move(find);
        addNamed_ = std::move(add);
    }
    std::uint64_t resultCount() const;  // what the scans have found so far

signals:
    void logMessage(const QString& message);
    // The user chose results to keep (double-click, button or context menu).
    void addToAddressList(const QList<quint64>& addresses, mmod::ValueType type, int length);
    // Right-click "Browse memory" and "Find out what writes/accesses this address".
    void browseMemoryRequested(quint64 address);
    void watchRequested(quint64 address, int size, mmod::WatchKind kind);

private:
    void addSelectedToList();
    void showContextMenu(const QPoint& position);
    struct Outcome {
        mmod::ScanStats stats;
        QString error;
    };

    void firstOrNewScan();
    void startScan(bool first);
    void finishScan();
    void cancelRunningScan();
    void updateControls();
    void updateScanTypes();
    void fillResults();
    void refreshValues();
    void editValue(int row);
    mmod::ValueType valueType() const;
    mmod::ScanType scanType() const;
    bool groupScan() const;
    // "All number types": one scanner per type (2, 4 and 8-byte whole numbers, float, double),
    // scanned and narrowed together; their results share the table.
    struct Lane {
        mmod::ValueType type;
        std::shared_ptr<mmod::Scanner> scanner;
    };
    QList<Lane> lanes_;
    std::function<QList<QPair<QString, QString>>(const QString&)> findNamed_;
    std::function<bool(const QString&, QString*)> addNamed_;
    bool allTypes() const { return !lanes_.isEmpty(); }
    bool hasResults() const;
    mmod::ValueType rowType(int row) const;  // "Group of values" is chosen (a first scan)

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::Scanner> scanner_;
    bool externalBusy_ = false;
    mmod::ScanProgress progress_;
    QFutureWatcher<Outcome>* watcher_ = nullptr;
    bool scanning_ = false;
    bool ignoreFinish_ = false;  // the finished signal of a scan cancelled by setProcess()

    QLabel* hintLabel_ = nullptr;
    QLabel* countLabel_ = nullptr;
    QTableWidget* results_ = nullptr;
    QPushButton* addButton_ = nullptr;
    QPushButton* firstButton_ = nullptr;
    QPushButton* nextButton_ = nullptr;
    QFormLayout* form_ = nullptr;
    QLineEdit* valueEdit_ = nullptr;
    QLineEdit* value2Edit_ = nullptr;
    QComboBox* scanTypeCombo_ = nullptr;
    QComboBox* valueTypeCombo_ = nullptr;
    QSpinBox* groupWithin_ = nullptr;
    QCheckBox* alignedCheck_ = nullptr;
    QCheckBox* writableCheck_ = nullptr;
    QCheckBox* mappedCheck_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QLabel* statsLabel_ = nullptr;
    QTimer* progressTimer_ = nullptr;
    QTimer* refreshTimer_ = nullptr;
};

}  // namespace mmod::app
