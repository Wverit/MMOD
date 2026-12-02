#pragma once

#include <QDialog>

#include <mmod/core/dll.hpp>

class QCheckBox;
class QPushButton;

namespace mmod::app {

// Tools > Inject a DLL: what can be known about a DLL file (its kind, who signed it, whether it
// was downloaded, its SHA-256 to look up) and a plain warning that MMOD can't tell whether it's
// safe. Inject stays off until the user says they trust where the file came from. Shown every
// time; there's no "don't ask again".
class InjectDllDialog final : public QDialog {
    Q_OBJECT

public:
    InjectDllDialog(const QString& path, const QString& gameName, bool game64, QWidget* parent = nullptr);

    QString path() const { return path_; }
    const mmod::DllCheck& check() const { return check_; }
    // Whether the file can be loaded into this game at all (a DLL of the game's kind).
    bool usable() const { return usable_; }

private:
    QString path_;
    mmod::DllCheck check_;
    bool usable_ = false;
    QCheckBox* trust_ = nullptr;
    QPushButton* inject_ = nullptr;
};

}  // namespace mmod::app
