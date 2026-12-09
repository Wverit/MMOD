#pragma once

// Tools > Mods: a game's mods, each switched on and off with a tick (mod_manager.hpp does the work).

#include <QDialog>

#include <memory>

#include "mod_manager.hpp"

class QLabel;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

namespace mmod::app {

class ModsDialog : public QDialog {
    Q_OBJECT
public:
    // `game`: the game's folder to start with ("" for the last one used).
    explicit ModsDialog(const QString& game = {}, QWidget* parent = nullptr);

    // For tests and the buttons: show this game's mods.
    bool setGame(const QString& folder, QString* error = nullptr);
    // Adds a mod (a folder or a .zip) to the game's library.
    bool addFrom(const QString& source, const QString& name, const QString& installTo, QString* error = nullptr);
    ModLibrary* library() { return library_.get(); }

signals:
    void logMessage(const QString& text);

private:
    void refresh();
    void toggled(QTreeWidgetItem* item);
    void report(const ModChange& change, const QString& done);
    QString selected() const;

    std::unique_ptr<ModLibrary> library_;
    QLineEdit* game_ = nullptr;
    QTreeWidget* list_ = nullptr;
    QLabel* status_ = nullptr;
    bool filling_ = false;
};

}  // namespace mmod::app
