#pragma once

#include <QDialog>
#include <QMap>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;

namespace mmod::app {

class GameDump;
struct DumpSummary;

// Tools > Dump game files…: copies what's in a game's files (C# code, textures, models, sounds, …)
// out into a folder, readable. Reads the files on disk only; the game isn't touched.
class DumpDialog : public QDialog {
    Q_OBJECT
public:
    // `gameFolder`: the attached game's folder, if any.
    explicit DumpDialog(const QString& gameFolder, QWidget* parent = nullptr);

private:
    void startOrStop();
    void finished(const DumpSummary& summary);
    void updateSpace();
    void setRunning(bool running);

    QLineEdit* game_;
    QLineEdit* output_;
    QMap<QString, QCheckBox*> kinds_;
    QCheckBox* allAssemblies_;
    QLabel* space_;
    QProgressBar* progress_;
    QLabel* status_;
    QPlainTextEdit* log_;
    QPushButton* start_;
    QPushButton* open_;
    QPushButton* close_;
    GameDump* dump_;
    qint64 written_ = 0;
    QString lastFile_;
};

}  // namespace mmod::app
