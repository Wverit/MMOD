#pragma once

#include <QDialog>

class QCheckBox;

namespace mmod::app {

// Help > Getting started: what MMOD is for, the usual way to find and change a value, and what
// each tab does. Shown on the first start (until "Show this when MMOD starts" is unticked).
class GettingStartedDialog final : public QDialog {
    Q_OBJECT
public:
    explicit GettingStartedDialog(QWidget* parent = nullptr);

    // Whether it should open when MMOD starts (a setting; on until the user unticks it).
    static bool showAtStartup();

signals:
    void practiceRequested();  // "Open the practice program"
};

}  // namespace mmod::app
