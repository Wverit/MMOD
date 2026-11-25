#pragma once

#include <QDialog>

#include <memory>
#include <optional>
#include <vector>

#include <mmod/core/debugger.hpp>
#include <mmod/core/unreal.hpp>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTimer;

namespace mmod::app {

// "Find out what writes / accesses this address": a non-modal window listing the instructions
// that touched the address (refreshed live), with the registers of the selected one. The watch
// runs until Stop is pressed or the window closes.
class AccessWatchDialog final : public QDialog {
    Q_OBJECT

public:
    // With an Unreal `reader`, each hit also records the Blueprint function that was running.
    AccessWatchDialog(std::uint32_t pid, const mmod::ModuleMap& modules, mmod::Address address, int size,
                      mmod::WatchKind kind, std::shared_ptr<mmod::unreal::Reader> reader = nullptr,
                      QWidget* parent = nullptr);
    ~AccessWatchDialog() override;

    bool started() const { return watcher_ != nullptr; }
    QString startError() const { return error_; }
    void stop();
    std::vector<mmod::AccessHit> hits() const;

signals:
    void showCodeRequested(mmod::Address instruction);
    void disableRequested(mmod::Address instruction);
    void logMessage(const QString& message);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void refresh();
    void showRegisters();
    QString where(mmod::Address address) const;
    std::optional<mmod::Address> selectedInstruction() const;

    mmod::ModuleMap modules_;
    mmod::Address address_ = 0;
    mmod::WatchKind kind_ = mmod::WatchKind::Writes;
    std::unique_ptr<mmod::AccessWatcher> watcher_;
    std::vector<mmod::AccessHit> hits_;
    QString error_;

    QLabel* status_ = nullptr;
    QTableWidget* table_ = nullptr;
    QPlainTextEdit* registers_ = nullptr;
    QPushButton* stopButton_ = nullptr;
    QPushButton* showButton_ = nullptr;
    QPushButton* disableButton_ = nullptr;
    QTimer* timer_ = nullptr;
};

}  // namespace mmod::app
