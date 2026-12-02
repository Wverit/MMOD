#pragma once

#include <QDialog>

#include <functional>
#include <optional>

#include <mmod/core/unreal_call.hpp>

class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTimer;

namespace mmod::app {

// Teleport: where something is (the Unreal player, or a Unity object from the Scene page), spots
// saved for this game, Go there, and Move by an amount. Spots are kept per game (by its EXE name).
class TeleportDialog final : public QDialog {
    Q_OBJECT

public:
    struct Mover {
        QString what;     // "the player", "Lamp (ID -1234)"
        QString gameKey;  // whose saved spots: the game's EXE name
        QString units;    // e.g. "Unreal units are centimetres; Z is up"
        std::function<std::optional<mmod::unreal::Position>(QString* error)> get;
        std::function<bool(const mmod::unreal::Position& to, QString* error)> set;
        std::function<QString()> level;  // the loaded level's name ("" if unknown): spots are only right there
    };
    explicit TeleportDialog(Mover mover, QWidget* parent = nullptr);

    // For tests and the buttons.
    bool saveHere(const QString& name, QString* error = nullptr);
    bool goTo(int spot, QString* error = nullptr);
    bool moveBy(double dx, double dy, double dz, QString* error = nullptr);
    int spotCount() const;
    void refresh();

private:
    void loadSpots();
    void storeSpots();
    void report(bool ok, const QString& error, const QString& done);

    Mover mover_;
    struct Spot {
        QString name;
        mmod::unreal::Position at;
        QString level;
    };
    QList<Spot> spots_;
    QLabel* now_ = nullptr;
    QLabel* status_ = nullptr;
    QListWidget* list_ = nullptr;
    QDoubleSpinBox* dx_ = nullptr;
    QDoubleSpinBox* dy_ = nullptr;
    QDoubleSpinBox* dz_ = nullptr;
};

}  // namespace mmod::app
