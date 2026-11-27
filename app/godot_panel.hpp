#pragma once

#include <QWidget>

#include <optional>
#include <string>
#include <unordered_map>

#include <mmod/core/godot.hpp>
#include <mmod/core/pointer.hpp>

class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace mmod::app {

// Browses a running Godot 4 game: the scene tree by node name (expand a node for its children
// and its script's variables, with live values). Double-click a bool, int or float variable to
// change it; added to the address list, it keeps its godot: path's pointer chain.
class GodotPanel final : public QWidget {
    Q_OBJECT

public:
    explicit GodotPanel(QWidget* parent = nullptr);

    // Looks for Godot in the attached game (quick); nullptr when detached.
    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    bool isGodotGame() const { return reader_ != nullptr; }
    const mmod::godot::Reader* reader() const { return reader_; }
    // Shows the node a godot: path names (selecting the variable, if it names one).
    bool showPath(const QString& path, QString* error = nullptr);
    void searchFor(const QString& text);
    // Changes a variable shown in the tree (bool: true/false/1/0, int, float).
    bool setValue(QTreeWidgetItem* item, const QString& text, QString* error = nullptr);

signals:
    void addPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description);
    void browseMemoryRequested(quint64 address);
    void logMessage(const QString& message);
    void ready();

private:
    struct Node {
        mmod::Address node = 0;
        QString path;            // "main/Player" or "main/Player.health" for a variable
        bool isVariable = false;
        mmod::Address variant = 0;
        bool populated = false;
    };
    QTreeWidgetItem* addNodeItem(QTreeWidgetItem* parent, mmod::Address node);
    void populate(QTreeWidgetItem* item);
    void showRoot();
    void refreshValues();
    void showMenu(const QPoint& at);
    void addToList(QTreeWidgetItem* item);
    void editValue(QTreeWidgetItem* item);

    mmod::Process* process_ = nullptr;
    const mmod::godot::Reader* reader_ = nullptr;
    std::unordered_map<QTreeWidgetItem*, Node> nodes_;

    QLabel* statusLabel_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QPushButton* addButton_ = nullptr;
    QTimer* refreshTimer_ = nullptr;
};

}  // namespace mmod::app
