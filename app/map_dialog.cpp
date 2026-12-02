#include "map_dialog.hpp"

#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <numbers>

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

struct Vec {
    double x = 0, y = 0, z = 0;
    Vec operator+(const Vec& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec operator-(const Vec& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec operator*(double k) const { return {x * k, y * k, z * k}; }
    double dot(const Vec& o) const { return x * o.x + y * o.y + z * o.z; }
    Vec cross(const Vec& o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
    Vec unit() const {
        const double n = std::sqrt(dot(*this));
        return n > 0 ? *this * (1 / n) : *this;
    }
};

double radians(double degrees) {
    return degrees * std::numbers::pi / 180;
}

}  // namespace

// The 3D view's camera: at `distance` from the view's centre, turned by yaw and tilted down by
// pitch; at the centre's distance one world unit is scale_ pixels.
struct MapView::Camera {
    Vec eye, forward, right, up;
    double focal = 1, distance = 1, width = 1, height = 1;

    // Camera space: across, up, depth.
    Vec toCamera(const Vec& p) const {
        const Vec d = p - eye;
        return {d.dot(right), d.dot(up), d.dot(forward)};
    }
    QPointF screen(const Vec& c) const {
        return {width / 2 + focal * c.x / c.z, height / 2 - focal * c.y / c.z};
    }
    double nearest() const { return distance * 0.01; }
};

MapView::Camera MapView::camera() const {
    Camera c;
    c.width = std::max(width(), 1);
    c.height = std::max(height(), 1);
    c.focal = c.height / (2 * std::tan(radians(30)));  // a 60° view
    c.distance = c.focal / scale_;
    const double p = radians(pitch_), y = radians(yaw_);
    const Vec out{-std::cos(p) * std::sin(y), std::cos(p) * std::cos(y), std::sin(p)};  // from the centre to the eye
    c.eye = Vec{centerX_, centerY_, centerZ_} + out * c.distance;
    c.forward = (out * -1).unit();
    c.right = Vec{0, 0, 1}.cross(c.forward).unit();
    c.up = c.forward.cross(c.right).unit();
    return c;
}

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
    if (!perspective_) {
        return {centerX_ + (w.x() - width() / 2.0) / scale_, centerY_ + (w.y() - height() / 2.0) / scale_};
    }
    // Where the ray through that pixel meets the level of the view's centre.
    const Camera c = camera();
    const Vec ray = c.forward + c.right * ((w.x() - c.width / 2) / c.focal) + c.up * ((c.height / 2 - w.y()) / c.focal);
    if (ray.z >= -1e-6) {  // at or above the horizon: as far as the view goes, that way
        const Vec flat = Vec{ray.x, ray.y, 0}.unit() * (c.distance * 20);
        return {c.eye.x + flat.x, c.eye.y + flat.y};
    }
    const double t = std::min((centerZ_ - c.eye.z) / ray.z, c.distance * 20);
    return {c.eye.x + ray.x * t, c.eye.y + ray.y * t};
}

std::optional<QPointF> MapView::toWidget(double x, double y, double z) const {
    if (!perspective_) return toWidget(x, y);
    const Camera c = camera();
    const Vec cam = c.toCamera({x, y, z});
    if (cam.z < c.nearest()) return std::nullopt;
    return c.screen(cam);
}

QPointF MapView::toWidget(double x, double y) const {
    if (perspective_) return toWidget(x, y, centerZ_).value_or(QPointF(-1e6, -1e6));
    return {width() / 2.0 + (x - centerX_) * scale_, height() / 2.0 + (y - centerY_) * scale_};
}

void MapView::fitToActors() {
    if (actors_.empty()) {
        if (player_) centerOnPlayer();
        return;
    }
    std::vector<double> xs, ys, zs;
    for (const auto& a : actors_) {
        xs.push_back(a.at.x);
        ys.push_back(a.at.y);
        zs.push_back(a.at.z);
    }
    // Most of them: a few far-off actors (sky boxes, kill zones) would shrink everything else.
    const double x0 = percentile(xs, 0.03), x1 = percentile(xs, 0.97);
    const double y0 = percentile(ys, 0.03), y1 = percentile(ys, 0.97);
    centerX_ = (x0 + x1) / 2;
    centerY_ = (y0 + y1) / 2;
    centerZ_ = percentile(zs, 0.5);
    const double spanX = std::max(x1 - x0, 1000.0), spanY = std::max(y1 - y0, 1000.0);
    scale_ = 0.9 * std::min(width() / spanX, height() / spanY);
    update();
}

void MapView::centerOnPlayer() {
    if (!player_) return;
    centerX_ = player_->x;
    centerY_ = player_->y;
    centerZ_ = player_->z;
    update();
}

void MapView::zoomBy(double factor) {
    scale_ = std::clamp(scale_ * factor, 1e-6, 5.0);
    update();
}

void MapView::setPerspective(bool on) {
    if (on == perspective_) return;
    perspective_ = on;
    if (on) centerZ_ = player_ ? player_->z : centerZ_;
    update();
}

void MapView::setAngles(double yawDegrees, double pitchDegrees) {
    yaw_ = std::fmod(yawDegrees, 360.0);
    pitch_ = std::clamp(pitchDegrees, 15.0, 89.0);
    update();
}

const mmod::unreal::MapActor* MapView::nearest(QPointF w, double maxPixels) const {
    const mmod::unreal::MapActor* best = nullptr;
    double bestDistance = maxPixels * maxPixels;
    for (const auto& a : actors_) {
        const auto p = toWidget(a.at.x, a.at.y, a.at.z);
        if (!p) continue;
        const double d = (p->x() - w.x()) * (p->x() - w.x()) + (p->y() - w.y()) * (p->y() - w.y());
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
    double step = 1000;  // centimetres
    while (step * scale_ < 40) step *= 10;
    if (perspective_) {
        paint3d(p, step);
    } else {
        paintTop(p, step);
    }
}

void MapView::paintTop(QPainter& p, double step) {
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
    const double dot = std::clamp(scale_ * 120, 1.5, 5.0);
    for (const auto& a : actors_) {
        const QPointF w = toWidget(a.at.x, a.at.y);
        if (w.x() < -10 || w.y() < -10 || w.x() > width() + 10 || w.y() > height() + 10) continue;
        const bool on = lit(a);
        p.setBrush(on ? QColor(255, 220, 60) : classColor(a.class_name));
        const double r = on ? dot + 2.5 : dot;
        p.drawEllipse(w, r, r);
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
    p.drawText(QPointF(16 + bar, height() - 10), step >= 100000 ? tr("%1 km").arg(step / 100000) : tr("%1 m").arg(step / 100));
}

void MapView::paint3d(QPainter& p, double step) {
    const Camera c = camera();
    // The grid on the level of the view's centre, its lines cut where they pass behind the camera.
    auto segment = [&](const Vec& a, const Vec& b) {
        Vec ca = c.toCamera(a), cb = c.toCamera(b);
        const double n = c.nearest();
        if (ca.z < n && cb.z < n) return;
        if (ca.z < n) ca = ca + (cb - ca) * ((n - ca.z) / (cb.z - ca.z));
        if (cb.z < n) cb = cb + (ca - cb) * ((n - cb.z) / (ca.z - cb.z));
        p.drawLine(c.screen(ca), c.screen(cb));
    };
    const int lines = 30;
    const double gx = std::floor(centerX_ / step) * step, gy = std::floor(centerY_ / step) * step;
    const double reach = lines * step;
    p.setPen(QColor(255, 255, 255, 22));
    for (int i = -lines; i <= lines; ++i) {
        segment({gx + i * step, gy - reach, centerZ_}, {gx + i * step, gy + reach, centerZ_});
        segment({gx - reach, gy + i * step, centerZ_}, {gx + reach, gy + i * step, centerZ_});
    }
    // The actors, the furthest first, smaller with distance.
    struct Drawn {
        QPointF at;
        double depth;
        const mmod::unreal::MapActor* actor;
    };
    std::vector<Drawn> drawn;
    drawn.reserve(actors_.size());
    for (const auto& a : actors_) {
        const Vec cam = c.toCamera({a.at.x, a.at.y, a.at.z});
        if (cam.z < c.nearest()) continue;
        const QPointF w = c.screen(cam);
        if (w.x() < -20 || w.y() < -20 || w.x() > width() + 20 || w.y() > height() + 20) continue;
        drawn.push_back({w, cam.z, &a});
    }
    std::sort(drawn.begin(), drawn.end(), [](const Drawn& a, const Drawn& b) { return a.depth > b.depth; });
    const double dot = std::clamp(scale_ * 120, 1.5, 5.0);
    for (const auto& d : drawn) {
        const bool on = lit(*d.actor);
        const double r = std::clamp((on ? dot + 2.5 : dot) * c.distance / d.depth, 1.0, 9.0);
        if (on) {
            // A stem down (or up) to the grid shows how high it is.
            p.setPen(QColor(255, 220, 60, 120));
            if (const auto foot = toWidget(d.actor->at.x, d.actor->at.y, centerZ_)) p.drawLine(d.at, *foot);
        }
        p.setPen(Qt::NoPen);
        QColor color = on ? QColor(255, 220, 60) : classColor(d.actor->class_name);
        color.setAlphaF(std::clamp(1.6 - d.depth / (c.distance * 3), 0.35, 1.0));  // fading into the distance
        p.setBrush(color);
        p.drawEllipse(d.at, r, r);
    }
    if (player_) {
        if (const auto w = toWidget(player_->x, player_->y, player_->z)) {
            if (const auto foot = toWidget(player_->x, player_->y, centerZ_)) {
                p.setPen(QPen(QColor(235, 60, 60, 160), 2));
                p.drawLine(*w, *foot);
            }
            p.setBrush(QColor(235, 60, 60));
            p.setPen(QPen(Qt::white, 2));
            p.drawEllipse(*w, 7, 7);
        }
    }
    p.setPen(QColor(200, 200, 200));
    p.drawText(QPointF(12, height() - 10), tr("3D: right-drag to turn and tilt, drag to move, wheel or +/- to zoom"));
}

void MapView::wheelEvent(QWheelEvent* event) {
    const double factor = std::pow(1.0015, event->angleDelta().y());
    if (perspective_) {
        zoomBy(factor);
        return;
    }
    const QPointF before = toWorld(event->position());
    zoomBy(factor);
    // Keep the point under the mouse where it is.
    const QPointF after = toWorld(event->position());
    centerX_ += before.x() - after.x();
    centerY_ += before.y() - after.y();
    update();
}

void MapView::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) {
        dragFrom_ = event->position();
        turning_ = perspective_ && (event->button() == Qt::RightButton || (event->modifiers() & Qt::ControlModifier));
    }
}

void MapView::mouseMoveEvent(QMouseEvent* event) {
    if (dragFrom_ && (event->buttons() & (Qt::LeftButton | Qt::RightButton))) {
        const QPointF d = event->position() - *dragFrom_;
        dragFrom_ = event->position();
        if (turning_) {
            setAngles(yaw_ + d.x() * 0.4, pitch_ + d.y() * 0.3);
            return;
        }
        if (event->buttons() & Qt::LeftButton) {
            if (perspective_) {
                // Along the ground, as the view is turned.
                const Camera c = camera();
                const Vec right = Vec{c.right.x, c.right.y, 0}.unit();
                const Vec ahead = Vec{c.forward.x, c.forward.y, 0}.unit();
                const Vec move = right * (-d.x() / scale_) + ahead * (d.y() / (scale_ * std::sin(radians(pitch_))));
                centerX_ += move.x;
                centerY_ += move.y;
            } else {
                centerX_ -= d.x() / scale_;
                centerY_ -= d.y() / scale_;
            }
            update();
        }
        return;
    }
    QString text;
    if (!perspective_) {
        const QPointF w = toWorld(event->position());
        text = tr("x %1, y %2").arg(w.x(), 0, 'f', 0).arg(w.y(), 0, 'f', 0);
    }
    if (const auto* a = nearest(event->position(), 8)) {
        if (perspective_) text = tr("x %1, y %2, height %3").arg(a->at.x, 0, 'f', 0).arg(a->at.y, 0, 'f', 0).arg(a->at.z, 0, 'f', 0);
        text += QStringLiteral("   ") + QString::fromStdString(a->name) +
                (a->class_name != a->name ? QStringLiteral(" (%1)").arg(QString::fromStdString(a->class_name)) : QString());
    }
    emit hovered(text);
}

void MapView::mouseReleaseEvent(QMouseEvent*) {
    dragFrom_.reset();
    turning_ = false;
}

void MapView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    QPointF w = toWorld(event->position());
    // In 3D a click on a dot means that thing (the ground under the cursor may be far behind it).
    if (perspective_) {
        if (const auto* a = nearest(event->position(), 10)) w = {a->at.x, a->at.y};
    }
    emit goRequested(w.x(), w.y(), event->modifiers() & Qt::ShiftModifier);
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
    threeD_ = new QPushButton(tr("3D"));
    threeD_->setObjectName(QStringLiteral("map3d"));
    threeD_->setCheckable(true);
    threeD_->setToolTip(tr("Switch between the flat map and a 3D view from above at an angle (right-drag to turn it)"));
    auto* zoomIn = new QPushButton(tr("+"));
    zoomIn->setObjectName(QStringLiteral("mapZoomIn"));
    zoomIn->setToolTip(tr("Zoom in"));
    auto* zoomOut = new QPushButton(tr("−"));
    zoomOut->setObjectName(QStringLiteral("mapZoomOut"));
    zoomOut->setToolTip(tr("Zoom out"));
    for (auto* b : {zoomIn, zoomOut}) b->setFixedWidth(b->fontMetrics().height() * 2);
    auto* me = new QPushButton(tr("Me"));
    me->setToolTip(tr("Center on the player"));
    auto* all = new QPushButton(tr("Fit"));
    all->setToolTip(tr("Show most of the world"));
    auto* refresh = new QPushButton(tr("Refresh"));
    refresh->setToolTip(tr("Read the world's actors again (after loading another area)"));
    top->addWidget(find_, 1);
    top->addWidget(threeD_);
    top->addWidget(zoomIn);
    top->addWidget(zoomOut);
    top->addWidget(me);
    top->addWidget(all);
    top->addWidget(refresh);
    layout->addLayout(top);
    view_ = new MapView;
    layout->addWidget(view_, 1);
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
    connect(threeD_, &QPushButton::toggled, view_, &MapView::setPerspective);
    connect(zoomIn, &QPushButton::clicked, this, [this] { view_->zoomBy(1.5); });
    connect(zoomOut, &QPushButton::clicked, this, [this] { view_->zoomBy(1 / 1.5); });
    connect(me, &QPushButton::clicked, view_, &MapView::centerOnPlayer);
    connect(all, &QPushButton::clicked, view_, &MapView::fitToActors);
    connect(refresh, &QPushButton::clicked, this, &MapDialog::reload);
    connect(view_, &MapView::hovered, hover_, &QLabel::setText);
    connect(view_, &MapView::goRequested, this, [this](double x, double y, bool keepHeight) {
        QString error;
        if (!goTo(x, y, keepHeight, &error)) status_->setText(error);
    });
    loader_ = new QFutureWatcher<std::vector<mmod::unreal::MapActor>>(this);
    connect(loader_, &QFutureWatcher<std::vector<mmod::unreal::MapActor>>::finished, this, [this] {
        loading_ = false;
        const bool first = view_->actors().empty();
        view_->setActors(loader_->result());
        if (first) view_->fitToActors();
        status_->setText(view_->actors().empty()
                             ? tr("No actors with a place were found (is a level loaded?).")
                             : tr("%n actor(s). Double-click to go there (onto the ground); Shift+double-click keeps "
                                  "your height.",
                                  nullptr, static_cast<int>(view_->actors().size())));
    });
    follow_ = new QTimer(this);
    connect(follow_, &QTimer::timeout, this, [this] { view_->setPlayer(hooks_.player()); });
    follow_->start(100);
    view_->setPlayer(hooks_.player());
    resize(900, 760);
    QTimer::singleShot(0, this, &MapDialog::reload);
}

MapDialog::~MapDialog() {
    waitForLoad();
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
            if (std::abs(a.at.x - x) < 3000 && std::abs(a.at.y - y) < 3000) {
                top = std::max(top, a.at.z);
                bottom = std::min(bottom, a.at.z);
            }
        }
        QString why;
        std::optional<double> ground;
        // Indoors or underground (something solid well above the player's head), the floor at the
        // player's level is meant, not the roof: look down from there first.
        QString ignored;
        const auto overPlayer = hooks_.ground(player->x, player->y, top + 5000, bottom - 20000, &ignored);
        if (overPlayer && *overPlayer > player->z + 300) {
            ground = hooks_.ground(x, y, player->z + 150, bottom - 20000, &why);
        }
        if (!ground) ground = hooks_.ground(x, y, top + 5000, bottom - 20000, &why);
        if (!ground) {
            if (error) *error = tr("Didn't go: %1 (Shift+double-click goes there at your height.)").arg(why);
            return false;
        }
        to.z = *ground + 120;  // standing on it, not in it
    }
    QString why;
    if (!hooks_.teleport(to, &why)) {
        if (error) *error = tr("Didn't go: %1").arg(why);
        return false;
    }
    view_->setPlayer(hooks_.player());
    status_->setText(tr("Went to %1, %2 (height %3).").arg(to.x, 0, 'f', 0).arg(to.y, 0, 'f', 0).arg(to.z, 0, 'f', 0));
    return true;
}

}  // namespace mmod::app
