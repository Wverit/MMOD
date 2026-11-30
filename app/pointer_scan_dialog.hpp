#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <QList>

#include <memory>
#include <optional>

#include <mmod/core/pointer.hpp>

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QCheckBox;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace mmod::app {

// The pointer scanner window. Results survive detaching and re-attaching, so you can restart
// the game, find the value again, and rescan to keep only the paths that still work.
class PointerScanDialog final : public QDialog {
    Q_OBJECT

public:
    explicit PointerScanDialog(QWidget* parent = nullptr);
    ~PointerScanDialog() override;

    void setProcess(mmod::Process* process);
    void setTarget(quint64 address, mmod::ValueType type, int length);
    bool isScanning() const { return scanning_; }

    // Results to and from a .mmodptr file, for rescanning in a later session.
    bool saveResults(const QString& path, QString* error = nullptr);
    bool loadResults(const QString& path, QString* error = nullptr);
    std::size_t resultCount() const { return scanner_ ? scanner_->results().size() : kept_.size(); }
    static constexpr int kMaxShown = 5000;
    // Whether added chains should also be found by the game's code (survive game updates).
    bool surviveUpdates() const;

signals:
    void addPaths(const QList<mmod::PointerPath>& paths, mmod::ValueType type, int length);
    void logMessage(const QString& message);

private:
    struct Outcome {
        mmod::PointerScanStats stats;
        QString error;
    };

    void start(bool rescan);
    void finish();
    void cancelRunning();
    void fillResults();
    void updateControls();
    std::optional<quint64> target() const;

    mmod::Process* process_ = nullptr;
    std::unique_ptr<mmod::PointerScanner> scanner_;
    std::vector<mmod::PointerPath> kept_;  // results carried across processes
    mmod::ScanProgress progress_;
    QFutureWatcher<Outcome>* watcher_ = nullptr;
    bool scanning_ = false;
    bool ignoreFinish_ = false;
    bool lastWasRescan_ = false;

    QLineEdit* targetEdit_ = nullptr;
    QSpinBox* depthSpin_ = nullptr;
    QSpinBox* offsetSpin_ = nullptr;
    QComboBox* typeCombo_ = nullptr;
    QPushButton* scanButton_ = nullptr;
    QPushButton* rescanButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QPushButton* addButton_ = nullptr;
    QCheckBox* surviveCheck_ = nullptr;
    QPushButton* saveButton_ = nullptr;
    QPushButton* loadButton_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QTableWidget* results_ = nullptr;
    QTimer* progressTimer_ = nullptr;
    int length_ = 4;
};

}  // namespace mmod::app
