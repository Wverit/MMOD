#pragma once

#include <QDialog>
#include <QImage>
#include <QPointF>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include <mmod/core/unreal_call.hpp>

class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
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
    void zoomBy(double factor);  // > 1 closer
    // Where a point on the widget is in the world (x, y), and back.
    QPointF toWorld(QPointF widget) const;
    QPointF toWidget(double x, double y) const;
    QPointF center() const { return {centerX_, centerY_}; }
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
    bool lit(const mmod::unreal::MapActor& a) const;

    std::vector<mmod::unreal::MapActor> actors_;
    std::optional<mmod::unreal::Position> player_;
    QString highlight_;
    int highlighted_ = 0;
    double centerX_ = 0, centerY_ = 0;  // the world point at the middle of the view
    double scale_ = 0.01;                // pixels per world unit
    std::optional<QPointF> dragFrom_;
};

// The game view: the game's own picture, from a camera above the player looking straight down (90°
// across, +X right, +Y down), as the game draws it. Double-click a spot to go there; drag moves the
// camera, the wheel raises and lowers it.
class GameView final : public QWidget {
    Q_OBJECT

public:
    explicit GameView(QWidget* parent = nullptr);
    void setFrame(const QImage& frame);
    const QImage& frame() const { return frame_; }
    void setPlayerAt(std::optional<QPointF> where);  // the player in the picture (0..1 across and down)
    QRectF pictureRect() const;  // where the picture is drawn (kept in proportion)

signals:
    void picked(double u, double v);   // double-click: the point of the picture, 0..1 across and down
    void dragged(double du, double dv);  // the picture moved by this much (of its width and height)
    void wheeled(double factor);       // > 1: closer

protected:
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QImage frame_;
    std::optional<QPointF> player_;
    std::optional<QPointF> dragFrom_;
};

// A window's picture as it's drawn now, also for games drawing with DirectX (PrintWindow with
// PW_RENDERFULLCONTENT), or a null image. The window: the process's biggest visible window.
QImage captureProcessWindow(std::uint32_t pid);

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
        // The game view (optional): the camera above the player, where it is, and the game's picture.
        std::function<bool(const mmod::unreal::Position& at, QString* error)> cameraOn;  // put it there (or move it)
        std::function<void()> cameraOff;                                                 // the player's own view back
        std::function<std::optional<mmod::unreal::Position>(double u, double v, double aspect, QString* error)> pick;
        std::function<QImage()> frame;  // run off the window's thread
    };
    MapDialog(Hooks hooks, QWidget* parent = nullptr);
    ~MapDialog() override;

    MapView* view() const { return view_; }
    GameView* gameView() const { return game_; }
    void reload();       // reads the actors again (in the background)
    void waitForLoad();  // before the game goes away
    // Going to a point (as a double-click does): on the ground there, or at the player's height.
    bool goTo(double x, double y, bool keepHeight, QString* error = nullptr);
    // The game view: on (the camera above the player, or above `over`) and off.
    bool setGameView(bool on, QString* error = nullptr);
    bool gameViewOn() const { return camera_.has_value(); }
    std::optional<mmod::unreal::Position> cameraAt() const { return camera_; }
    // Double-click in the game view: onto what's at that point of the picture.
    bool goToPicked(double u, double v, QString* error = nullptr);
    void zoomBy(double factor);  // either view

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    bool moveCamera(const mmod::unreal::Position& to, QString* error);
    void grabFrame();
    void showPlayerInPicture();

    Hooks hooks_;
    QStackedWidget* pages_ = nullptr;
    MapView* view_ = nullptr;
    GameView* game_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* hover_ = nullptr;
    QLineEdit* find_ = nullptr;
    QPushButton* gameButton_ = nullptr;
    QTimer* follow_ = nullptr;
    QTimer* frames_ = nullptr;
    QFutureWatcher<std::vector<mmod::unreal::MapActor>>* loader_ = nullptr;
    QFutureWatcher<QImage>* grabber_ = nullptr;
    bool loading_ = false;
    std::optional<mmod::unreal::Position> camera_;  // the game view's camera, while it's on
    std::optional<mmod::unreal::Position> player_;  // as last read
};

}  // namespace mmod::app
