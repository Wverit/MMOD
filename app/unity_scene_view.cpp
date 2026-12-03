#include "unity_scene_view.hpp"
#include "map_dialog.hpp"
#include "teleport_dialog.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <cstdio>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <mmod/core/helper.hpp>
#include <mmod/core/live_view.hpp>
#include <mmod/core/mono.hpp>

#include <QDateTime>
#include <QImage>
#include <QThread>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>

namespace mmod::app {
namespace {

enum Column { NameColumn, ActiveColumn, PositionColumn, ScaleColumn, IdColumn };
constexpr int kIdRole = Qt::UserRole + 1;
constexpr int kLoadedRole = Qt::UserRole + 2;  // children read already

}  // namespace

UnitySceneView::UnitySceneView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("unitySceneView"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* top = new QHBoxLayout;
    status_ = new QLabel(tr("Connect to the game's C# code to see its scenes."));
    status_->setObjectName(QStringLiteral("unitySceneStatus"));
    status_->setWordWrap(true);
    refresh_ = new QPushButton(tr("Refresh"));
    refresh_->setObjectName(QStringLiteral("unitySceneRefresh"));
    refresh_->setToolTip(tr("Read the loaded scenes again (after the game loads another level)"));
    mapButton_ = new QPushButton(tr("Open map"));
    mapButton_->setObjectName(QStringLiteral("unitySceneMap"));
    mapButton_->setToolTip(tr("The scene from above with you on it: double-click to go somewhere; Game view shows the "
                              "game's own picture from above. MMOD finds the player itself (or right-click an object "
                              "> Map, with this as the player)."));
    top->addWidget(status_, 1);
    top->addWidget(mapButton_);
    top->addWidget(refresh_);
    layout->addLayout(top);

    tree_ = new QTreeWidget;
    tree_->setObjectName(QStringLiteral("unitySceneTree"));
    tree_->setHeaderLabels({tr("Object"), tr("Active"), tr("Position (x, y, z)"), tr("Scale"), tr("ID")});
    tree_->setColumnWidth(NameColumn, 300);
    tree_->setColumnWidth(ActiveColumn, 60);
    tree_->setColumnWidth(PositionColumn, 240);
    tree_->setColumnWidth(ScaleColumn, 160);
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    layout->addWidget(tree_, 1);
    components_ = new QListWidget;
    components_->setObjectName(QStringLiteral("unitySceneComponents"));
    components_->setMaximumHeight(120);
    components_->setToolTip(tr("The selected object's components. Double-click one to see and change its fields."));
    layout->addWidget(new QLabel(tr("Components (double-click to see their fields):")));
    layout->addWidget(components_);
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        components_->clear();
        if (!item || !client_ || !item->data(NameColumn, kIdRole).isValid()) return;
        showComponents(item->data(NameColumn, kIdRole).toInt());
    });
    connect(components_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        emit componentRequested(item->data(Qt::UserRole).toULongLong());
    });
    auto* hint = new QLabel(tr("Untick Active to hide an object (and everything under it); double-click a position "
                               "or scale to change it. Changes happen in the game right away."));
    hint->setForegroundRole(QPalette::PlaceholderText);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        auto* item = tree_->itemAt(pos);
        if (!item || !item->data(NameColumn, kIdRole).isValid()) return;
        const qint32 id = item->data(NameColumn, kIdRole).toInt();
        QMenu menu(this);
        menu.addAction(tr("Teleport…"), this, [this, id, item] { openTeleport(id, item->text(NameColumn)); });
        menu.addAction(tr("Map, with this as the player…"), this, [this, id, item] {
            if (!openMap(id, item->text(NameColumn))) {
                QMessageBox::warning(this, tr("Map"), tr("The map needs the game's C# code connected."));
            }
        });
        menu.exec(tree_->viewport()->mapToGlobal(pos));
    });
    connect(refresh_, &QPushButton::clicked, this, &UnitySceneView::refresh);
    connect(mapButton_, &QPushButton::clicked, this, [this] {
        QString why;
        const auto player = findPlayer(&why);
        if (!player) {
            QMessageBox::information(this, tr("Map"), why);
            return;
        }
        openMap(player->first, player->second);
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, &UnitySceneView::expand);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, &UnitySceneView::edit);
    connect(tree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item, int column) {
        if (filling_ || column != ActiveColumn || !item->data(NameColumn, kIdRole).isValid()) return;
        const bool on = item->checkState(ActiveColumn) == Qt::Checked;
        QString error;
        if (!setValue(item->data(NameColumn, kIdRole).toInt(), QStringLiteral("active"), on ? "1" : "0", &error)) {
            QMessageBox::warning(this, tr("Scene"), error);
        }
    });
    setClient(nullptr);
}

void UnitySceneView::setClient(std::shared_ptr<mmod::mono::Client> client) {
    client_ = std::move(client);
    tree_->clear();
    refresh_->setEnabled(client_ != nullptr);
    mapButton_->setEnabled(client_ != nullptr);
    status_->setText(client_ ? tr("Press Refresh to read the game's scenes.")
                             : tr("Connect to the game's C# code to see its scenes."));
}

void UnitySceneView::fill(QTreeWidgetItem* item, const void* p) {
    const auto& n = *static_cast<const mmod::mono::SceneNode*>(p);
    filling_ = true;
    item->setText(NameColumn, QString::fromStdString(n.name));
    item->setData(NameColumn, kIdRole, n.id);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(ActiveColumn, n.active ? Qt::Checked : Qt::Unchecked);
    item->setText(PositionColumn, QString::fromStdString(n.position).replace(QLatin1Char(','), QStringLiteral(", ")));
    item->setText(ScaleColumn, QString::fromStdString(n.scale).replace(QLatin1Char(','), QStringLiteral(", ")));
    item->setText(IdColumn, QString::number(n.id));
    if (!n.active) {
        for (int c = 0; c < tree_->columnCount(); ++c) item->setForeground(c, palette().brush(QPalette::PlaceholderText));
    } else {
        for (int c = 0; c < tree_->columnCount(); ++c) item->setForeground(c, palette().brush(QPalette::Text));
    }
    if (n.children > 0 && !item->data(NameColumn, kLoadedRole).toBool() && item->childCount() == 0) {
        item->addChild(new QTreeWidgetItem(QStringList{tr("…")}));  // so it can be opened
    }
    filling_ = false;
}

void UnitySceneView::refresh() {
    if (!client_) return;
    std::string error;
    int more = 0;
    const auto roots = client_->scene_roots(&error, &more);
    tree_->clear();
    if (!roots) {
        status_->setText(tr("Couldn't read the scenes: %1").arg(QString::fromStdString(error)));
        return;
    }
    QTreeWidgetItem* sceneItem = nullptr;
    std::string scene = "\x01";
    int scenes = 0;
    for (const auto& n : *roots) {
        if (!sceneItem || n.scene != scene) {
            scene = n.scene;
            sceneItem = new QTreeWidgetItem(tree_, QStringList{tr("Scene: %1").arg(QString::fromStdString(scene))});
            QFont bold = sceneItem->font(NameColumn);
            bold.setBold(true);
            sceneItem->setFont(NameColumn, bold);
            sceneItem->setExpanded(true);
            ++scenes;
        }
        auto* item = new QTreeWidgetItem(sceneItem);
        fill(item, &n);
    }
    status_->setText(tr("%n scene(s), %1 top-level objects%2.", nullptr, scenes)
                         .arg(roots->size())
                         .arg(more ? tr(" (%1 more not shown)").arg(more) : QString()));
}

void UnitySceneView::expand(QTreeWidgetItem* item) {
    if (!client_ || !item->data(NameColumn, kIdRole).isValid() || item->data(NameColumn, kLoadedRole).toBool()) return;
    std::string error;
    const auto children = client_->scene_children(item->data(NameColumn, kIdRole).toInt(), &error);
    qDeleteAll(item->takeChildren());
    item->setData(NameColumn, kLoadedRole, true);
    if (!children) {
        item->addChild(new QTreeWidgetItem(QStringList{tr("(couldn't read: %1)").arg(QString::fromStdString(error))}));
        return;
    }
    for (const auto& n : *children) fill(new QTreeWidgetItem(item), &n);
}

int UnitySceneView::showComponents(qint32 id) {
    components_->clear();
    if (!client_) return 0;
    std::string error;
    const auto list = client_->scene_components(id, &error);
    if (!list) {
        components_->addItem(tr("(couldn't list them: %1)").arg(QString::fromStdString(error)));
        return 0;
    }
    for (const auto& [address, name] : *list) {
        auto* item = new QListWidgetItem(QStringLiteral("%1   (0x%2)").arg(QString::fromStdString(name)).arg(address, 0, 16));
        item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(address));
        components_->addItem(item);
    }
    return static_cast<int>(list->size());
}

void UnitySceneView::setProcess(mmod::Process* process) {
    if (map_) {
        map_->waitForLoad();
        map_->close();  // it's about the old game
    }
    process_ = process;
}

namespace {

// A Unity position ("x,y,z": Y up, Z forward) on the map (x right, y down, height): north is up.
std::optional<mmod::unreal::Position> unityToMap(const std::string& text) {
    double x = 0, y = 0, z = 0;
    if (std::sscanf(text.c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3) return std::nullopt;
    return mmod::unreal::Position{x, -z, y};
}

}  // namespace

namespace {

// The game view's camera and its pictures, shared by the map's hooks (the window's thread turns it
// on and off; the pictures are taken on another).
struct UnityGameView {
    std::mutex callLock;  // one request at a time on `client`
    std::unique_ptr<mmod::mono::Client> client;  // the pictures' own connection
    std::optional<mmod::mono::Client::MapCamera> camera;
    mmod::unreal::Position at;                   // where the camera is (the map's x, y, height)
    std::mutex aimLock;                          // (the window never waits for callLock)
    std::optional<mmod::unreal::Position> aim;   // where the window wants it
    std::atomic<bool> on{false};                 // the camera is in
    std::string liveName;
    std::unique_ptr<mmod::LiveView> live;
    std::uint64_t liveSeen = 0;
    std::uint32_t drawings = 0;
    double gain = 1;  // pictures brightened by this (night scenes come out nearly black)
    bool onRequest = true;  // drawn with Camera.Render for each picture (else: every frame)
    bool raw = false;       // Effects off: the plain map (no fog or shadows, lit evenly)
};

// One picture from the map's camera, copied off the graphics card (the lock is let go while it
// comes); empty if none came within `waitMs` or it came out black.
std::optional<mmod::LiveView::Frame> grabPicture(UnityGameView& view, std::unique_lock<std::mutex>& call, int waitMs) {
    std::string e;
    if (!view.camera || !view.client) return std::nullopt;
    if (!view.live) view.live = mmod::LiveView::open(view.liveName, &e);
    if (!view.live) return std::nullopt;
    if (view.onRequest && !view.client->map_camera_draw(*view.camera, view.raw, &e)) return std::nullopt;
    const std::uint32_t drawing = ++view.drawings;
    std::string ignored;
    view.client->helper().request("live want " + std::to_string(drawing), &ignored, std::chrono::seconds(5));
    mmod::LiveView* live = view.live.get();
    const std::uint64_t seenBefore = view.liveSeen;
    call.unlock();  // the window can move or stop the camera while the picture comes
    mmod::LiveView::Frame frame;
    for (int wait = 0; wait < waitMs / 3; ++wait) {
        if (live->latest(seenBefore, &frame) && frame.drawing >= drawing) break;
        frame.number = 0;
        QThread::msleep(3);
    }
    call.lock();
    if (!view.camera || view.live.get() != live || !frame.number) return std::nullopt;
    view.liveSeen = frame.number;
    bool drawn = false;
    for (std::size_t i = 0; i + 3 < frame.rgba.size() && !drawn; i += 4 * 97) {
        drawn = frame.rgba[i] || frame.rgba[i + 1] || frame.rgba[i + 2];
    }
    if (!drawn || frame.rgba.size() < static_cast<std::size_t>(frame.width) * frame.height * 4) return std::nullopt;
    return frame;
}

// The map's x, y (north up), height <-> Unity's x, y (up), z (north).
std::string unityText(const mmod::unreal::Position& p) {
    char text[96];
    std::snprintf(text, sizeof text, "%.9g,%.9g,%.9g", p.x, p.z, -p.y);
    return text;
}

// The picture as the window shows it: right way up (Unity's pictures come out upside down on
// Direct3D) and brightened so the darkest scenes can still be read.
QImage unityPicture(const mmod::LiveView::Frame& frame, double* gain) {
    QImage image = QImage(frame.rgba.data(), frame.width, frame.height, frame.width * 4, QImage::Format_RGBA8888)
                       .convertToFormat(QImage::Format_RGB32)
                       .mirrored(false, true);
    // The brightness most of the picture is under (95th percentile), lifted towards 200.
    std::array<int, 256> counts{};
    int n = 0;
    for (int y = 0; y < image.height(); y += 4) {
        const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x += 4, ++n) ++counts[qGray(line[x])];
    }
    int bright = 255;
    for (int v = 0, seen = 0; v < 256; ++v) {
        seen += counts[v];
        if (seen >= n * 95 / 100) {
            bright = std::max(v, 1);
            break;
        }
    }
    const double wanted = std::clamp(200.0 / bright, 1.0, 6.0);
    *gain = *gain * 0.6 + wanted * 0.4;
    if (*gain > 1.05) {
        std::array<int, 256> curve{};
        for (int i = 0; i < 256; ++i) curve[i] = std::min(255, static_cast<int>(i * *gain));
        for (int y = 0; y < image.height(); ++y) {
            auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) line[x] = qRgb(curve[qRed(line[x])], curve[qGreen(line[x])], curve[qBlue(line[x])]);
        }
    }
    return image;
}

}  // namespace

std::optional<std::pair<qint32, QString>> UnitySceneView::findPlayer(QString* why) {
    if (!client_) {
        *why = tr("Connect to the game's C# code first.");
        return std::nullopt;
    }
    std::string e;
    // Games often tag their player "Player" (Unity's own tag for it).
    if (const auto tagged = client_->scene_tagged("Player", &e)) {
        std::vector<mmod::mono::SceneNode> shown;
        for (const auto& n : *tagged) {
            if (n.active) shown.push_back(n);
        }
        if (shown.size() == 1) return std::make_pair(shown.front().id, QString::fromStdString(shown.front().name));
    }
    // Otherwise what the main camera is part of (first-person and many third-person games keep the
    // camera inside the player).
    const auto camera = client_->scene_main_camera(&e);
    if (camera) {
        const auto root = client_->scene_root(camera->id, &e);
        if (root && root->id != camera->id) return std::make_pair(root->id, QString::fromStdString(root->name));
        // A camera of its own that follows the player (first person): the top-level object right
        // under it, within 2 m to the side and 3 m down.
        double cx = 0, cy = 0, cz = 0;
        if (std::sscanf(camera->position.c_str(), "%lf,%lf,%lf", &cx, &cy, &cz) == 3) {
            std::optional<mmod::mono::SceneNode> best;
            double bestDistance = 0;
            if (const auto roots = client_->scene_roots(&e)) {
                for (const auto& n : *roots) {
                    double x = 0, y = 0, z = 0;
                    if (n.id == camera->id || !n.active || std::sscanf(n.position.c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3) continue;
                    const double side = std::hypot(x - cx, z - cz);
                    if (side > 2 || y > cy + 0.3 || y < cy - 3) continue;
                    if (!best || side < bestDistance) {
                        best = n;
                        bestDistance = side;
                    }
                }
            }
            if (best) return std::make_pair(best->id, QString::fromStdString(best->name));
        }
    }
    *why = tr("MMOD couldn't tell which object is the player here (nothing is tagged Player and the camera isn't part "
              "of anything). Right-click the player's object in the list and choose Map, with this as the player.");
    return std::nullopt;
}

MapDialog* UnitySceneView::openMap(qint32 id, const QString& name) {
    if (!client_ || !process_) return nullptr;
    if (map_) map_->close();
    MapDialog::Hooks hooks;
    hooks.unitsPerMetre = 1;  // Unity's units are usually metres
    auto seen = std::make_shared<std::vector<mmod::unreal::MapActor>>();  // for the ground
    auto seenLock = std::make_shared<std::mutex>();
    // The scene's objects with a place: read through a connection of the map's own (off the
    // window's thread).
    hooks.actors = [process = process_, id, seen, seenLock] {
        std::vector<mmod::unreal::MapActor> out;
        std::string e;
        auto helper = mmod::HelperConnection::load(*process, mmod::ModuleMap(process->modules()), mmod::default_helper_path(), &e);
        if (!helper) return out;
        mmod::mono::Client client(std::move(helper));
        const auto keep = [&](const mmod::mono::SceneNode& node) {
            if (node.id == id || node.name == "MMOD map camera") return;  // the player; the game view's camera
            if (const auto at = unityToMap(node.position); at && (at->x != 0 || at->y != 0 || at->z != 0)) {
                out.push_back({static_cast<mmod::Address>(static_cast<std::uint32_t>(node.id)), *at, node.name, node.name});
            }
        };
        // One call: the game walks its own scene on one frame (hidden objects left out).
        if (const auto all = client.scene_walk(3, 4000, 250, &e)) {
            for (const auto& node : *all) keep(node);
        }
        std::lock_guard hold(*seenLock);
        *seen = out;
        return out;
    };
    // The player: read at most five times a second (each read is a call into the game).
    struct Cache {
        qint64 at = 0;
        std::optional<mmod::unreal::Position> where;
    };
    auto cache = std::make_shared<Cache>();
    hooks.player = [this, id, cache]() -> std::optional<mmod::unreal::Position> {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - cache->at < 200) return cache->where;
        cache->at = now;
        std::string e;
        const auto node = client_ ? client_->scene_object(id, &e) : std::nullopt;
        cache->where = node ? unityToMap(node->position) : std::nullopt;
        return cache->where;
    };
    // The ground there: the game's physics (a ray straight down); without it, the highest object
    // within 5 m below where the ray starts.
    hooks.ground = [this, seen, seenLock, cache](double x, double y, double fromZ, double toZ, QString* why) -> std::optional<double> {
        if (client_) {
            std::string e;
            bool missed = false;
            double top = fromZ;
            for (int tries = 0; tries < 4; ++tries) {
                const auto hit = client_->scene_ray({x, top, -y}, {0, -1, 0}, std::max(top - toZ, 1.0), &e, &missed);
                if (!hit) break;
                // The player's own body (about 2 m tall, where they stand): look again from inside it.
                const auto player = cache->where;
                if (player && std::hypot(player->x - x, player->y - y) < 0.6 && (*hit)[1] > player->z + 0.05 &&
                    (*hit)[1] < player->z + 2.2) {
                    top = (*hit)[1] - 0.05;
                    continue;
                }
                return (*hit)[1];
            }
            if (missed) {
                *why = tr("there's nothing solid there");
                return std::nullopt;
            }
        }
        std::lock_guard hold(*seenLock);
        std::optional<double> best;
        for (const auto& a : *seen) {
            if (std::hypot(a.at.x - x, a.at.y - y) <= 5 && a.at.z <= fromZ && (!best || a.at.z > *best)) best = a.at.z;
        }
        if (!best) *why = tr("nothing known to stand on there");
        return best;
    };
    hooks.teleport = [this, id, cache](const mmod::unreal::Position& to, QString* why) {
        cache->at = 0;
        return setValue(id, QStringLiteral("position"), QString::fromStdString(unityText(to)), why);
    };

    // The game view: a camera of MMOD's above the player, drawing only when the map wants a
    // picture; the helper copies each picture off the graphics card (Direct3D 11 games).
    auto view = std::make_shared<UnityGameView>();
    hooks.cameraOn = [this, view, process = process_](const mmod::unreal::Position& at, QSize picture, QString* why) {
        std::unique_lock call(view->callLock);
        std::string e;
        if (!view->client) {
            auto helper = mmod::HelperConnection::load(*process, mmod::ModuleMap(process->modules()), mmod::default_helper_path(), &e);
            if (!helper) {
                *why = QString::fromStdString(e);
                return false;
            }
            view->client = std::make_unique<mmod::mono::Client>(std::move(helper));
        }
        if (view->camera) {
            if (!view->client->scene_set(view->camera->object, "position", unityText(at), &e)) {
                *why = QString::fromStdString(e);
                return false;
            }
            view->at = at;
            return true;
        }
        if (picture.isEmpty()) picture = QSize(960, 540);
        // Odd sizes, which nothing else in a game uses: how the helper knows the camera's picture.
        const int w = picture.width() | 1, h = picture.height() | 1;
        const auto started = view->client->helper().request("live start " + std::to_string(w) + " " + std::to_string(h), &e,
                                                              std::chrono::seconds(10));
        if (!started || started->rfind("ok ", 0) != 0) {
            *why = tr("the game view needs a game that draws with Direct3D 11");
            return false;
        }
        // 90 degrees across, as the window expects (Unity's field of view is the height's).
        const double fov = 2 * std::atan(static_cast<double>(h) / w) * 180 / 3.14159265358979;
        const auto camera = view->client->map_camera_start(w, h, unityText(at), fov, 5000, &e);
        if (!camera) {
            std::string ignored;
            view->client->helper().request("live stop", &ignored, std::chrono::seconds(10));
            *why = QString::fromStdString(e);
            return false;
        }
        view->camera = camera;
        view->at = at;
        {
            std::lock_guard hold(view->aimLock);
            view->aim.reset();
        }
        view->liveName = started->substr(3);
        view->live.reset();
        view->liveSeen = 0;
        // Drawn only when a picture is wanted (no cost to the game otherwise); a game whose build
        // left out Camera.Render keeps it drawing every frame.
        view->onRequest = view->client->map_camera_draw(*camera, false, &e) && view->client->map_camera_enable(*camera, false, &e);
        if (!view->onRequest) view->client->map_camera_enable(*camera, true, &e);
        // A first picture, or none at all: a game can load Direct3D 11 and draw with something else.
        bool came = false;
        for (int attempt = 0; attempt < 4 && !came && view->camera; ++attempt) came = grabPicture(*view, call, 400).has_value();
        if (!came) {
            std::string ignored;
            view->live.reset();
            if (view->camera) view->client->map_camera_stop(*view->camera, &ignored);
            view->client->helper().request("live stop", &ignored, std::chrono::seconds(10));
            view->camera.reset();
            *why = tr("no picture came from the game's graphics (the game view needs a game that draws with Direct3D 11)");
            return false;
        }
        view->on = true;
        emit logMessage(tr("Map: a camera is above the player for the game view."));
        return true;
    };
    hooks.cameraOff = [this, view] {
        std::lock_guard call(view->callLock);
        if (!view->camera || !view->client) return;
        std::string e;
        view->live.reset();
        if (!view->client->map_camera_stop(*view->camera, &e)) {
            emit logMessage(tr("Map: couldn't take the camera out (%1).").arg(QString::fromStdString(e)));
        }
        view->client->helper().request("live stop", &e, std::chrono::seconds(10));
        view->camera.reset();
        view->on = false;
        view->liveName.clear();
    };
    hooks.aim = [view](const mmod::unreal::Position& to) {
        std::lock_guard hold(view->aimLock);
        view->aim = to;
    };
    hooks.live = [view] { return view->on.load(); };
    hooks.frame = [view](MapDialog::Look look) -> MapDialog::Picture {
        std::unique_lock call(view->callLock);
        view->raw = !look.effects;
        if (!view->camera || !view->client) return {};
        std::string e;
        std::optional<mmod::unreal::Position> aim;
        {
            std::lock_guard hold(view->aimLock);
            aim = view->aim;
        }
        if (aim && (aim->x != view->at.x || aim->y != view->at.y || aim->z != view->at.z) &&
            view->client->scene_set(view->camera->object, "position", unityText(*aim), &e)) {
            view->at = *aim;
        }
        const mmod::unreal::Position from = view->at;
        const auto frame = grabPicture(*view, call, 300);
        if (!frame) return {};
        return {unityPicture(*frame, &view->gain), from};
    };
    // What's at a point of a picture taken from `from`: the game's physics along that line of sight.
    hooks.pick = [this, id](double u, double v, double aspect, const mmod::unreal::Position& from,
                        QString* why) -> std::optional<mmod::unreal::Position> {
        // 90 degrees across: the picture's edges are as far out as the camera is high.
        const double dx = 2 * u - 1, dy = (2 * v - 1) / std::max(aspect, 0.1);
        const double length = std::sqrt(dx * dx + dy * dy + 1);
        std::string e;
        bool missed = false;
        if (client_) {
            if (const auto hit = client_->scene_ray({from.x, from.z, -from.y}, {dx / length, -1 / length, -dy / length}, 5000, &e, &missed)) {
                return mmod::unreal::Position{(*hit)[0], -(*hit)[2], (*hit)[1]};
            }
        }
        if (missed) {
            *why = tr("there's nothing solid there");
            return std::nullopt;
        }
        // No physics to ask: where that line of sight meets the player's height.
        std::optional<mmod::unreal::Position> player;
        if (client_) {
            if (const auto node = client_->scene_object(id, &e)) player = unityToMap(node->position);
        }
        const double height = player ? player->z : from.z - 25;
        const double down = std::max(from.z - height, 1.0);
        return mmod::unreal::Position{from.x + dx * down, from.y + dy * down, height};
    };
    map_ = new MapDialog(std::move(hooks), this);
    map_->setWindowTitle(tr("Map: %1").arg(name));
    map_->show();
    return map_;
}

TeleportDialog* UnitySceneView::openTeleport(qint32 id, const QString& name) {
    if (!client_) return nullptr;
    TeleportDialog::Mover mover;
    mover.what = tr("%1 (ID %2)").arg(name).arg(id);
    mover.gameKey = gameKey_ + QStringLiteral("/") + name;  // spots per object
    mover.units = tr("Unity's units are usually metres; Y is up.");
    mover.get = [this, id](QString* why) -> std::optional<mmod::unreal::Position> {
        std::string e;
        const auto node = client_ ? client_->scene_object(id, &e) : std::nullopt;
        if (!node || node->position.empty()) {
            *why = e.empty() ? tr("Can't read where it is.") : QString::fromStdString(e);
            return std::nullopt;
        }
        mmod::unreal::Position p;
        if (std::sscanf(node->position.c_str(), "%lf,%lf,%lf", &p.x, &p.y, &p.z) != 3) return std::nullopt;
        return p;
    };
    mover.set = [this, id](const mmod::unreal::Position& to, QString* why) {
        char text[96];
        std::snprintf(text, sizeof text, "%.9g,%.9g,%.9g", to.x, to.y, to.z);
        return setValue(id, QStringLiteral("position"), QString::fromLatin1(text), why);
    };
    auto* dialog = new TeleportDialog(std::move(mover), this);
    dialog->show();
    return dialog;
}

QTreeWidgetItem* UnitySceneView::findItem(qint32 id) const {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        if ((*it)->data(NameColumn, kIdRole).isValid() && (*it)->data(NameColumn, kIdRole).toInt() == id) return *it;
    }
    return nullptr;
}

bool UnitySceneView::setValue(qint32 id, const QString& field, const QString& value, QString* error) {
    if (!client_) {
        if (error) *error = tr("Not connected to the game's C# code.");
        return false;
    }
    std::string why;
    const auto old = client_->scene_set(id, field.toStdString(), value.toStdString(), &why);
    if (!old) {
        if (error) *error = QString::fromStdString(why);
        if (auto* item = findItem(id)) {  // show what's really there
            if (const auto node = client_->scene_object(id)) fill(item, &*node);
        }
        return false;
    }
    if (auto* item = findItem(id)) {
        if (const auto node = client_->scene_object(id)) {
            fill(item, &*node);
            emit logMessage(tr("Scene: %1's %2 is now %3 (was %4).")
                                .arg(QString::fromStdString(node->name), field, value, QString::fromStdString(*old)));
        }
    }
    return true;
}

void UnitySceneView::edit(QTreeWidgetItem* item, int column) {
    if ((column != PositionColumn && column != ScaleColumn) || !item->data(NameColumn, kIdRole).isValid()) return;
    const bool position = column == PositionColumn;
    bool ok = false;
    const QString text = QInputDialog::getText(this, position ? tr("Position") : tr("Scale"),
                                               tr("%1 of %2 (x, y, z):").arg(position ? tr("World position") : tr("Scale"),
                                                                             item->text(NameColumn)),
                                               QLineEdit::Normal, item->text(column), &ok);
    if (!ok) return;
    QStringList parts = text.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts);
    if (parts.size() != 3) {
        QMessageBox::warning(this, tr("Scene"), tr("Give three numbers: x, y, z."));
        return;
    }
    QString error;
    if (!setValue(item->data(NameColumn, kIdRole).toInt(), position ? "position" : "scale", parts.join(QLatin1Char(',')), &error)) {
        QMessageBox::warning(this, tr("Scene"), error);
    }
}

}  // namespace mmod::app
