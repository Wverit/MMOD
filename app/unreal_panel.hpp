#pragma once

#include <QPointer>
#include <QFutureWatcher>
#include <QWidget>

#include <atomic>
#include <mutex>
#include <memory>
#include <thread>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <mmod/core/live_view.hpp>
#include <mmod/core/unreal_call.hpp>
#include <mmod/core/debugger.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/unreal.hpp>

class QCheckBox;
class QLabel;
class QSlider;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

class QDialog;

namespace mmod::app {

class UnrealCallDialog;
class TeleportDialog;
class MapDialog;

// Browses a running Unreal Engine game (4.25+ or 5) by name: the player, the world, or any object, with
// their fields and live values. Fields added to the address list keep the pointer chain they
// were reached by (from GWorld), so they still work after the game restarts.
class UnrealPanel final : public QWidget {
    Q_OBJECT

public:
    explicit UnrealPanel(QWidget* parent = nullptr);
    ~UnrealPanel() override;

    // Looks for Unreal Engine in the background; nullptr when detached.
    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    // The modules changed (the game loaded more DLLs); the reader is kept.
    void setModules(const mmod::ModuleMap& modules) { modules_ = modules; }

    bool isReady() const { return reader_ != nullptr; }
    // Why the last attach found no Unreal Engine ("" if it did, or hasn't looked).
    const QString& lastError() const { return lastError_; }
    std::shared_ptr<mmod::unreal::Reader> reader() const { return reader_; }
    void showPlayer();
    void showWorld();
    // Shows the object an Unreal path leads to (for a field, the object holding it).
    bool showPath(const QString& path);
    // Runs a search as if typed into the search box.
    void searchFor(const QString& text);
    // Saves the game's mappings file (.usmap) to `path` and says what it holds ("" with *error).
    QString saveUsmap(const QString& path, QString* error = nullptr);
    // Writes a new value to a number or bool field shown in the tree (bools: true/false/1/0).
    bool setValue(QTreeWidgetItem* item, const QString& text, QString* error = nullptr);
    bool isEditable(QTreeWidgetItem* item) const;
    // The Console row: runs a command in the game; makes the game's console if it has none
    // (returns what happened, "" with *error if it couldn't).
    bool runConsoleCommand(const QString& command, QString* error = nullptr);
    QString unlockConsole(QString* error = nullptr);
    // Right-click an object > Call a function: the window listing its functions (null with *error).
    UnrealCallDialog* openCallDialog(mmod::Address object, QString* error = nullptr);
    // Teleport…: the player's position, saved spots and moving there (null with *error).
    TeleportDialog* openTeleport(QString* error = nullptr);
    // Map…: the world from above; double-click to go there (null with *error).
    MapDialog* openMap(QString* error = nullptr);
    // What changed?…: snapshots of the player's numbers and what changed between them (null with *error).
    QDialog* openChanges(QString* error = nullptr);
    // Spawn…: put an actor class where the player is looking; what was placed can be taken out.
    QDialog* openSpawn(QString* error = nullptr);
    // `className`: a loaded class's name, or a class's path (loaded first if it isn't).
    std::optional<mmod::Address> spawnInFront(const QString& className, double metres, QString* error = nullptr);
    // Every Blueprint class in the game, loaded or not (read from the game once), by part of its path.
    QStringList allClasses(const QString& text, QString* error = nullptr);
    bool removeSpawned(mmod::Address actor, QString* error = nullptr);
    const std::vector<std::pair<mmod::Address, QString>>& spawned() const { return spawned_; }
    // The player's numbers whose path has `word` (Find a value's first look), and adding one to the
    // address list.
    QList<QPair<QString, QString>> namedFields(const QString& word) const;
    bool addField(const QString& path, QString* error);
    // The Fly and Through walls boxes.
    bool setMovement(bool fly, bool throughWalls, QString* error = nullptr);
    // Free camera: the game shown through a camera WASD, Space and Ctrl move (Shift: faster) while
    // the player holds still; off puts the player's own view back.
    bool setFreeCamera(bool on, QString* error = nullptr);
    bool freeCameraOn() const { return freeCamera_.has_value(); }
    // Photo tools: the free camera's lens (field of view in degrees; focus in centimetres, 0 for
    // no depth of field; aperture as an f-number), and the sun (height above the horizon and
    // direction, in degrees) until restoreSun puts it back.
    bool setLens(double fov, double focus, double fstop, QString* error = nullptr);
    bool setSun(double height, double direction, QString* error = nullptr);
    bool restoreSun(QString* error = nullptr);

signals:
    // `bitMask`: for a true/false, its bits in the byte (Unreal bitfield bools; 0: the whole byte).
    void addPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description, quint8 bitMask);
    // Right-click "Browse memory" and "Find out what writes/accesses this address".
    void browseMemoryRequested(quint64 address);
    void dissectRequested(const QString& addressText);
    void dissectStructRequested(quint64 address, quint64 structType, const QString& label);
    void watchRequested(quint64 address, int size, mmod::WatchKind kind);
    void logMessage(const QString& message);
    void ready();  // Unreal Engine was found in the attached game
    void checkFinished(bool isUnreal);  // the check after attaching is done, either way

private:
    enum class Kind { Object, Field };
    struct Node {
        Kind kind = Kind::Field;
        // Object: resolves to the object. Field: resolves to the field's address.
        mmod::PointerPath path;
        mmod::unreal::Property property;  // Field only
        bool populated = false;
    };

    struct AttachOutcome {
        std::shared_ptr<mmod::unreal::Reader> reader;
        QString error;
    };

    void finishAttach();
    void search();
    void finishSearch();
    void setRoot(const mmod::PointerPath& objectPath, const QString& label);
    QTreeWidgetItem* addFieldItem(QTreeWidgetItem* parent, const mmod::PointerPath& path,
                                  const mmod::unreal::Property& property);
    void populate(QTreeWidgetItem* item);
    void refreshValues();
    void addSelectedToList();
    void editValue(QTreeWidgetItem* item);
    void updateControls();
    QString describe(QTreeWidgetItem* item) const;
    std::optional<std::pair<mmod::ValueType, int>> valueTypeOf(const mmod::unreal::Property& property) const;

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    bool prepareCalls(QString* error);  // finds ProcessEvent (once per game) and the helper
    std::optional<mmod::unreal::ProcessEventInfo> processEvent_;
    std::uint32_t processEventPid_ = 0;
    // The map's ground trace, found in the background when the map opens (it means looking through
    // every object), so double-clicks are quick.
    struct SharedTrace {
        std::mutex lock;
        std::optional<mmod::unreal::GroundTrace> trace;
    };
    std::shared_ptr<SharedTrace> groundTrace_ = std::make_shared<SharedTrace>();
    std::optional<mmod::unreal::GroundTrace> groundTrace(QString* error);
    // The map's game view: the camera MMOD put above the player, while it's on, and what taking its
    // pictures (off the window's thread, with a helper connection of its own) needs.
    std::optional<mmod::unreal::OverheadCamera> overhead_;
    struct OverheadShots {
        std::mutex lock;
        std::optional<mmod::unreal::OverheadCamera> camera;
        std::unique_ptr<mmod::HelperConnection> helper;
        double exposure = 2;  // stops: set again from each picture's brightness
        bool effectsShown = true;
        // The live view: the helper copies the camera's pictures off the graphics card into shared
        // memory (helper/live_capture.hpp). When it can't, pictures are saved and read as before.
        std::string liveName;                   // its shared memory, "" if it isn't on
        std::unique_ptr<mmod::LiveView> live;
        std::uint64_t liveSeen = 0;             // the last picture taken from it
        std::uint32_t drawings = 0;             // the camera's drawings asked for (each picture is marked)
        std::optional<mmod::unreal::Position> aim;  // where the window wants the camera (moved before a picture)
        int liveMisses = 0;                     // pictures asked for that didn't come
        std::atomic<bool> liveOn{false};
    };
    std::shared_ptr<OverheadShots> shots_ = std::make_shared<OverheadShots>();
    // Fly: Space goes up and Ctrl down while the game is in front (for games whose flying only
    // follows the camera sideways).
    QTimer* flyKeys_ = nullptr;
    void flyTick();
    std::unique_ptr<mmod::HelperConnection> helper_;
    QLineEdit* consoleEdit_ = nullptr;
    QPushButton* consoleRun_ = nullptr;
    QPushButton* unlockConsole_ = nullptr;
    QPushButton* teleport_ = nullptr;
    QPushButton* map_ = nullptr;
    QPushButton* changes_ = nullptr;
    QPushButton* usmap_ = nullptr;
    QPushButton* spawn_ = nullptr;
    QPointer<QDialog> spawnDialog_;  // closed when the game changes
    QFutureWatcher<std::pair<bool, QString>>* usmapWatcher_ = nullptr;  // Save .usmap's reading
    QSlider* sunTouched_ = nullptr;  // the sun slider moved last (the other follows the sun at first)
    bool loadSuns(QString* error);
    std::vector<std::pair<mmod::Address, QString>> spawned_;  // actors placed with Spawn…, and their class
    QString lastSpawnText_;  // where the last Spawn put it, for the dialog's status line
    QStringList registryClasses_;  // every Blueprint class in the game (asset registry), read once per game
    // The photo row: the free camera's lens and the sun.
    QWidget* photoRow_ = nullptr;
    QSlider* fovSlider_ = nullptr;
    QSlider* focusSlider_ = nullptr;
    QSlider* blurSlider_ = nullptr;
    QLabel* lensLabel_ = nullptr;
    QSlider* sunHeight_ = nullptr;
    QSlider* sunDirection_ = nullptr;
    QPushButton* sunBack_ = nullptr;
    std::vector<mmod::unreal::SunLight> suns_;  // the suns moved, as they were
    QPointer<MapDialog> mapDialog_;
    QCheckBox* fly_ = nullptr;
    QCheckBox* walls_ = nullptr;
    QCheckBox* freeCam_ = nullptr;
    std::optional<mmod::unreal::FreeCamera> freeCamera_;
    std::thread freeCamThread_;
    std::atomic<bool> freeCamRun_{false};
    QFutureWatcher<AttachOutcome>* attachWatcher_ = nullptr;
    QFutureWatcher<std::vector<mmod::unreal::ObjectInfo>>* searchWatcher_ = nullptr;
    bool attaching_ = false;
    QString lastError_;
    bool searching_ = false;
    std::unordered_map<QTreeWidgetItem*, Node> nodes_;

    QLabel* statusLabel_ = nullptr;
    QPushButton* playerButton_ = nullptr;
    QPushButton* worldButton_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QPushButton* searchButton_ = nullptr;
    QTableWidget* searchResults_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QPushButton* addButton_ = nullptr;
    QTimer* refreshTimer_ = nullptr;
};

}  // namespace mmod::app
