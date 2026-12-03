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

#include <mmod/core/mono.hpp>
#include <mmod/core/helper.hpp>
#include <mutex>
#include <cmath>
#include <QDateTime>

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
    top->addWidget(status_, 1);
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

MapDialog* UnitySceneView::openMap(qint32 id, const QString& name) {
    if (!client_ || !process_) return nullptr;
    if (map_) map_->close();
    MapDialog::Hooks hooks;
    hooks.unitsPerMetre = 1;  // Unity's units are usually metres
    auto seen = std::make_shared<std::vector<mmod::unreal::MapActor>>();  // for the ground
    auto seenLock = std::make_shared<std::mutex>();
    // The scene's objects with a place: read through a connection of the map's own (off the
    // window's thread), the top-level objects and their children three levels down.
    hooks.actors = [process = process_, id, seen, seenLock] {
        std::vector<mmod::unreal::MapActor> out;
        std::string e;
        auto helper = mmod::HelperConnection::load(*process, mmod::ModuleMap(process->modules()), mmod::default_helper_path(), &e);
        if (!helper) return out;
        mmod::mono::Client client(std::move(helper));
        const auto keep = [&](const mmod::mono::SceneNode& node) {
            if (node.id == id) return;
            if (const auto at = unityToMap(node.position); at && (at->x != 0 || at->y != 0 || at->z != 0)) {
                out.push_back({static_cast<mmod::Address>(static_cast<std::uint32_t>(node.id)), *at, node.name, node.name});
            }
        };
        // One call: the game walks its own scene on one frame (hidden objects left out).
        if (const auto all = client.scene_walk(3, 4000, 250, &e)) {
            for (const auto& node : *all) keep(node);
            std::lock_guard hold(*seenLock);
            *seen = out;
            return out;
        }
        // An older helper: object by object (one of the game's frames each).
        const auto roots = client.scene_roots(&e);
        if (!roots) return out;
        std::vector<std::pair<mmod::mono::SceneNode, int>> queue;
        for (const auto& r : *roots) queue.emplace_back(r, 0);
        int calls = 0;
        for (std::size_t i = 0; i < queue.size() && out.size() < 4000; ++i) {
            const auto node = queue[i].first;
            const int depth = queue[i].second;
            keep(node);
            if (node.children > 0 && depth < 3 && calls < 400) {
                ++calls;
                if (const auto kids = client.scene_children(node.id, &e)) {
                    for (const auto& k : *kids) queue.emplace_back(k, depth + 1);
                }
            }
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
    // The ground there: the highest object within 5 m below where the ray starts (Unity games have
    // no line trace MMOD can ask for).
    hooks.ground = [seen, seenLock](double x, double y, double fromZ, double, QString* why) -> std::optional<double> {
        std::lock_guard hold(*seenLock);
        std::optional<double> best;
        for (const auto& a : *seen) {
            if (std::hypot(a.at.x - x, a.at.y - y) <= 5 && a.at.z <= fromZ && (!best || a.at.z > *best)) best = a.at.z;
        }
        if (!best) *why = QObject::tr("nothing known to stand on there");
        return best;
    };
    hooks.teleport = [this, id, cache](const mmod::unreal::Position& to, QString* why) {
        char text[96];
        std::snprintf(text, sizeof text, "%.9g,%.9g,%.9g", to.x, to.z, -to.y);  // back to Unity's x, y (up), z
        cache->at = 0;
        return setValue(id, QStringLiteral("position"), QString::fromLatin1(text), why);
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
