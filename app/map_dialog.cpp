#include "map_dialog.hpp"

#include <QCloseEvent>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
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

#include <windows.h>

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

constexpr double kStartHeight = 2500;  // the game view's camera: 25 m above the player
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

void MapView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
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
    update();
}

void GameView::setPlayerAt(std::optional<QPointF> where) {
    player_ = where;
    update();
}

QRectF GameView::pictureRect() const {
    if (frame_.isNull()) return rect();
    QSizeF size = frame_.size();
    size.scale(QSizeF(width(), height()), Qt::KeepAspectRatio);
    return {(width() - size.width()) / 2, (height() - size.height()) / 2, size.width(), size.height()};
}

void GameView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(12, 13, 16));
    if (frame_.isNull()) {
        p.setPen(QColor(200, 200, 200));
        p.drawText(rect(), Qt::AlignCenter, tr("Waiting for the game's picture…"));
        return;
    }
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRectF r = pictureRect();
    p.drawImage(r, frame_);
    if (player_) {
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF at(r.left() + player_->x() * r.width(), r.top() + player_->y() * r.height());
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(235, 60, 60), 3));
        p.drawEllipse(at, 9, 9);
        p.setPen(QPen(Qt::white, 1));
        p.drawEllipse(at, 11, 11);
    }
}

void GameView::wheelEvent(QWheelEvent* event) {
    emit wheeled(std::pow(1.0015, event->angleDelta().y()));
}

void GameView::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) dragFrom_ = event->position();
}

void GameView::mouseMoveEvent(QMouseEvent* event) {
    if (!dragFrom_ || !(event->buttons() & Qt::LeftButton)) return;
    const QRectF r = pictureRect();
    const QPointF d = event->position() - *dragFrom_;
    if (std::abs(d.x()) + std::abs(d.y()) < 6) return;  // not yet a drag (and not part of a double-click)
    dragFrom_ = event->position();
    emit dragged(d.x() / r.width(), d.y() / r.height());
}

void GameView::mouseReleaseEvent(QMouseEvent*) {
    dragFrom_.reset();
}

void GameView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) return;
    const QRectF r = pictureRect();
    if (!r.contains(event->position())) return;
    emit picked((event->position().x() - r.left()) / r.width(), (event->position().y() - r.top()) / r.height());
}

namespace {

struct BiggestWindow {
    DWORD pid = 0;
    HWND best = nullptr;
    long long area = -1;
};

BOOL CALLBACK considerWindow(HWND window, LPARAM param) {
    auto* s = reinterpret_cast<BiggestWindow*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != s->pid || GetWindow(window, GW_OWNER) || !IsWindowVisible(window)) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(window, cls, 64);
    if (lstrcmpW(cls, L"ConsoleWindowClass") == 0) return TRUE;
    RECT r{};
    GetClientRect(window, &r);
    const long long area = static_cast<long long>(r.right) * r.bottom;
    if (area > s->area) {
        s->area = area;
        s->best = window;
    }
    return TRUE;
}

}  // namespace

QImage captureProcessWindow(std::uint32_t pid) {
    BiggestWindow s;
    s.pid = pid;
    EnumWindows(&considerWindow, reinterpret_cast<LPARAM>(&s));
    if (!s.best || IsIconic(s.best)) return {};
    RECT r{};
    GetClientRect(s.best, &r);
    const int w = r.right, h = r.bottom;
    if (w <= 0 || h <= 0) return {};
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;  // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    QImage out;
    if (bitmap && bits) {
        HGDIOBJ old = SelectObject(dc, bitmap);
        constexpr UINT kClientOnly = 0x1, kRenderFullContent = 0x2;  // the DirectX picture too
        if (PrintWindow(s.best, dc, kClientOnly | kRenderFullContent)) {
            GdiFlush();
            out = QImage(static_cast<const uchar*>(bits), w, h, w * 4, QImage::Format_RGB32).copy();
        }
        SelectObject(dc, old);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return out;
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
    gameButton_->setToolTip(tr("The game's own picture from above: MMOD puts a camera over you looking down and shows "
                               "what the game draws. Double-click to go there. Off again puts your view back."));
    gameButton_->setEnabled(hooks_.cameraOn && hooks_.frame && hooks_.pick);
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
    top->addWidget(zoomIn);
    top->addWidget(zoomOut);
    top->addWidget(me);
    top->addWidget(all);
    top->addWidget(refresh);
    layout->addLayout(top);
    pages_ = new QStackedWidget;
    view_ = new MapView;
    game_ = new GameView;
    pages_->addWidget(view_);
    pages_->addWidget(game_);
    layout->addWidget(pages_, 1);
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
    connect(zoomIn, &QPushButton::clicked, this, [this] { zoomBy(1.5); });
    connect(zoomOut, &QPushButton::clicked, this, [this] { zoomBy(1 / 1.5); });
    connect(me, &QPushButton::clicked, this, [this] {
        view_->centerOnPlayer();
        if (camera_ && player_) {
            QString error;
            moveCamera({player_->x, player_->y, camera_->z}, &error);
        }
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
    connect(game_, &GameView::dragged, this, [this](double du, double dv) {
        if (!camera_ || !player_) return;
        // 90° across: the picture is twice the camera's height above the player wide there.
        const double across = 2 * std::max(camera_->z - player_->z, 100.0);
        const double aspect = game_->frame().isNull() ? 16.0 / 9 : double(game_->frame().width()) / game_->frame().height();
        QString error;
        moveCamera({camera_->x - du * across, camera_->y - dv * across / aspect, camera_->z}, &error);
    });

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
    grabber_ = new QFutureWatcher<QImage>(this);
    connect(grabber_, &QFutureWatcher<QImage>::finished, this, [this] {
        if (!camera_) return;
        const QImage frame = grabber_->result();
        if (!frame.isNull()) game_->setFrame(frame);
        showPlayerInPicture();
    });
    frames_ = new QTimer(this);
    frames_->setInterval(50);  // up to 20 pictures a second
    connect(frames_, &QTimer::timeout, this, &MapDialog::grabFrame);
    follow_ = new QTimer(this);
    connect(follow_, &QTimer::timeout, this, [this] {
        player_ = hooks_.player();
        view_->setPlayer(player_);
    });
    follow_->start(100);
    player_ = hooks_.player();
    view_->setPlayer(player_);
    resize(1000, 700);
    QTimer::singleShot(0, this, &MapDialog::reload);
}

MapDialog::~MapDialog() {
    if (camera_ && hooks_.cameraOff) hooks_.cameraOff();
    if (grabber_) grabber_->waitForFinished();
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

void MapDialog::zoomBy(double factor) {
    if (!camera_) {
        view_->zoomBy(factor);
        return;
    }
    // The camera nearer to the player or further away (between 3 m and 2 km above them).
    const double ground = player_ ? player_->z : camera_->z - kStartHeight;
    const double above = std::clamp((camera_->z - ground) / factor, 300.0, 200000.0);
    QString error;
    if (!moveCamera({camera_->x, camera_->y, ground + above}, &error)) status_->setText(error);
}

bool MapDialog::moveCamera(const mmod::unreal::Position& to, QString* error) {
    if (!hooks_.cameraOn(to, error)) return false;
    camera_ = to;
    showPlayerInPicture();
    return true;
}

bool MapDialog::setGameView(bool on, QString* error) {
    if (!on) {
        if (camera_) {
            camera_.reset();
            frames_->stop();
            if (hooks_.cameraOff) hooks_.cameraOff();
        }
        gameButton_->setChecked(false);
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
    const mmod::unreal::Position at{player_->x, player_->y, player_->z + kStartHeight};
    if (!hooks_.cameraOn(at, &why)) {
        if (error) *error = tr("No game view: %1").arg(why);
        gameButton_->setChecked(false);
        return false;
    }
    camera_ = at;
    gameButton_->setChecked(true);
    pages_->setCurrentWidget(game_);
    frames_->start();
    grabFrame();
    status_->setText(tr("The game's picture from above. Double-click to go there; drag to move the camera, the wheel or "
                        "+/− to raise and lower it. Game view off puts your own view back."));
    return true;
}

void MapDialog::grabFrame() {
    if (!camera_ || grabber_->isRunning()) return;
    grabber_->setFuture(QtConcurrent::run(hooks_.frame));
}

void MapDialog::showPlayerInPicture() {
    if (!camera_ || !player_ || game_->frame().isNull()) {
        game_->setPlayerAt(std::nullopt);
        return;
    }
    // Where the player is in the camera's picture (90° across, +X right, +Y down).
    const double above = camera_->z - player_->z;
    if (above <= 1) {
        game_->setPlayerAt(std::nullopt);
        return;
    }
    const double aspect = double(game_->frame().width()) / game_->frame().height();
    const double u = 0.5 + (player_->x - camera_->x) / (2 * above);
    const double v = 0.5 + (player_->y - camera_->y) * aspect / (2 * above);
    game_->setPlayerAt(u >= 0 && u <= 1 && v >= 0 && v <= 1 ? std::optional<QPointF>(QPointF(u, v)) : std::nullopt);
}

bool MapDialog::goToPicked(double u, double v, QString* error) {
    if (!camera_) {
        if (error) *error = tr("The game view is off.");
        return false;
    }
    const double aspect = game_->frame().isNull() ? 16.0 / 9 : double(game_->frame().width()) / game_->frame().height();
    QString why;
    const auto hit = hooks_.pick(u, v, aspect, &why);
    if (!hit) {
        if (error) *error = tr("Didn't go: %1").arg(why);
        return false;
    }
    const mmod::unreal::Position to{hit->x, hit->y, hit->z + kStanding};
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
        to.z = *ground + kStanding;  // standing on it, not in it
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
