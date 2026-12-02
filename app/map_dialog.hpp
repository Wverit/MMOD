#pragma once

#include <QDialog>
#include <QPointF>
#include <QWidget>

#include <functional>
#include <optional>
#include <vector>

#include <mmod/core/unreal_call.hpp>

class QLabel;
class QLineEdit;
class QTimer;
template <typename T>
class QFutureWatcher;

namespace mmod::app {

// The map itself: the world's actors seen from above (x right, y down, as Unreal's top view), the
// player as a red marker. Wheel zooms around the mouse, dragging pans, double-click asks to go there.
class MapView final : public QWidget {
    Q_OBJECT

public:
    explicit MapView(QWidget* parent = nullptr);
    void setActors(std::vector<mmod::unreal::MapActor> actors);
    void setPlayer(std::optional<mmod::unreal::Position> player);
    void setHighlight(const QString& text);  // actors whose name or class has it are drawn larger, in yellow
    void fitToActors();    // the view that holds most actors (outliers left out)
    void centerOnPlayer();
    // Where a point on the widget is in the world (x, y), and back.
    QPointF toWorld(QPointF widget) const;
    QPointF toWidget(double x, double y) const;
    const std::vector<mmod::unreal::MapActor>& actors() const { return actors_; }
    int highlighted() const { return highlighted_; }

signals:
    void goRequested(double x, double y, bool keepHeight);
    void hovered(const QString& text);

protected:
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    const mmod::unreal::MapActor* nearest(QPointF widget, double maxPixels) const;

    std::vector<mmod::unreal::MapActor> actors_;
    std::optional<mmod::unreal::Position> player_;
    QString highlight_;
    int highlighted_ = 0;
    double centerX_ = 0, centerY_ = 0;  // the world point at the middle of the view
    double scale_ = 0.01;                // pixels per world unit
    std::optional<QPointF> dragFrom_;
};

// Unreal tab > Map…: the overhead map and teleporting by double-click. The game's side comes in
// through the functions in Hooks, so the window can be tested without a game.
class MapDialog final : public QDialog {
    Q_OBJECT

public:
    struct Hooks {
        std::function<std::vector<mmod::unreal::MapActor>()> actors;     // slow: run off the window's thread
        std::function<std::optional<mmod::unreal::Position>()> player;  // fast: read from memory
        std::function<std::optional<double>(double x, double y, double fromZ, double toZ, QString* error)> ground;
        std::function<bool(const mmod::unreal::Position& to, QString* error)> teleport;
    };
    MapDialog(Hooks hooks, QWidget* parent = nullptr);
    ~MapDialog() override;

    MapView* view() const { return view_; }
    void reload();  // reads the actors again (in the background)
    void waitForLoad();  // before the game goes away
    // Going to a point (as a double-click does): on the ground there, or at the player's height.
    bool goTo(double x, double y, bool keepHeight, QString* error = nullptr);

private:
    Hooks hooks_;
    MapView* view_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* hover_ = nullptr;
    QLineEdit* find_ = nullptr;
    QTimer* follow_ = nullptr;
    QFutureWatcher<std::vector<mmod::unreal::MapActor>>* loader_ = nullptr;
    bool loading_ = false;
};

}  // namespace mmod::app
