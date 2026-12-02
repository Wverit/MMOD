#pragma once

#include <QDialog>
#include <QList>

#include <mmod/core/unreal_call.hpp>

#include <functional>
#include <vector>

class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;

namespace mmod::app {

// Unreal tab > right-click an object > Call a function: its functions (Blueprint and C++), a box
// for each input parameter, and what the call gave back. The call runs in the game through the
// engine (UnrealPanel::callFunction).
class UnrealCallDialog final : public QDialog {
    Q_OBJECT

public:
    using Caller = std::function<std::optional<std::string>(const mmod::unreal::UFunctionInfo& function,
                                                            const std::vector<std::string>& arguments, QString* error)>;
    UnrealCallDialog(const QString& objectName, std::vector<mmod::unreal::UFunctionInfo> functions, Caller caller,
                     QWidget* parent = nullptr);

    // For tests: pick a function by name and set its arguments, then call.
    bool choose(const QString& function);
    void setArguments(const QStringList& arguments);
    QString call();  // what came back, or the error

private:
    void fillFunctions();
    void showParameters();

    std::vector<mmod::unreal::UFunctionInfo> functions_;
    Caller caller_;
    QLineEdit* filter_ = nullptr;
    QComboBox* function_ = nullptr;
    QLabel* signature_ = nullptr;
    QFormLayout* params_ = nullptr;
    QList<QLineEdit*> inputs_;
    QPushButton* call_ = nullptr;
    QLabel* result_ = nullptr;
};

}  // namespace mmod::app
