#pragma once

#include <QDialog>

#include <memory>

#include <mmod/core/process.hpp>
#include <mmod/core/stepper.hpp>

class QLabel;
class QPushButton;
class QTableWidget;
class QTimer;

namespace mmod::app {

// Step through the game's code (Memory tab > right-click an instruction > Pause the game here):
// waits for a game thread to reach the instruction, then shows the code around it and the
// registers, with Step into (F7), Step over (F8) and Run (F9). Closing the window lets the game
// carry on.
class DebuggerDialog final : public QDialog {
    Q_OBJECT

public:
    DebuggerDialog(std::uint32_t pid, const mmod::ModuleMap& modules, mmod::Address breakpoint, QWidget* parent = nullptr);
    ~DebuggerDialog() override;

    bool started() const { return stepper_ != nullptr; }
    QString startError() const { return error_; }
    mmod::CodeStepper* stepper() const { return stepper_.get(); }

signals:
    void showCodeRequested(mmod::Address instruction);
    void logMessage(const QString& message);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void poll();
    void showPause(const mmod::StepperState& state);
    void setPaused(bool paused);
    QString where(mmod::Address address) const;

    mmod::Process process_;
    mmod::ModuleMap modules_;
    std::unique_ptr<mmod::CodeStepper> stepper_;
    QString error_;
    std::uint64_t shownPauses_ = 0;
    mmod::Registers lastRegisters_{};
    bool running_ = true;

    QLabel* status_ = nullptr;
    QLabel* breakpoint_ = nullptr;
    QTableWidget* code_ = nullptr;
    QTableWidget* registers_ = nullptr;
    QPushButton* stepInto_ = nullptr;
    QPushButton* stepOver_ = nullptr;
    QPushButton* run_ = nullptr;
    QTimer* timer_ = nullptr;
};

}  // namespace mmod::app
