#pragma once

#include <QDialog>
#include <QImage>
#include <QPixmap>
#include <QPointF>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include <mmod/core/unreal_call.hpp>

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTimer;
template <typename T>
class QFutureWatcher;

namespace mmod::app {

// The map itself: the world's actors seen from above (x right, y down, as Unreal's top view), the
// player as a red marker. Wheel zooms around the mouse, dragging pans, double-click asks to go there.
// A saved spot shown on the map (from Teleport…).
struct MapPin {
    QString name;
    mmod::unreal::Position at;
};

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
    void setPins(std::vector<MapPin> pins);
    void setTrail(const std::vector<QPointF>* trail);  // where the player has been (world x, y); null: none
    void setUnitsPerMetre(double units) { metre_ = units; update(); }  // 100: Unreal (cm), 1: Unity (m)

signals:
    void goRequested(double x, double y, bool keepHeight);
    void pinRequested(int index);  // double-click on a pin: there exactly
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
    std::vector<MapPin> pins_;
    const std::vector<QPointF>* trail_ = nullptr;
    QString highlight_;
    int highlighted_ = 0;
    double centerX_ = 0, centerY_ = 0;  // the world point at the middle of the view
    double scale_ = 0.01;                // pixels per world unit
    double metre_ = 100;                 // world units in a metre
    std::optional<QPointF> dragFrom_;
};

// The game view: the game's own picture from a camera above the player looking straight down (90°
// across, +X right, +Y down), drawn by the game off screen (the player's own view doesn't change).
// Double-click a spot to go there; drag moves the camera, the wheel raises and lowers it. While the
// camera moves, the picture is moved and scaled at once (a preview) until the next one comes.
class GameView final : public QWidget {
    Q_OBJECT

public:
    explicit GameView(QWidget* parent = nullptr);
    void setFrame(const QImage& frame);
    const QImage& frame() const { return frame_; }
    void setPlayerAt(std::optional<QPointF> where);  // the player in the picture (0..1 across and down)
    QRectF pictureRect() const;  // where the picture is drawn (kept in proportion), before the preview
    void setPreview(QPointF shift, double zoom);  // the picture moved (pixels) and scaled about its middle
    QPointF previewShift() const { return shift_; }
    double previewZoom() const { return zoom_; }
    // A point of the view in the picture (0..1 across and down), the preview undone.
    QPointF toPicture(QPointF widget) const;
    bool dragging() const { return dragging_; }

signals:
    void picked(double u, double v);           // double-click: the point of the picture
    void dragStarted();
    void dragMoved(double du, double dv);      // dragged this far so far (of the picture's width and height)
    void wheeled(double factor);               // > 1: closer

protected:
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QImage frame_;
    QPixmap scaled_;  // frame_ at the size it's shown
    std::optional<QPointF> player_;
    std::optional<QPointF> dragFrom_;
    bool dragging_ = false;
    QPointF shift_;
    double zoom_ = 1;
};

// Unreal tab > Map…: the overhead map and teleporting by double-click. The game's side comes in
// through the functions in Hooks, so the window can be tested without a game.
class MapDialog final : public QDialog {
    Q_OBJECT

public:
    struct Look {
        // The game as it looks; off: raw, only the surfaces' own colours (no lighting, shadows, fog,
        // particles or post processing).
        bool effects = true;
    };
    // A picture and where the camera was when it was drawn.
    struct Picture {
        QImage image;
        std::optional<mmod::unreal::Position> from;
    };
    struct Hooks {
        std::function<std::vector<mmod::unreal::MapActor>()> actors;     // slow: run off the window's thread
        std::function<std::optional<mmod::unreal::Position>()> player;  // fast: read from memory
        std::function<std::optional<double>(double x, double y, double fromZ, double toZ, QString* error)> ground;
        std::function<bool(const mmod::unreal::Position& to, QString* error)> teleport;
        // The game view (optional): the camera above the player, where it is, and its pictures.
        // cameraOn puts it there (the first time with pictures of that size) or moves it.
        std::function<bool(const mmod::unreal::Position& at, QSize picture, QString* error)> cameraOn;
        std::function<void()> cameraOff;  // the camera taken out again
        // Optional: where the camera should be, moved there by `frame` before its next picture (off
        // the window's thread, so the window never waits for the game). Without it, cameraOn moves it.
        std::function<void(const mmod::unreal::Position& to)> aim;
        // What's at a point of a picture the camera took from `from`.
        std::function<std::optional<mmod::unreal::Position>(double u, double v, double aspect,
                                                            const mmod::unreal::Position& from, QString* error)>
            pick;
        std::function<Picture(Look look)> frame;  // a new picture; run off the window's thread
        std::function<bool()> live;              // pictures come live (quick): take them all the time
        std::function<std::vector<MapPin>()> pins;  // the game's saved spots (in the level loaded now)
        double unitsPerMetre = 100;  // the world's units: 100 for Unreal (centimetres), 1 for Unity (metres)
        bool effectsSwitch = true;   // the game view has an Effects switch (Look::effects)
    };
    MapDialog(Hooks hooks, QWidget* parent = nullptr);
    ~MapDialog() override;

    MapView* view() const { return view_; }
    GameView* gameView() const { return game_; }
    void reload();       // reads the actors again (in the background)
    void waitForLoad();  // before the game goes away
    // Going to a point (as a double-click does): on the ground there, or at the player's height.
    bool goTo(double x, double y, bool keepHeight, QString* error = nullptr);
    // The game view on (the camera above the player) and off.
    bool setGameView(bool on, QString* error = nullptr);
    bool gameViewOn() const { return camera_.has_value(); }
    std::optional<mmod::unreal::Position> cameraAt() const { return camera_; }
    // Double-click in the game view: onto what's at that point of the picture shown.
    bool goToPicked(double u, double v, QString* error = nullptr);
    void zoomBy(double factor);  // either view
    void setLook(Look look);
    Look look() const { return look_; }
    void setFollow(bool on);  // the camera stays above the player
    bool following() const;
    int picturesTaken() const { return pictures_; }

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void setCameraTarget(const mmod::unreal::Position& to);  // where it should be; the game's camera follows
    void syncCamera();
    void grabFrame(bool now = false);
    void showPlayerInPicture();
    void updatePreview();  // the picture shown moved and scaled to where the camera is now
    void follow();

    Hooks hooks_;
    QStackedWidget* pages_ = nullptr;
    MapView* view_ = nullptr;
    GameView* game_ = nullptr;
    QLabel* status_ = nullptr;
    QLabel* hover_ = nullptr;
    QLineEdit* find_ = nullptr;
    QListWidget* nearby_ = nullptr;
    QCheckBox* trailBox_ = nullptr;
    QTimer* nearbyTimer_ = nullptr;
    std::vector<QPointF> trail_;  // where the player has been
    std::vector<MapPin> pins_;
    void fillNearby();
    double metre() const { return hooks_.unitsPerMetre; }
    QPushButton* gameButton_ = nullptr;
    QCheckBox* effectsBox_ = nullptr;
    QCheckBox* followBox_ = nullptr;
    QTimer* follow_ = nullptr;
    QTimer* frames_ = nullptr;
    QTimer* sync_ = nullptr;
    QFutureWatcher<std::vector<mmod::unreal::MapActor>>* loader_ = nullptr;
    QFutureWatcher<Picture>* grabber_ = nullptr;
    bool loading_ = false;
    Look look_;
    std::optional<mmod::unreal::Position> camera_;       // where the game view's camera should be, while it's on
    std::optional<mmod::unreal::Position> sentCamera_;   // where the game's camera is (last sent)
    std::optional<mmod::unreal::Position> dragStart_;    // where it was when the drag began
    std::optional<mmod::unreal::Position> grabCamera_;   // where it was for the picture being taken
    std::optional<mmod::unreal::Position> frameCamera_;  // where it was for the picture shown
    std::optional<mmod::unreal::Position> player_;       // as last read
    bool stale_ = true;       // the picture shown is older than the camera's place or the look
    qint64 lastPicture_ = 0;  // when (ms since epoch) the last one was asked for
    int pictures_ = 0;
};

}  // namespace mmod::app
