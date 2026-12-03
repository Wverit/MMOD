#include "map_dialog.hpp"

#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPolygonF>
#include <QSplitter>
#include <QListWidget>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>


namespace mmod::app {
namespace {

// A steady colour per class, so the same kind of thing looks the same everywhere.
QColor classColor(const std::string& cls) {
    if (cls == "StaticMeshActor") return QColor(120, 128, 140);
    std::uint32_t h = 2166136261u;
    for (const char c : cls) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    return QColor::fromHsv(static_cast<int>(h % 360), 140, 230);
}

// The value p of the way along v sorted, rounded outwards (so with few values nothing is left out).
double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    const double at = std::clamp(p, 0.0, 1.0) * static_cast<double>(v.size() - 1);
    const auto k = static_cast<std::size_t>(p < 0.5 ? std::floor(at) : std::ceil(at));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}

constexpr double kStartHeight = 25;  // the game view's camera: 25 m above the player (times metre())
constexpr double kStanding = 120;      // a teleport puts the player this far above the spot

}  // namespace

// ---- MapView ----

MapView::MapView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("mapView"));
    setMouseTracking(true);
    setMinimumSize(400, 300);
    setCursor(Qt::CrossCursor);
}

void MapView::setActors(std::vector<mmod::unreal::MapActor> actors) {
    actors_ = std::move(actors);
    setHighlight(highlight_);
    update();
}

void MapView::setPlayer(std::optional<mmod::unreal::Position> player) {
    player_ = player;
    update();
}

bool MapView::lit(const mmod::unreal::MapActor& a) const {
    return !highlight_.isEmpty() && (QString::fromStdString(a.name).contains(highlight_, Qt::CaseInsensitive) ||
                                     QString::fromStdString(a.class_name).contains(highlight_, Qt::CaseInsensitive));
}

void MapView::setHighlight(const QString& text) {
    highlight_ = text.trimmed();
    highlighted_ = 0;
    if (!highlight_.isEmpty()) {
        for (const auto& a : actors_) highlighted_ += lit(a) ? 1 : 0;
    }
    update();
}

QPointF MapView::toWorld(QPointF w) const {
    return {centerX_ + (w.x() - width() / 2.0) / scale_, centerY_ + (w.y() - height() / 2.0) / scale_};
}

QPointF MapView::toWidget(double x, double y) const {
    return {width() / 2.0 + (x - centerX_) * scale_, height() / 2.0 + (y - centerY_) * scale_};
}

void MapView::fitToActors() {
    if (actors_.empty()) {
        if (player_) centerOnPlayer();
        return;
    }
    std::vector<double> xs, ys;
    for (const auto& a : actors_) {
        xs.push_back(a.at.x);
        ys.push_back(a.at.y);
    }
    // Most of them: a few far-off actors (sky boxes, kill zones) would shrink everything else.
    const double x0 = percentile(xs, 0.03), x1 = percentile(xs, 0.97);
    const double y0 = percentile(ys, 0.03), y1 = percentile(ys, 0.97);
    centerX_ = (x0 + x1) / 2;
    centerY_ = (y0 + y1) / 2;
    const double spanX = std::max(x1 - x0, 10 * metre_), spanY = std::max(y1 - y0, 10 * metre_);
    scale_ = 0.9 * std::min(width() / spanX, height() / spanY);
    update();
}

void MapView::centerOnPlayer() {
    if (!player_) return;
    centerX_ = player_->x;
    centerY_ = player_->y;
    update();
}

void MapView::zoomBy(double factor) {
    scale_ = std::clamp(scale_ * factor, 1e-6, 5.0);
    update();
}

const mmod::unreal::MapActor* MapView::nearest(QPointF w, double maxPixels) const {
    const mmod::unreal::MapActor* best = nullptr;
    double bestDistance = maxPixels * maxPixels;
    for (const auto& a : actors_) {
        const QPointF p = toWidget(a.at.x, a.at.y);
        const double d = (p.x() - w.x()) * (p.x() - w.x()) + (p.y() - w.y()) * (p.y() - w.y());
        if (d < bestDistance) {
            bestDistance = d;
            best = &a;
        }
    }
    return best;
}

void MapView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(24, 27, 32));
    p.setRenderHint(QPainter::Antialiasing);
    // A grid every 10 m (or 100 m when zoomed out), so distances can be judged.
    double step = 10 * metre_;  // 10 m
    while (step * scale_ < 40) step *= 10;
    p.setPen(QColor(255, 255, 255, 18));
    const QPointF topLeft = toWorld({0, 0}), bottomRight = toWorld({double(width()), double(height())});
    for (double x = std::floor(topLeft.x() / step) * step; x <= bottomRight.x(); x += step) {
        const double wx = toWidget(x, 0).x();
        p.drawLine(QPointF(wx, 0), QPointF(wx, height()));
    }
    for (double y = std::floor(topLeft.y() / step) * step; y <= bottomRight.y(); y += step) {
        const double wy = toWidget(0, y).y();
        p.drawLine(QPointF(0, wy), QPointF(width(), wy));
    }
    p.setPen(Qt::NoPen);
    const double dot = std::clamp(scale_ * 1.2 * metre_, 1.5, 5.0);
    for (const auto& a : actors_) {
        const QPointF w = toWidget(a.at.x, a.at.y);
        if (w.x() < -10 || w.y() < -10 || w.x() > width() + 10 || w.y() > height() + 10) continue;
        const bool on = lit(a);
        p.setBrush(on ? QColor(255, 220, 60) : classColor(a.class_name));
        const double r = on ? dot + 2.5 : dot;
        p.drawEllipse(w, r, r);
    }
    // Where the player has been.
    if (trail_ && trail_->size() > 1) {
        QPolygonF line;
        for (const QPointF& t : *trail_) line << toWidget(t.x(), t.y());
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(235, 60, 60, 120), 2));
        p.drawPolyline(line);
    }
    // Saved spots.
    for (const auto& pin : pins_) {
        const QPointF w = toWidget(pin.at.x, pin.at.y);
        QPolygonF diamond;
        diamond << w + QPointF(0, -7) << w + QPointF(6, 0) << w + QPointF(0, 7) << w + QPointF(-6, 0);
        p.setPen(QPen(QColor(20, 20, 20), 1));
        p.setBrush(QColor(80, 200, 255));
        p.drawPolygon(diamond);
        p.setPen(QColor(220, 240, 255));
        p.drawText(w + QPointF(9, 4), pin.name);
    }
    if (player_) {
        const QPointF w = toWidget(player_->x, player_->y);
        p.setBrush(QColor(235, 60, 60));
        p.setPen(QPen(Qt::white, 2));
        p.drawEllipse(w, 7, 7);
    }
    // Scale bar.
    p.setPen(QColor(220, 220, 220));
    const double bar = step * scale_;
    p.drawLine(QPointF(12, height() - 14), QPointF(12 + bar, height() - 14));
    const double metres = step / metre_;
    p.drawText(QPointF(16 + bar, height() - 10), metres >= 1000 ? tr("%1 km").arg(metres / 1000) : tr("%1 m").arg(metres));
}

void MapView::wheelEvent(QWheelEvent* event) {
    const QPointF before = toWorld(event->position());
    zoomBy(std::pow(1.0015, event->angleDelta().y()));
    // Keep the point under the mouse where it is.
    const QPointF after = toWorld(event->position());
    centerX_ += before.x() - after.x();
    centerY_ += before.y() - after.y();
    update();
}

void MapView::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) dragFrom_ = event->position();
}

void MapView::mouseMoveEvent(QMouseEvent* event) {
    if (dragFrom_ && (event->buttons() & Qt::LeftButton)) {
        const QPointF d = event->position() - *dragFrom_;
        centerX_ -= d.x() / scale_;
        centerY_ -= d.y() / scale_;
        dragFrom_ = event->position();
        update();
        return;
    }
    const QPointF w = toWorld(event->position());
    QString text = tr("x %1, y %2").arg(w.x(), 0, 'f', 0).arg(w.y(), 0, 'f', 0);
    if (const auto* a = nearest(event->position(), 8)) {
        text += QStringLiteral("   ") + QString::fromStdString(a->name) +
                (a->class_name != a->name ? QStringLiteral(" (%1)").arg(QString::fromStdString(a->class_name)) : QString());
    }
    emit hovered(text);
}

void MapView::mouseReleaseEvent(QMouseEvent*) {
    dragFrom_.reset();
}

void MapView::setPins(std::vector<MapPin> pins) {
    pins_ = std::move(pins);
    update();
}

void MapView::setTrail(const std::vector<QPointF>* trail) {
    trail_ = trail;
    update();
}

void MapView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    for (int i = 0; i < static_cast<int>(pins_.size()); ++i) {
        const QPointF d = toWidget(pins_[i].at.x, pins_[i].at.y) - event->position();
        if (d.x() * d.x() + d.y() * d.y() <= 100) {  // on a pin: to that spot exactly
            emit pinRequested(i);
            return;
        }
    }
    const QPointF w = toWorld(event->position());
    emit goRequested(w.x(), w.y(), event->modifiers() & Qt::ShiftModifier);
}

// ---- GameView ----

GameView::GameView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("mapGameView"));
    setMinimumSize(400, 300);
    setCursor(Qt::CrossCursor);
}

void GameView::setFrame(const QImage& frame) {
    frame_ = frame;
    scaled_ = {};  // made again at the next paint, at the size it's shown
    update();
}

void GameView::setPlayerAt(std::optional<QPointF> where) {
    player_ = where;
    update();
}

void GameView::setPreview(QPointF shift, double zoom) {
    shift_ = shift;
    zoom_ = zoom;
    update();
}

QRectF GameView::pictureRect() const {
    if (frame_.isNull()) return rect();
    QSizeF size = frame_.size();
    size.scale(QSizeF(width(), height()), Qt::KeepAspectRatio);
    return {(width() - size.width()) / 2, (height() - size.height()) / 2, size.width(), size.height()};
}

QPointF GameView::toPicture(QPointF w) const {
    const QRectF r = pictureRect();
    const QPointF c = r.center();
    const QPointF in = c + (w - c - shift_) / zoom_;  // the preview undone
    return {(in.x() - r.left()) / r.width(), (in.y() - r.top()) / r.height()};
}

void GameView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(12, 13, 16));
    if (frame_.isNull()) {
        p.setPen(QColor(200, 200, 200));
        p.drawText(rect(), Qt::AlignCenter, tr("Waiting for the game's picture…"));
        return;
    }
    const QRectF r = pictureRect();
    // Scaled once per picture (and window size), then just placed: paints stay quick while the
    // picture slides along with the camera.
    const QSize size = r.size().toSize();
    if (scaled_.size() != size) scaled_ = QPixmap::fromImage(frame_.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    const QPointF c = r.center();
    p.translate(c + shift_);
    p.scale(zoom_, zoom_);
    p.translate(-c);
    if (zoom_ == 1) {
        p.drawPixmap(r.topLeft(), scaled_);
    } else {
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawPixmap(r, scaled_, QRectF(QPointF(), QSizeF(scaled_.size())));
    }
    if (player_) {
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF at(r.left() + player_->x() * r.width(), r.top() + player_->y() * r.height());
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(235, 60, 60), 3 / zoom_));
        p.drawEllipse(at, 9 / zoom_, 9 / zoom_);
        p.setPen(QPen(Qt::white, 1 / zoom_));
        p.drawEllipse(at, 11 / zoom_, 11 / zoom_);
    }
}

void GameView::wheelEvent(QWheelEvent* event) {
    emit wheeled(std::pow(1.0015, event->angleDelta().y()));
}

void GameView::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    dragFrom_ = event->position();
    dragging_ = false;
}

void GameView::mouseMoveEvent(QMouseEvent* event) {
    if (!dragFrom_ || !(event->buttons() & Qt::LeftButton)) return;
    const QPointF d = event->position() - *dragFrom_;
    if (!dragging_ && std::abs(d.x()) + std::abs(d.y()) < 6) return;  // not yet a drag (and not part of a double-click)
    if (!dragging_) emit dragStarted();
    dragging_ = true;
    const QRectF r = pictureRect();
    emit dragMoved(d.x() / (r.width() * zoom_), d.y() / (r.height() * zoom_));
}

void GameView::mouseReleaseEvent(QMouseEvent*) {
    dragFrom_.reset();
    dragging_ = false;
}

void GameView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    const QPointF at = toPicture(event->position());
    if (at.x() < 0 || at.x() > 1 || at.y() < 0 || at.y() > 1) return;
    emit picked(at.x(), at.y());
}

// ---- MapDialog ----

MapDialog::MapDialog(Hooks hooks, QWidget* parent) : QDialog(parent), hooks_(std::move(hooks)) {
    setObjectName(QStringLiteral("mapDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Map"));
    auto* layout = new QVBoxLayout(this);
    auto* top = new QHBoxLayout;
    find_ = new QLineEdit;
    find_->setObjectName(QStringLiteral("mapFind"));
    find_->setPlaceholderText(tr("Highlight, e.g. Item, Door, Chest"));
    find_->setClearButtonEnabled(true);
    gameButton_ = new QPushButton(tr("Game view"));
    gameButton_->setObjectName(QStringLiteral("mapGameViewButton"));
    gameButton_->setCheckable(true);
    gameButton_->setToolTip(tr("The game's own picture from above: MMOD puts a camera over you looking down, and the "
                               "game draws its picture for MMOD (your own view doesn't change). Double-click to go there."));
    gameButton_->setEnabled(hooks_.cameraOn && hooks_.frame && hooks_.pick);
    effectsBox_ = new QCheckBox(tr("Effects"));
    effectsBox_->setObjectName(QStringLiteral("mapEffects"));
    effectsBox_->setChecked(true);
    effectsBox_->setToolTip(tr("The game as it looks. Untick for the plain map: without fog, shadows, night and other "
                               "effects (Unreal: only the surfaces' own colours; Unity: lit evenly). In the map's pictures "
                               "only: the game itself doesn't change."));
    followBox_ = new QCheckBox(tr("Follow"));
    followBox_->setObjectName(QStringLiteral("mapFollow"));
    followBox_->setChecked(true);
    followBox_->setToolTip(tr("The camera stays above you as you move (dragging the picture stops it; Me starts it again)"));
    effectsBox_->setVisible(false);
    followBox_->setVisible(false);
    auto* zoomIn = new QPushButton(tr("+"));
    zoomIn->setObjectName(QStringLiteral("mapZoomIn"));
    zoomIn->setToolTip(tr("Zoom in (the game view: the camera lower)"));
    auto* zoomOut = new QPushButton(tr("−"));
    zoomOut->setObjectName(QStringLiteral("mapZoomOut"));
    zoomOut->setToolTip(tr("Zoom out (the game view: the camera higher)"));
    for (auto* b : {zoomIn, zoomOut}) b->setFixedWidth(b->fontMetrics().height() * 2);
    auto* me = new QPushButton(tr("Me"));
    me->setToolTip(tr("Center on the player"));
    auto* all = new QPushButton(tr("Fit"));
    all->setToolTip(tr("Show most of the world"));
    auto* refresh = new QPushButton(tr("Refresh"));
    refresh->setToolTip(tr("Read the world's actors again (after loading another area)"));
    top->addWidget(find_, 1);
    top->addWidget(gameButton_);
    top->addWidget(effectsBox_);
    top->addWidget(followBox_);
    top->addWidget(zoomIn);
    top->addWidget(zoomOut);
    top->addWidget(me);
    top->addWidget(all);
    top->addWidget(refresh);
    layout->addLayout(top);
    pages_ = new QStackedWidget;
    view_ = new MapView;
    view_->setUnitsPerMetre(hooks_.unitsPerMetre);
    game_ = new GameView;
    pages_->addWidget(view_);
    pages_->addWidget(game_);
    // Beside the map: what's near the player, nearest first (double-click to go next to it).
    auto* side = new QWidget;
    auto* sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);
    auto* nearbyLabel = new QLabel(tr("Nearby (double-click to go there):"));
    nearby_ = new QListWidget;
    nearby_->setObjectName(QStringLiteral("mapNearby"));
    nearby_->setToolTip(tr("The world's objects nearest to you first (the Highlight box narrows them). Double-click one to "
                           "go next to it."));
    trailBox_ = new QCheckBox(tr("Show my trail"));
    trailBox_->setObjectName(QStringLiteral("mapTrail"));
    trailBox_->setChecked(true);
    trailBox_->setToolTip(tr("A line where you've been since the map opened (untick to clear it)"));
    sideLayout->addWidget(nearbyLabel);
    sideLayout->addWidget(nearby_, 1);
    sideLayout->addWidget(trailBox_);
    auto* split = new QSplitter;
    split->addWidget(pages_);
    split->addWidget(side);
    split->setStretchFactor(0, 4);
    split->setStretchFactor(1, 1);
    layout->addWidget(split, 1);
    view_->setTrail(&trail_);
    connect(trailBox_, &QCheckBox::toggled, this, [this](bool on) {
        if (!on) trail_.clear();
        view_->setTrail(on ? &trail_ : nullptr);
    });
    connect(nearby_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        // Next to it (a metre and a half toward the player), on the ground there.
        const double x = item->data(Qt::UserRole).toDouble(), y = item->data(Qt::UserRole + 1).toDouble();
        double tx = x, ty = y;
        if (player_) {
            const double dx = player_->x - x, dy = player_->y - y, len = std::hypot(dx, dy);
            if (len > 1) {
                tx += dx / len * 1.5 * metre();
                ty += dy / len * 1.5 * metre();
            }
        }
        QString error;
        if (!goTo(tx, ty, false, &error)) status_->setText(error);
    });
    nearbyTimer_ = new QTimer(this);
    connect(nearbyTimer_, &QTimer::timeout, this, &MapDialog::fillNearby);
    nearbyTimer_->start(1000);
    connect(view_, &MapView::pinRequested, this, [this](int i) {
        if (i < 0 || i >= static_cast<int>(pins_.size())) return;
        QString why;
        if (!hooks_.teleport(pins_[i].at, &why)) {
            status_->setText(tr("Didn't go: %1").arg(why));
            return;
        }
        player_ = hooks_.player();
        view_->setPlayer(player_);
        status_->setText(tr("Went to %1.").arg(pins_[i].name));
    });
    if (hooks_.pins) {
        pins_ = hooks_.pins();
        view_->setPins(pins_);
    }
    hover_ = new QLabel;
    hover_->setObjectName(QStringLiteral("mapHover"));
    status_ = new QLabel(tr("Double-click to go there (onto the ground); Shift+double-click keeps your height. Wheel "
                            "zooms, drag to move."));
    status_->setObjectName(QStringLiteral("mapStatus"));
    status_->setWordWrap(true);
    layout->addWidget(hover_);
    layout->addWidget(status_);

    connect(find_, &QLineEdit::textChanged, this, [this](const QString& text) {
        view_->setHighlight(text);
        if (!text.trimmed().isEmpty()) status_->setText(tr("%n match(es), in yellow.", nullptr, view_->highlighted()));
    });
    connect(gameButton_, &QPushButton::clicked, this, [this](bool on) {
        QString error;
        if (!setGameView(on, &error)) status_->setText(error);
    });
    connect(effectsBox_, &QCheckBox::toggled, this, [this](bool on) { setLook({on}); });
    connect(followBox_, &QCheckBox::toggled, this, [this](bool on) {
        if (on) follow();
    });
    connect(zoomIn, &QPushButton::clicked, this, [this] { zoomBy(1.5); });
    connect(zoomOut, &QPushButton::clicked, this, [this] { zoomBy(1 / 1.5); });
    connect(me, &QPushButton::clicked, this, [this] {
        view_->centerOnPlayer();
        if (camera_) setFollow(true);
    });
    connect(all, &QPushButton::clicked, view_, &MapView::fitToActors);
    connect(refresh, &QPushButton::clicked, this, &MapDialog::reload);
    connect(view_, &MapView::hovered, hover_, &QLabel::setText);
    connect(view_, &MapView::goRequested, this, [this](double x, double y, bool keepHeight) {
        QString error;
        if (!goTo(x, y, keepHeight, &error)) status_->setText(error);
    });
    connect(game_, &GameView::picked, this, [this](double u, double v) {
        QString error;
        if (!goToPicked(u, v, &error)) status_->setText(error);
    });
    connect(game_, &GameView::wheeled, this, &MapDialog::zoomBy);
    connect(game_, &GameView::dragStarted, this, [this] {
        dragStart_ = camera_;
        followBox_->setChecked(false);  // looking somewhere else now
    });
    connect(game_, &GameView::dragMoved, this, [this](double du, double dv) {
        if (!camera_ || !dragStart_) return;
        // The camera goes along as the mouse moves: 90° across, the picture is twice the camera's
        // height above the ground (the player's level) wide.
        const double ground = player_ ? player_->z : dragStart_->z - kStartHeight * metre();
        const double across = 2 * std::max(dragStart_->z - ground, metre());
        const double aspect = game_->frame().isNull() ? 16.0 / 9 : double(game_->frame().width()) / game_->frame().height();
        setCameraTarget({dragStart_->x - du * across, dragStart_->y - dv * across / aspect, dragStart_->z});
    });
    // The camera's place is sent to the game at most about thirty times a second.
    sync_ = new QTimer(this);
    sync_->setSingleShot(true);
    sync_->setInterval(30);
    connect(sync_, &QTimer::timeout, this, &MapDialog::syncCamera);

    loader_ = new QFutureWatcher<std::vector<mmod::unreal::MapActor>>(this);
    connect(loader_, &QFutureWatcher<std::vector<mmod::unreal::MapActor>>::finished, this, [this] {
        loading_ = false;
        const bool first = view_->actors().empty();
        view_->setActors(loader_->result());
        if (first) view_->fitToActors();
        if (camera_) return;
        status_->setText(view_->actors().empty()
                             ? tr("No actors with a place were found (is a level loaded?).")
                             : tr("%n actor(s). Double-click to go there (onto the ground); Shift+double-click keeps "
                                  "your height.",
                                  nullptr, static_cast<int>(view_->actors().size())));
    });
    grabber_ = new QFutureWatcher<Picture>(this);
    connect(grabber_, &QFutureWatcher<Picture>::finished, this, [this] {
        if (!camera_) return;
        const Picture picture = grabber_->result();
        if (picture.image.isNull()) return;
        game_->setFrame(picture.image);
        frameCamera_ = picture.from ? picture.from : grabCamera_;
        updatePreview();  // none, if the picture is from where the camera is now
        showPlayerInPicture();
    });
    // New pictures: soon after the camera moves or the look changes, otherwise once a second (each
    // one holds the game up for a moment while it saves the picture: never more than three a second).
    frames_ = new QTimer(this);
    frames_->setInterval(20);
    connect(frames_, &QTimer::timeout, this, [this] { grabFrame(); });
    follow_ = new QTimer(this);
    connect(follow_, &QTimer::timeout, this, [this] {
        player_ = hooks_.player();
        view_->setPlayer(player_);
        // The trail: a point each time the player is a metre from the last one.
        if (player_ && trailBox_->isChecked() &&
            (trail_.empty() || std::hypot(trail_.back().x() - player_->x, trail_.back().y() - player_->y) > metre())) {
            trail_.emplace_back(player_->x, player_->y);
            if (trail_.size() > 5000) trail_.erase(trail_.begin(), trail_.begin() + 1000);
        }
        if (camera_ && followBox_->isChecked()) follow();
        showPlayerInPicture();
    });
    follow_->start(16);  // the player's place read about sixty times a second (from memory)
    player_ = hooks_.player();
    view_->setPlayer(player_);
    resize(1000, 700);
    QTimer::singleShot(0, this, &MapDialog::reload);
}

void MapDialog::fillNearby() {
    if (!player_ || !nearby_->isVisible()) return;
    struct Near {
        double distance;
        const mmod::unreal::MapActor* actor;
    };
    std::vector<Near> near;
    const QString filter = find_->text().trimmed();
    for (const auto& a : view_->actors()) {
        if (!filter.isEmpty() && !QString::fromStdString(a.name).contains(filter, Qt::CaseInsensitive) &&
            !QString::fromStdString(a.class_name).contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        near.push_back({std::hypot(a.at.x - player_->x, a.at.y - player_->y, a.at.z - player_->z), &a});
    }
    const std::size_t shown = std::min<std::size_t>(near.size(), 100);
    std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(shown), near.end(),
                      [](const Near& a, const Near& b) { return a.distance < b.distance; });
    const QString selected = nearby_->currentItem() ? nearby_->currentItem()->text().section(QStringLiteral("  "), 0, 0) : QString();
    nearby_->clear();
    for (std::size_t i = 0; i < shown; ++i) {
        const auto& a = *near[i].actor;
        const QString name = QString::fromStdString(a.name);
        auto* item = new QListWidgetItem(QStringLiteral("%1  %2 m").arg(name).arg(near[i].distance / metre(), 0, 'f', 0));
        item->setToolTip(QString::fromStdString(a.class_name));
        item->setData(Qt::UserRole, a.at.x);
        item->setData(Qt::UserRole + 1, a.at.y);
        nearby_->addItem(item);
        if (name == selected) nearby_->setCurrentItem(item);
    }
}

MapDialog::~MapDialog() {
    if (grabber_) grabber_->waitForFinished();
    if (camera_ && hooks_.cameraOff) hooks_.cameraOff();
    waitForLoad();
}

void MapDialog::closeEvent(QCloseEvent* event) {
    setGameView(false);
    QDialog::closeEvent(event);
}

void MapDialog::waitForLoad() {
    if (loader_) loader_->waitForFinished();
}

void MapDialog::reload() {
    if (loading_) return;
    loading_ = true;
    status_->setText(tr("Reading the world's actors…"));
    loader_->setFuture(QtConcurrent::run(hooks_.actors));
}

void MapDialog::setLook(Look look) {
    look_ = look;
    effectsBox_->setChecked(look.effects);
    stale_ = true;
}

void MapDialog::setFollow(bool on) {
    followBox_->setChecked(on);
    if (on) follow();
}

bool MapDialog::following() const {
    return followBox_->isChecked();
}

void MapDialog::follow() {
    if (!camera_ || !player_ || game_->dragging()) return;
    // Over the player as they move: the picture shown slides along every tick (smoothly), the
    // game's camera follows at most about thirty times a second, and a new picture after it.
    const double dx = player_->x - camera_->x, dy = player_->y - camera_->y;
    if (dx * dx + dy * dy < 1.0) return;
    setCameraTarget({player_->x, player_->y, camera_->z});
}

void MapDialog::updatePreview() {
    if (!camera_ || !frameCamera_ || game_->frame().isNull()) {
        game_->setPreview({}, 1);
        return;
    }
    // The picture was taken from frameCamera_; the camera is at camera_ now (and the wheel may want
    // it nearer still): move and scale the picture to match until the next one comes.
    const double ground = player_ ? player_->z : frameCamera_->z - kStartHeight * metre();
    const double aboveThen = std::max(frameCamera_->z - ground, 1.0);
    const double aboveNow = std::max(camera_->z - ground, 1.0);
    const double zoom = aboveThen / aboveNow;
    const double perUnit = game_->pictureRect().width() / (2 * aboveThen) * zoom;  // pixels per world unit
    game_->setPreview(QPointF(-(camera_->x - frameCamera_->x) * perUnit, -(camera_->y - frameCamera_->y) * perUnit), zoom);
}

void MapDialog::zoomBy(double factor) {
    if (!camera_) {
        view_->zoomBy(factor);
        return;
    }
    // The camera nearer to the player or further away (between 3 m and 2 km above them).
    const double ground = player_ ? player_->z : camera_->z - kStartHeight * metre();
    const double above = std::clamp((camera_->z - ground) / factor, 3 * metre(), 2000 * metre());
    setCameraTarget({camera_->x, camera_->y, ground + above});
}

void MapDialog::setCameraTarget(const mmod::unreal::Position& to) {
    // Where the camera should be: the picture shown moves there at once, the game's camera follows.
    camera_ = to;
    updatePreview();
    if (!sync_->isActive()) sync_->start();
}

void MapDialog::syncCamera() {
    if (!camera_ || (sentCamera_ && sentCamera_->x == camera_->x && sentCamera_->y == camera_->y && sentCamera_->z == camera_->z)) {
        return;
    }
    if (hooks_.aim) {
        hooks_.aim(*camera_);  // the picture thread moves it, just before its next picture
    } else {
        QString error;
        if (!hooks_.cameraOn(*camera_, {}, &error)) {
            status_->setText(error);
            return;
        }
    }
    sentCamera_ = camera_;
    stale_ = true;
    grabFrame();
}

bool MapDialog::setGameView(bool on, QString* error) {
    if (!on) {
        if (camera_) {
            camera_.reset();
            sentCamera_.reset();
            frames_->stop();
            sync_->stop();
            grabber_->waitForFinished();  // no picture being taken while the camera goes
            if (hooks_.cameraOff) hooks_.cameraOff();
        }
        gameButton_->setChecked(false);
        effectsBox_->setVisible(false);
        followBox_->setVisible(false);
        pages_->setCurrentWidget(view_);
        return true;
    }
    if (!hooks_.cameraOn || !hooks_.frame || !hooks_.pick) {
        if (error) *error = tr("The game view isn't available here.");
        gameButton_->setChecked(false);
        return false;
    }
    player_ = hooks_.player();
    if (!player_) {
        if (error) *error = tr("There's no player right now.");
        gameButton_->setChecked(false);
        return false;
    }
    QString why;
    const mmod::unreal::Position at{player_->x, player_->y, player_->z + kStartHeight * metre()};
    // Pictures in the view's proportions, at most 800 across (bigger ones hold the game up longer).
    const QSize area = pages_->size().isEmpty() ? QSize(16, 9) : pages_->size();
    const int across = std::min(800, std::max(320, area.width()));
    const QSize picture(across, std::max(180, across * area.height() / std::max(area.width(), 1)));
    if (!hooks_.cameraOn(at, picture, &why)) {
        if (error) *error = tr("No game view: %1").arg(why);
        gameButton_->setChecked(false);
        return false;
    }
    camera_ = at;
    sentCamera_ = at;
    frameCamera_.reset();
    gameButton_->setChecked(true);
    effectsBox_->setVisible(hooks_.effectsSwitch);
    followBox_->setVisible(true);
    pages_->setCurrentWidget(game_);
    game_->setFrame({});
    game_->setPreview({}, 1);
    stale_ = true;
    frames_->start();
    grabFrame(true);
    status_->setText(tr("The game's picture from a camera above you (your own view doesn't change). Double-click to go "
                        "there; drag to move the camera, the wheel or +/− to raise and lower it."));
    return true;
}

void MapDialog::grabFrame(bool now) {
    if (!camera_ || grabber_->isRunning()) return;
    const qint64 time = QDateTime::currentMSecsSinceEpoch();
    // Live pictures cost the game next to nothing: one after another. Saved ones hold it up: at most
    // three a second while things move, otherwise one a second.
    const bool live = hooks_.live && hooks_.live();
    if (!now && !live && (stale_ ? time - lastPicture_ < 330 : time - lastPicture_ < 1000)) return;
    if (!now && live && time - lastPicture_ < 33) return;  // about thirty a second
    stale_ = false;
    lastPicture_ = time;
    grabCamera_ = sentCamera_;
    ++pictures_;
    grabber_->setFuture(QtConcurrent::run(hooks_.frame, look_));
}

void MapDialog::showPlayerInPicture() {
    const auto& from = frameCamera_;
    if (!from || !player_ || game_->frame().isNull()) {
        game_->setPlayerAt(std::nullopt);
        return;
    }
    // Where the player is in the picture shown (90° across, +X right, +Y down).
    const double above = from->z - player_->z;
    if (above <= 1) {
        game_->setPlayerAt(std::nullopt);
        return;
    }
    const double aspect = double(game_->frame().width()) / game_->frame().height();
    const double u = 0.5 + (player_->x - from->x) / (2 * above);
    const double v = 0.5 + (player_->y - from->y) * aspect / (2 * above);
    game_->setPlayerAt(u >= 0 && u <= 1 && v >= 0 && v <= 1 ? std::optional<QPointF>(QPointF(u, v)) : std::nullopt);
}

bool MapDialog::goToPicked(double u, double v, QString* error) {
    if (!camera_ || !frameCamera_) {
        if (error) *error = tr("There's no picture to go by yet.");
        return false;
    }
    const double aspect = game_->frame().isNull() ? 16.0 / 9 : double(game_->frame().width()) / game_->frame().height();
    QString why;
    const auto hit = hooks_.pick(u, v, aspect, *frameCamera_, &why);
    if (!hit) {
        if (error) *error = tr("Didn't go: %1").arg(why);
        return false;
    }
    const mmod::unreal::Position to{hit->x, hit->y, hit->z + kStanding / 100 * metre()};
    if (!hooks_.teleport(to, &why)) {
        if (error) *error = tr("Didn't go: %1").arg(why);
        return false;
    }
    player_ = hooks_.player();
    view_->setPlayer(player_);
    showPlayerInPicture();
    status_->setText(tr("Went to %1, %2 (height %3).").arg(to.x, 0, 'f', 0).arg(to.y, 0, 'f', 0).arg(to.z, 0, 'f', 0));
    return true;
}

bool MapDialog::goTo(double x, double y, bool keepHeight, QString* error) {
    const auto player = hooks_.player();
    if (!player) {
        if (error) *error = tr("There's no player right now.");
        return false;
    }
    mmod::unreal::Position to{x, y, player->z};
    if (!keepHeight) {
        // The ground there: a ray from well above the highest thing nearby down to well below.
        double top = player->z;
        double bottom = player->z;
        for (const auto& a : view_->actors()) {
            if (std::abs(a.at.x - x) < 30 * metre() && std::abs(a.at.y - y) < 30 * metre()) {
                top = std::max(top, a.at.z);
                bottom = std::min(bottom, a.at.z);
            }
        }
        QString why;
        std::optional<double> ground;
        // Indoors or underground (something solid well above the player's head), the floor at the
        // player's level is meant, not the roof: look down from there first.
        QString ignored;
        const double up = 50 * metre(), down = 200 * metre();
        const auto overPlayer = hooks_.ground(player->x, player->y, top + up, bottom - down, &ignored);
        if (overPlayer && *overPlayer > player->z + 3 * metre()) {
            ground = hooks_.ground(x, y, player->z + 1.5 * metre(), bottom - down, &why);
        }
        if (!ground) ground = hooks_.ground(x, y, top + up, bottom - down, &why);
        if (!ground) {
            if (error) *error = tr("Didn't go: %1 (Shift+double-click goes there at your height.)").arg(why);
            return false;
        }
        to.z = *ground + kStanding / 100 * metre();  // standing on it, not in it
    }
    QString why;
    if (!hooks_.teleport(to, &why)) {
        if (error) *error = tr("Didn't go: %1").arg(why);
        return false;
    }
    player_ = hooks_.player();
    view_->setPlayer(player_);
    status_->setText(tr("Went to %1, %2 (height %3).").arg(to.x, 0, 'f', 0).arg(to.y, 0, 'f', 0).arg(to.z, 0, 'f', 0));
    return true;
}

}  // namespace mmod::app
