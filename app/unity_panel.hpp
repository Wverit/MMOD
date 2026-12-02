#pragma once

#include <QWidget>

#include <memory>
#include <optional>
#include <unordered_map>

#include <mmod/core/mono.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/process.hpp>

class QCheckBox;
class QTabWidget;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace mmod::app {

class UnitySceneView;

// Browses a Unity game's C# code (games that use Mono): its classes, their fields (with live
// values for static fields and for objects found in memory) and methods. Fields added to the
// address list keep their Mono path (mono:Game.GameManager.instance.player.health), so they're
// found again after the game restarts.
class UnityPanel final : public QWidget {
    Q_OBJECT
public:
    explicit UnityPanel(QWidget* parent = nullptr);

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    bool isUnityGame() const { return mono_; }
    bool isConnected() const { return client_ != nullptr; }

    // Connects to the game's C# runtime (loads MMOD's helper into the game). The Connect button
    // asks first; this doesn't.
    bool connectToGame(QString* error = nullptr);
    // Lists the classes whose name contains `text` (all of the game's own classes if empty).
    void searchFor(const QString& text);
    // Shows a class ("Game.PlayerStats") or, for a Mono path, the class with the field selected.
    bool showClass(const QString& name, QString* error = nullptr);
    // Lists the shown class's objects in the game's memory.
    int findObjects();
    // Shows one object (a component from the Scene page) with its fields, in the Classes page.
    bool showObject(mmod::Address object, QString* error = nullptr);
    // Writes a value to the field shown by `item` (numbers and bools: true/false/1/0).
    bool setValue(QTreeWidgetItem* item, const QString& text, QString* error = nullptr);
    // Gives an obfuscated class ("Class_X"), field ("Class_X.float_Y") or method ("Class_X:Method_Y")
    // a name (see CSharpNames); empty goes back to the stand-in. What's shown is named again.
    bool rename(const QString& target, const QString& name, QString* error = nullptr);
    // Name suggestions for the shown class (mmod::mono::suggest_names).
    std::vector<mmod::mono::NameSuggestion> suggestions();

signals:
    void addPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description,
                 const QString& source);
    void browseMemoryRequested(quint64 address);
    void decompileRequested(quint64 address, const QString& method);  // method: "il2cpp:Class:Method"
    // C# source of a class (method empty) or one of its methods, in a Mono game.
    void csharpRequested(const QString& className, const QString& method);
    void logMessage(const QString& message);
    void connected();

private:
    struct Node {
        QString path;                // Mono path of a field, or "mono:object:<hex>" for an object
        mmod::Address object = 0;    // object nodes: the object
        mmod::mono::Field field;     // field nodes
        std::optional<mmod::PointerPath> pointer;  // field nodes: where the field is
        mmod::mono::Method method;   // method nodes
        bool isField = false;
        bool isMethod = false;
        bool populated = false;
    };

    void askToConnect();
    void finishConnect();
    void showClassInfo(const mmod::mono::ClassInfo& klass);
    QTreeWidgetItem* addField(QTreeWidgetItem* parent, const QString& path, const mmod::mono::Field& field,
                              bool resolve);
    void populate(QTreeWidgetItem* item);
    void refreshValues();
    QString valueText(const Node& node) const;
    bool expandable(const mmod::mono::Field& field) const;
    void addSelectedToList();
    void showMenu(const QPoint& at);
    void askRename(const QString& target);
    void askSuggestions();
    void renamesChanged();
    void editValue(QTreeWidgetItem* item);
    void updateControls();

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    bool mono_ = false;
    std::shared_ptr<mmod::mono::Client> client_;
    QTabWidget* pages_ = nullptr;
    UnitySceneView* sceneView_ = nullptr;
    bool sceneRead_ = false;
    QWidget* classBar_ = nullptr;  // the Classes page's buttons
    std::optional<mmod::mono::ClassInfo> shown_;
    std::unordered_map<QTreeWidgetItem*, Node> nodes_;
    QTreeWidgetItem* objectsGroup_ = nullptr;

    QLabel* statusLabel_ = nullptr;
    QPushButton* connectButton_ = nullptr;
    QComboBox* assemblyBox_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QTreeWidget* classList_ = nullptr;
    QLabel* classLabel_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QPushButton* findObjectsButton_ = nullptr;
    QPushButton* csharpButton_ = nullptr;
    QPushButton* suggestButton_ = nullptr;
    QCheckBox* otherAlphabetsBox_ = nullptr;
    QPushButton* addButton_ = nullptr;
    QTimer* refreshTimer_ = nullptr;
};

}  // namespace mmod::app
