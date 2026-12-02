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

void MapView::setHighlight(const QString& text) {
    highlight_ = text.trimmed();
    highlighted_ = 0;
    if (!highlight_.isEmpty()) {
        for (const auto& a : actors_) {
            if (QString::fromStdString(a.name).contains(highlight_, Qt::CaseInsensitive) ||
                QString::fromStdString(a.class_name).contains(highlight_, Qt::CaseInsensitive)) {
                ++highlighted_;
            }
        }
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
    const double spanX = std::max(x1 - x0, 1000.0), spanY = std::max(y1 - y0, 1000.0);
    scale_ = 0.9 * std::min(width() / spanX, height() / spanY);
    update();
}

void MapView::centerOnPlayer() {
    if (!player_) return;
    centerX_ = player_->x;
    centerY_ = player_->y;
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
    double step = 1000;  // centimetres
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
    const double dot = std::clamp(scale_ * 120, 1.5, 5.0);
    for (const auto& a : actors_) {
        const QPointF w = toWidget(a.at.x, a.at.y);
        if (w.x() < -10 || w.y() < -10 || w.x() > width() + 10 || w.y() > height() + 10) continue;
        const bool lit = !highlight_.isEmpty() && (QString::fromStdString(a.name).contains(highlight_, Qt::CaseInsensitive) ||
                                                   QString::fromStdString(a.class_name).contains(highlight_, Qt::CaseInsensitive));
        p.setBrush(lit ? QColor(255, 220, 60) : classColor(a.class_name));
        const double r = lit ? dot + 2.5 : dot;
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

void MapView::wheelEvent(QWheelEvent* event) {
    const QPointF before = toWorld(event->position());
    scale_ *= std::pow(1.0015, event->angleDelta().y());
    scale_ = std::clamp(scale_, 1e-6, 5.0);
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

void MapView::mouseDoubleClickEvent(QMouseEvent* event) {
    const QPointF w = toWorld(event->position());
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
    auto* me = new QPushButton(tr("Me"));
    me->setToolTip(tr("Center on the player"));
    auto* all = new QPushButton(tr("Fit"));
    all->setToolTip(tr("Show most of the world"));
    auto* refresh = new QPushButton(tr("Refresh"));
    refresh->setToolTip(tr("Read the world's actors again (after loading another area)"));
    top->addWidget(find_, 1);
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
    follow_->start(300);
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
