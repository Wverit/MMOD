#pragma once

#include <QPointer>
#include <QWidget>

#include <memory>
#include <array>
#include <optional>
#include <utility>
#include <vector>

namespace mmod::mono {
class Client;
}

class QCheckBox;
class QDialog;
class QSlider;
class QLabel;
class QListWidget;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace mmod {
class Process;
}

namespace mmod::app {

class MapDialog;
class TeleportDialog;

// The Unity tab's Scene page: the loaded scenes' objects as a tree, like Unity's hierarchy, with
// each one's position and scale. Tick or untick Active to show or hide an object (with its
// children); double-click a position or scale to change it. Children are read when a branch is
// opened. Everything goes through MMOD's helper on the game's main thread.
class UnitySceneView final : public QWidget {
    Q_OBJECT

public:
    explicit UnitySceneView(QWidget* parent = nullptr);
    ~UnitySceneView() override;

    void setClient(std::shared_ptr<mmod::mono::Client> client);  // null: not connected
    void refresh();  // reads the scenes' top-level objects again
    // Changes an object (as the Active box and the position/scale editing do): field "active"
    // ("0"/"1"), "position" or "scale" ("x,y,z"). False with *error.
    bool setValue(qint32 id, const QString& field, const QString& value, QString* error = nullptr);
    // Right-click an object > Teleport…: its position, saved spots and moving it.
    TeleportDialog* openTeleport(qint32 id, const QString& name);
    void setGameKey(const QString& key) { gameKey_ = key; }  // the game's EXE name (for saved spots)
    // The game (for the map's own connection, which reads the scene off the window's thread).
    void setProcess(mmod::Process* process);
    // Right-click an object > Map, with this as the player…: the overhead map of the scene's
    // objects, the object as the player (double-click teleports it).
    MapDialog* openMap(qint32 id, const QString& name);
    // The player's object, as the Open map button finds it: the one object tagged Player, or what
    // the main camera is part of, or the top-level object right under the main camera. Empty with
    // *why if MMOD can't tell.
    std::optional<std::pair<qint32, QString>> findPlayer(QString* why);
    // The free camera: a camera of MMOD's where the game's camera is, flown with WASD, Space and
    // Ctrl (Shift: faster) and turned with the mouse while the game is in front; `pause` stops the
    // game's time meanwhile. Off puts the game's own view (and time) back. False with *error.
    bool setFreeCamera(bool on, bool pause, QString* error = nullptr);
    bool freeCameraOn() const { return freeCam_ != nullptr; }
    // Photo tools: the free camera's field of view (degrees), and the scene's sun (height above
    // the horizon and direction, in degrees) until restoreSun puts it back.
    bool setFov(double degrees, QString* error = nullptr);
    // The free camera's depth of field (URP games): focus in metres (0: off), aperture as an f-number.
    bool setDepthOfField(double focus, double fstop, QString* error = nullptr);
    bool setSun(double height, double direction, QString* error = nullptr);
    bool restoreSun(QString* error = nullptr);
    // Lists an object's components under the tree (also when it's selected); how many.
    int showComponents(qint32 id);
    // Spawn…: copies of loaded prefabs (or of objects in the scene) put where the camera looks,
    // on the floor; what was placed can be taken out again.
    QDialog* openSpawn();
    std::optional<qint32> spawnCopy(qint32 id, const QString& name, double metres, QString* error = nullptr);
    // The same for a prefab in the game's Resources folders, by its path (loaded first).
    std::optional<qint32> spawnResource(const QString& path, double metres, QString* error = nullptr);
    // Every prefab in the game's Resources folders (read from its files once per game), whose path has `text`.
    QStringList resourcePrefabs(const QString& text, QString* error = nullptr);
    bool removeSpawned(qint32 id, QString* error = nullptr);
    const std::vector<std::pair<qint32, QString>>& spawned() const { return spawned_; }

signals:
    void logMessage(const QString& message);
    void componentRequested(quint64 address);  // a component double-clicked: show its fields

private:
    void expand(QTreeWidgetItem* item);
    void fill(QTreeWidgetItem* item, const void* node);  // node: a mono::SceneNode
    void edit(QTreeWidgetItem* item, int column);
    QTreeWidgetItem* findItem(qint32 id) const;

    std::shared_ptr<mmod::mono::Client> client_;
    mmod::Process* process_ = nullptr;
    QPointer<MapDialog> map_;
    QLabel* status_ = nullptr;
    QPushButton* refresh_ = nullptr;
    QPushButton* mapButton_ = nullptr;
    QPushButton* spawnButton_ = nullptr;
    QPointer<QDialog> spawnDialog_;                       // closed when the game changes
    std::vector<std::pair<qint32, QString>> spawned_;     // copies placed with Spawn…, and their names
    QString lastSpawnText_;                               // where the last copy went (the dialog's status)
    std::optional<QStringList> resources_;                // the game's Resources prefabs, read once per game
    QCheckBox* freeCamBox_ = nullptr;
    QCheckBox* pauseBox_ = nullptr;
    // Photo tools: the free camera's view and the scene's sun.
    QSlider* fovSlider_ = nullptr;
    QSlider* focusSlider_ = nullptr;
    QSlider* blurSlider_ = nullptr;
    QSlider* sunHeight_ = nullptr;
    QSlider* sunDirection_ = nullptr;
    QPushButton* sunBack_ = nullptr;
    std::optional<std::array<double, 4>> sunWas_;  // the sun as the game had it (while MMOD moved it)
    QSlider* sunTouched_ = nullptr;                // the sun slider moved last (the other follows the sun at first)
    void updatePhoto();
    struct FreeCam;  // the camera and the thread flying it
    std::unique_ptr<FreeCam> freeCam_;
    QTreeWidget* tree_ = nullptr;
    QListWidget* components_ = nullptr;
    bool filling_ = false;
    QString gameKey_;
};

}  // namespace mmod::app
