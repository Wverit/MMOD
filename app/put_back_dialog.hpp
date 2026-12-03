#pragma once

#include <QDialog>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace mmod::app {

struct PutBackSummary;

// Tools > Put edited files back into a game…: the files in a dump folder (Tools > Dump game files)
// changed since the dump go back into the game (game_dump.hpp), its own files backed up first; undo
// puts those back.
class PutBackDialog : public QDialog {
    Q_OBJECT
public:
    explicit PutBackDialog(QWidget* parent = nullptr);

private:
    void folderChanged();
    void run(int what);  // 0 check, 1 put back, 2 restore
    void finished(int what, const PutBackSummary& summary);
    void setBusy(bool busy);

    QLineEdit* folder_;
    QLabel* game_;
    QListWidget* list_;
    QLabel* status_;
    QPushButton* check_;
    QPushButton* apply_;
    QPushButton* restore_;
    bool busy_ = false;
};

}  // namespace mmod::app
