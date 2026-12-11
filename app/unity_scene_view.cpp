#include "unity_scene_view.hpp"
#include "map_dialog.hpp"
#include "teleport_dialog.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QLineEdit>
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
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <mmod/core/free_look.hpp>
#include <mmod/core/helper.hpp>
#include <mmod/core/live_view.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/unity_resources.hpp>

#include <QDateTime>
#include <QImage>
#include <QThread>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>

#include <windows.h>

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
    freeCamBox_ = new QCheckBox(tr("Free camera"));
    freeCamBox_->setObjectName(QStringLiteral("unityFreeCamera"));
    freeCamBox_->setToolTip(tr("Photo mode: the game is shown through a camera you fly around with WASD, Space and Ctrl "
                               "(Shift: faster; the mouse looks around) while the game is in front. The game's own "
                               "camera and player stay where they are. Untick to get your own view back."));
    pauseBox_ = new QCheckBox(tr("Pause the game"));
    pauseBox_->setObjectName(QStringLiteral("unityFreeCameraPause"));
    pauseBox_->setToolTip(tr("Stop the game's time while the free camera is on (put back when it goes off)"));
    top->addWidget(status_, 1);
    top->addWidget(freeCamBox_);
    top->addWidget(pauseBox_);
    spawnButton_ = new QPushButton(tr("Spawn…"));
    spawnButton_->setObjectName(QStringLiteral("unitySpawn"));
    spawnButton_->setToolTip(tr("Put a copy of something the game has loaded (a prefab) where the camera looks"));
    top->addWidget(spawnButton_);
    top->addWidget(mapButton_);
    top->addWidget(refresh_);
    layout->addLayout(top);
    // Photo tools: the free camera's view (while it's on) and the scene's sun.
    auto* photo = new QHBoxLayout;
    auto slider = [photo](const QString& label, const char* name, int low, int high, int value, const QString& tip) {
        auto* text = new QLabel(label);
        auto* s = new QSlider(Qt::Horizontal);
        s->setObjectName(QLatin1String(name));
        s->setRange(low, high);
        s->setValue(value);
        s->setToolTip(tip);
        text->setToolTip(tip);
        photo->addWidget(text);
        photo->addWidget(s, 1);
        return s;
    };
    fovSlider_ = slider(tr("View"), "unityPhotoFov", 20, 140, 60, tr("The free camera's field of view: narrow (zoomed in) to wide"));
    focusSlider_ = slider(tr("Focus"), "unityPhotoFocus", 0, 100, 0,
                          tr("Depth of field: how far away the free camera focuses (all the way left: off). Things "
                             "nearer and farther blur. For games drawn with URP (Unity's Universal Render Pipeline)"));
    blurSlider_ = slider(tr("Blur"), "unityPhotoBlur", 0, 100, 60, tr("How much what's out of focus blurs (the lens's aperture)"));
    sunHeight_ = slider(tr("Sun height"), "unitySunHeight", -10, 90, 45,
                        tr("Turns the scene's sun (its main directional light): how high above the horizon. Games with "
                           "their own day and night cycle turn it back"));
    sunDirection_ = slider(tr("Sun direction"), "unitySunDirection", 0, 359, 0, tr("Where the sun is, around the horizon"));
    sunBack_ = new QPushButton(tr("Sun back"));
    sunBack_->setObjectName(QStringLiteral("unitySunBack"));
    sunBack_->setToolTip(tr("Puts the sun back where the game had it"));
    photo->addWidget(sunBack_);
    layout->addLayout(photo);
    auto* fovTimer = new QTimer(this);
    fovTimer->setSingleShot(true);
    fovTimer->setInterval(40);
    auto* sunTimer = new QTimer(this);
    sunTimer->setSingleShot(true);
    sunTimer->setInterval(80);
    connect(fovSlider_, &QSlider::valueChanged, fovTimer, qOverload<>(&QTimer::start));
    auto* lensTimer = new QTimer(this);
    lensTimer->setSingleShot(true);
    lensTimer->setInterval(60);
    for (auto* s : {focusSlider_, blurSlider_}) connect(s, &QSlider::valueChanged, lensTimer, qOverload<>(&QTimer::start));
    connect(lensTimer, &QTimer::timeout, this, [this] {
        const int focusStep = focusSlider_->value();
        const double focus = focusStep == 0 ? 0.0 : 0.3 * std::pow(10.0, focusStep * 3.8 / 100.0);  // 30 cm to 1.9 km
        const double fstop = 22.0 * std::pow(1.2 / 22.0, blurSlider_->value() / 100.0);             // f/22 to f/1.2
        QString error;
        if (freeCameraOn() && !setDepthOfField(focus, fstop, &error)) status_->setText(error);
        else if (freeCameraOn() && focus > 0)
            status_->setText(tr("Focus %1, f/%2.").arg(focus < 1 ? tr("%1 cm").arg(qRound(focus * 100)) : tr("%1 m").arg(focus, 0, 'f', 1))
                                 .arg(fstop, 0, 'f', 1));
    });
    for (auto* s : {sunHeight_, sunDirection_}) {
        connect(s, &QSlider::valueChanged, sunTimer, [this, s, sunTimer] {
            sunTouched_ = s;
            sunTimer->start();
        });
    }
    connect(fovTimer, &QTimer::timeout, this, [this] {
        QString error;
        if (freeCameraOn() && !setFov(fovSlider_->value(), &error)) status_->setText(error);
    });
    // Half a second after the sun was last moved: whether the game turned it again (a day cycle).
    auto* sunCheck = new QTimer(this);
    sunCheck->setSingleShot(true);
    sunCheck->setInterval(500);
    connect(sunCheck, &QTimer::timeout, this, [this] {
        if (!sunWas_ || !client_) return;
        std::string e;
        const auto now = client_->sun_rotation(&e);
        if (!now) return;
        const auto look = mmod::free_look::from_unity(*now);
        const double yawOff = std::abs(std::remainder(look.yaw - sunDirection_->value(), 360.0));
        if (std::abs(look.pitch - sunHeight_->value()) < 3 && (yawOff < 3 || std::abs(look.pitch) > 87)) return;
        status_->setText(tr("The game turns its sun itself (a day cycle), so it moved back; MMOD can't hold it."));
    });
    connect(sunTimer, &QTimer::timeout, this, [this, sunCheck] {
        QString error;
        if (!sunWas_ && client_) {
            // The first move: the other slider starts where the sun is.
            std::string e;
            const auto now = client_->sun_rotation(&e);
            if (!now) return status_->setText(QString::fromStdString(e));
            const auto look = mmod::free_look::from_unity(*now);
            const QSignalBlocker a(sunHeight_), b(sunDirection_);
            if (sunTouched_ != sunHeight_) sunHeight_->setValue(qRound(look.pitch));
            if (sunTouched_ != sunDirection_) sunDirection_->setValue((qRound(look.yaw) % 360 + 360) % 360);
        }
        if (!setSun(sunHeight_->value(), sunDirection_->value(), &error)) status_->setText(error);
        else sunCheck->start();
    });
    connect(sunBack_, &QPushButton::clicked, this, [this] {
        QString error;
        if (!restoreSun(&error)) status_->setText(error);
    });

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
        menu.addAction(tr("Spawn a copy where you look"), this, [this, id, item] {
            QString error;
            if (!spawnCopy(id, item->text(NameColumn), 3, &error)) QMessageBox::warning(this, tr("Spawn"), error);
            else status_->setText(lastSpawnText_);
        });
        menu.addAction(tr("Map, with this as the player…"), this, [this, id, item] {
            if (!openMap(id, item->text(NameColumn))) {
                QMessageBox::warning(this, tr("Map"), tr("The map needs the game's C# code connected."));
            }
        });
        menu.exec(tree_->viewport()->mapToGlobal(pos));
    });
    connect(refresh_, &QPushButton::clicked, this, &UnitySceneView::refresh);
    connect(spawnButton_, &QPushButton::clicked, this, [this] { openSpawn(); });
    connect(freeCamBox_, &QCheckBox::clicked, this, [this](bool on) {
        QString error;
        if (!setFreeCamera(on, pauseBox_->isChecked(), &error)) {
            QMessageBox::warning(this, tr("Free camera"), error);
        }
        freeCamBox_->setChecked(freeCameraOn());
        pauseBox_->setEnabled(!freeCameraOn() && client_);
        updatePhoto();
    });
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
    setFreeCamera(false, false);  // with the old connection, while it's there
    restoreSun();
    client_ = std::move(client);
    if (spawnDialog_) spawnDialog_->close();  // about the old connection
    spawned_.clear();
    resources_.reset();
    tree_->clear();
    spawnButton_->setEnabled(client_ != nullptr);
    refresh_->setEnabled(client_ != nullptr);
    mapButton_->setEnabled(client_ != nullptr);
    freeCamBox_->setEnabled(client_ != nullptr);
    freeCamBox_->setChecked(false);
    pauseBox_->setEnabled(client_ != nullptr);
    status_->setText(client_ ? tr("Press Refresh to read the game's scenes.")
                             : tr("Connect to the game's C# code to see its scenes."));
    updatePhoto();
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

std::optional<qint32> UnitySceneView::spawnCopy(qint32 id, const QString& name, double metres, QString* error) {
    if (!client_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return std::nullopt;
    }
    std::string e;
    const auto copy = client_->scene_spawn(id, metres, &e);
    if (!copy) {
        if (error) *error = QString::fromStdString(e);
        return std::nullopt;
    }
    spawned_.emplace_back(copy->id, name);
    lastSpawnText_ = tr("Placed a copy of %1 at %2 (where the camera looks, on the floor).")
                         .arg(name, QString::fromStdString(copy->position));
    emit logMessage(tr("Spawn: %1").arg(lastSpawnText_));
    return copy->id;
}

std::optional<qint32> UnitySceneView::spawnResource(const QString& path, double metres, QString* error) {
    if (!client_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return std::nullopt;
    }
    std::string e;
    const auto prefab = client_->scene_load(path.toStdString(), &e);
    if (!prefab) {
        if (error) *error = QString::fromStdString(e);
        return std::nullopt;
    }
    return spawnCopy(prefab->id, QString::fromStdString(prefab->name), metres, error);
}

QStringList UnitySceneView::resourcePrefabs(const QString& text, QString* error) {
    if (!resources_) {
        if (!process_) {
            if (error) *error = tr("Attach to the game first.");
            return {};
        }
        std::string e;
        const auto paths = mmod::unity::resource_prefabs(mmod::unity::data_folder(process_->path()), &e);
        if (paths.empty() && !e.empty()) {
            if (error) *error = QString::fromStdString(e);
            return {};
        }
        QStringList all;
        for (const auto& p : paths) all << QString::fromStdString(p);
        resources_ = all;
    }
    QStringList out;
    for (const QString& p : *resources_) {
        if (text.isEmpty() || p.contains(text, Qt::CaseInsensitive)) out << p;
    }
    return out;
}

bool UnitySceneView::removeSpawned(qint32 id, QString* error) {
    std::string e;
    const bool ok = client_ && client_->scene_destroy(id, &e);
    // Gone from the list either way: an object that's gone already (a new level) can't come back.
    std::erase_if(spawned_, [id](const auto& p) { return p.first == id; });
    if (!ok && error) *error = client_ ? QString::fromStdString(e) : tr("Connect to the game's C# code first.");
    return ok;
}

QDialog* UnitySceneView::openSpawn() {
    if (spawnDialog_) {
        spawnDialog_->raise();
        spawnDialog_->activateWindow();
        return spawnDialog_;
    }
    auto* dialog = new QDialog(this);
    spawnDialog_ = dialog;
    dialog->setObjectName(QStringLiteral("unitySpawnDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Spawn"));
    dialog->resize(520, 500);
    auto* layout = new QVBoxLayout(dialog);
    auto* intro = new QLabel(tr("Find something the game has loaded but isn't in the scene (a prefab: what the game makes "
                                "copies of, such as items, enemies or props), then Place puts a copy where the camera looks, "
                                "on the floor. To copy something that's in the scene, right-click it in the scene list. "
                                "Some copies need the game's own setup and do nothing, or fall through the floor."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* row = new QHBoxLayout;
    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("unitySpawnSearch"));
    search->setPlaceholderText(tr("Part of a name, e.g. Crate, Enemy, Item (empty: all)"));
    search->setClearButtonEnabled(true);
    auto* find = new QPushButton(tr("Find"));
    find->setObjectName(QStringLiteral("unitySpawnFind"));
    row->addWidget(search, 1);
    row->addWidget(find);
    layout->addLayout(row);
    auto* everything = new QCheckBox(tr("Also prefabs the game hasn't loaded yet (from its Resources folders; loaded when placed)"));
    everything->setObjectName(QStringLiteral("unitySpawnAllPrefabs"));
    everything->setToolTip(tr("Every prefab in the game's Resources folders, read from its files. Placing one loads it first, "
                              "as the game would. Games that keep their things elsewhere (Addressables, asset bundles) "
                              "only show what's loaded."));
    layout->addWidget(everything);
    auto* prefabs = new QListWidget;
    prefabs->setObjectName(QStringLiteral("unitySpawnPrefabs"));
    layout->addWidget(prefabs, 1);
    auto* placeRow = new QHBoxLayout;
    auto* distance = new QDoubleSpinBox;
    distance->setObjectName(QStringLiteral("unitySpawnDistance"));
    distance->setRange(0.5, 100);
    distance->setValue(3);
    distance->setSuffix(tr(" m away at most"));
    distance->setToolTip(tr("How far along where the camera looks it may go; nearer if something is in the way."));
    auto* place = new QPushButton(tr("Place"));
    place->setObjectName(QStringLiteral("unitySpawnPlace"));
    placeRow->addWidget(distance);
    placeRow->addStretch(1);
    placeRow->addWidget(place);
    layout->addLayout(placeRow);
    layout->addWidget(new QLabel(tr("Placed:")));
    auto* placed = new QListWidget;
    placed->setObjectName(QStringLiteral("unitySpawnPlaced"));
    placed->setMaximumHeight(110);
    layout->addWidget(placed);
    auto* removeRow = new QHBoxLayout;
    auto* remove = new QPushButton(tr("Remove"));
    remove->setObjectName(QStringLiteral("unitySpawnRemove"));
    auto* removeAll = new QPushButton(tr("Remove all"));
    removeAll->setObjectName(QStringLiteral("unitySpawnRemoveAll"));
    removeRow->addStretch(1);
    removeRow->addWidget(remove);
    removeRow->addWidget(removeAll);
    layout->addLayout(removeRow);
    auto* status = new QLabel;
    status->setObjectName(QStringLiteral("unitySpawnStatus"));
    status->setWordWrap(true);
    layout->addWidget(status);

    auto showPlaced = [this, placed] {
        placed->clear();
        for (const auto& [id, name] : spawned_) {
            auto* item = new QListWidgetItem(name, placed);
            item->setData(Qt::UserRole, id);
        }
    };
    showPlaced();
    auto runFind = [this, search, prefabs, status, everything] {
        prefabs->clear();
        if (!client_) return status->setText(tr("Connect to the game's C# code first."));
        std::string e;
        const QString text = search->text().trimmed();
        const auto found = client_->scene_prefabs(text.toStdString(), 2000, &e);
        if (!found) return status->setText(QString::fromStdString(e));
        QSet<QString> loaded;
        for (const auto& node : *found) {
            const QString name = QString::fromStdString(node.name);
            loaded.insert(name.toLower());
            auto* item = new QListWidgetItem(name, prefabs);
            item->setData(Qt::UserRole, node.id);
        }
        int more = 0;
        if (everything->isChecked()) {
            QString why;
            const QStringList all = resourcePrefabs(text, &why);
            if (all.isEmpty() && !why.isEmpty()) return status->setText(why);
            for (const QString& path : all) {
                const QString name = path.section(QLatin1Char('/'), -1);
                if (loaded.contains(name.toLower()) || more >= 3000) continue;
                auto* item = new QListWidgetItem(tr("%1 (not loaded)").arg(name), prefabs);
                item->setData(Qt::UserRole, path);  // a path: loaded when placed
                item->setToolTip(path);
                ++more;
            }
        }
        const int total = static_cast<int>(found->size()) + more;
        status->setText(total == 0 ? tr("Nothing has that in its name.") : tr("%n prefab(s); pick one and press Place.", nullptr, total));
    };
    connect(find, &QPushButton::clicked, dialog, runFind);
    connect(search, &QLineEdit::returnPressed, dialog, runFind);
    auto placeIt = [this, prefabs, distance, status, showPlaced] {
        auto* item = prefabs->currentItem();
        if (!item) return status->setText(tr("Pick a prefab first."));
        QString why;
        const QVariant what = item->data(Qt::UserRole);
        const auto copy = what.typeId() == QMetaType::QString ? spawnResource(what.toString(), distance->value(), &why)
                                                              : spawnCopy(what.toInt(), item->text(), distance->value(), &why);
        if (!copy) return status->setText(why);
        status->setText(lastSpawnText_);
        showPlaced();
        // Some games switch off copies they didn't make themselves (networked objects): said so.
        QTimer::singleShot(800, status, [this, status, id = *copy] {
            if (!client_) return;
            std::string e;
            const auto now = client_->scene_object(id, &e);
            if (now && !now->active) {
                status->setText(tr("The game switched the copy off at once: it's an object only the game's own code can make "
                                   "(often one that's shared online in multiplayer games). Try another."));
            }
        });
    };
    connect(place, &QPushButton::clicked, dialog, placeIt);
    connect(prefabs, &QListWidget::itemDoubleClicked, dialog, placeIt);
    connect(remove, &QPushButton::clicked, dialog, [this, placed, status, showPlaced] {
        auto* item = placed->currentItem();
        if (!item) return status->setText(tr("Pick something placed first."));
        QString why;
        if (!removeSpawned(item->data(Qt::UserRole).toInt(), &why)) status->setText(why);
        else status->setText(tr("Taken out."));
        showPlaced();
    });
    connect(removeAll, &QPushButton::clicked, dialog, [this, status, showPlaced] {
        int failed = 0;
        while (!spawned_.empty()) {
            if (!removeSpawned(spawned_.back().first)) ++failed;
        }
        status->setText(failed ? tr("Taken out (%n were gone already).", nullptr, failed) : tr("All taken out."));
        showPlaced();
    });
    dialog->show();
    return dialog;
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
    setFreeCamera(false, false);  // its thread uses the old game
    restoreSun();
    freeCamBox_->setChecked(false);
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
    bool onRequest = true;  // drawn for each picture only (else: every frame)
    bool raw = false;       // Effects off: the plain map (no fog or shadows, lit evenly)
};

// One picture from the map's camera, copied off the graphics card (the lock is let go while it
// comes); empty if none came within `waitMs` or it came out black.
std::optional<mmod::LiveView::Frame> grabPicture(UnityGameView& view, std::unique_lock<std::mutex>& call, int waitMs) {
    std::string e;
    if (!view.camera || !view.client) return std::nullopt;
    if (!view.live) view.live = mmod::LiveView::open(view.liveName, &e);
    if (!view.live) return std::nullopt;
    // On request: switched on for the game's next frame and off again once the picture came (drawn
    // with the game's own frame, as some games add things such as trees only there), or for the
    // plain map drawn with Camera.Render (its lighting is changed for that one drawing).
    const bool pulse = view.onRequest && !view.raw;
    if (pulse && !view.client->map_camera_enable(*view.camera, true, &e)) return std::nullopt;
    if (view.onRequest && view.raw && !view.client->map_camera_draw(*view.camera, true, &e)) return std::nullopt;
    const auto camera = *view.camera;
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
    if (pulse && view.camera && view.camera->object == camera.object) view.client->map_camera_enable(camera, false, &e);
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
    if (const auto player = client_->scene_player()) return std::make_pair(player->id, QString::fromStdString(player->name));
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
        // left out Camera.Render or switching cameras keeps it drawing every frame.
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

// The free camera, and the thread flying it: keys read while the game is in front, the mouse read
// as raw input (counts, so it works when the game hides and holds the cursor), the camera moved
// about sixty times a second through a helper connection of the thread's own.
struct UnitySceneView::FreeCam {
    mmod::mono::Client::FreeCamera camera;
    std::atomic<bool> run{true};
    std::thread thread;
};

namespace {

struct MouseCounts {
    long dx = 0;
    long dy = 0;
};

LRESULT CALLBACK freeCamMouseProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INPUT) {
        RAWINPUT input{};
        UINT size = sizeof input;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) != UINT(-1) &&
            input.header.dwType == RIM_TYPEMOUSE && !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
            if (auto* counts = reinterpret_cast<MouseCounts*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
                counts->dx += input.data.mouse.lLastX;
                counts->dy += input.data.mouse.lLastY;
            }
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void flyFreeCamera(mmod::Process* process, mmod::mono::Client::FreeCamera camera, const std::atomic<bool>* run) {
    std::string e;
    auto helper = mmod::HelperConnection::load(*process, mmod::ModuleMap(process->modules()), mmod::default_helper_path(), &e);
    if (!helper) return;
    mmod::mono::Client client(std::move(helper));

    // A hidden window of the thread's own that gets the mouse's movement even when the game is in front.
    static const wchar_t* kClass = L"MMODUnityFreeCameraMouse";
    WNDCLASSW wc{};
    wc.lpfnWndProc = freeCamMouseProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);  // fails harmlessly when it's already there
    MouseCounts counts;
    HWND window = CreateWindowExW(0, kClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    bool mouse = false;
    if (window) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&counts));
        RAWINPUTDEVICE device{0x01, 0x02, RIDEV_INPUTSINK, window};  // generic desktop, mouse
        mouse = RegisterRawInputDevices(&device, 1, sizeof device) != FALSE;
    }

    auto held = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    mmod::free_look::Look look = mmod::free_look::from_unity(camera.rotation);
    auto at = camera.at;
    auto last = std::chrono::steady_clock::now();
    while (*run) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::min(std::chrono::duration<double>(now - last).count(), 0.1);
        last = now;
        DWORD front = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &front);
        const long dx = counts.dx, dy = counts.dy;
        counts = {};
        if (front != process->pid()) continue;  // the game isn't in front: nothing moves
        const double ahead = (held('W') ? 1 : 0) - (held('S') ? 1 : 0);
        const double side = (held('D') ? 1 : 0) - (held('A') ? 1 : 0);
        const double up = (held(VK_SPACE) ? 1 : 0) - (held(VK_CONTROL) ? 1 : 0);
        if (!ahead && !side && !up && !dx && !dy) continue;
        look = mmod::free_look::turned(look, dx, dy);
        at = mmod::free_look::flown(at, look, ahead, side, up, held(VK_SHIFT) ? 20.0 : 5.0, dt);  // metres a second
        client.free_camera_move(camera, at, mmod::free_look::to_unity(look), &e);
    }
    if (mouse) {
        RAWINPUTDEVICE device{0x01, 0x02, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&device, 1, sizeof device);
    }
    if (window) DestroyWindow(window);
}

}  // namespace

UnitySceneView::~UnitySceneView() {
    setFreeCamera(false, false);
    restoreSun();
}

bool UnitySceneView::setFreeCamera(bool on, bool pause, QString* error) {
    if (!on) {
        if (!freeCam_) return true;
        freeCam_->run = false;
        if (freeCam_->thread.joinable()) freeCam_->thread.join();
        std::string e;
        if (client_ && client_->free_camera_stop(freeCam_->camera, &e)) {
            emit logMessage(tr("Free camera off: the game's own view is back."));
        } else if (client_) {
            emit logMessage(tr("Free camera: couldn't take it out (%1).").arg(QString::fromStdString(e)));
        }
        freeCam_.reset();
        updatePhoto();
        return true;
    }
    if (freeCam_) return true;
    if (!client_ || !process_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return false;
    }
    std::string e;
    auto camera = client_->free_camera_start(pause, &e);
    if (!camera) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    // URP games: the free camera gets the game camera's settings, so its picture has the game's
    // effects (and can have depth of field). Other games: as it is.
    std::string urp;
    client_->free_camera_match_pipeline(*process_, *camera, &urp);
    freeCam_ = std::make_unique<FreeCam>();
    freeCam_->camera = *camera;
    if (camera->fov > 0) {
        const QSignalBlocker block(fovSlider_);
        fovSlider_->setValue(qRound(camera->fov));
    }
    freeCam_->thread = std::thread(flyFreeCamera, process_, *camera, &freeCam_->run);
    updatePhoto();
    emit logMessage(pause ? tr("Free camera on, the game paused: WASD, Space and Ctrl move it while the game is in front "
                               "(Shift: faster; the mouse looks around).")
                          : tr("Free camera on: WASD, Space and Ctrl move it while the game is in front (Shift: faster; "
                               "the mouse looks around)."));
    return true;
}

bool UnitySceneView::setDepthOfField(double focus, double fstop, QString* error) {
    if (!freeCam_ || !client_ || !process_) {
        if (error) *error = tr("Turn the free camera on first.");
        return false;
    }
    std::string e;
    if (!client_->free_camera_depth_of_field(*process_, freeCam_->camera, focus, fstop, &e)) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    return true;
}

void UnitySceneView::updatePhoto() {
    fovSlider_->setEnabled(freeCameraOn());
    focusSlider_->setEnabled(freeCameraOn());
    blurSlider_->setEnabled(freeCameraOn());
    if (!freeCameraOn()) {
        const QSignalBlocker block(focusSlider_);
        focusSlider_->setValue(0);  // a new free camera starts without depth of field
    }
    sunHeight_->setEnabled(client_ != nullptr);
    sunDirection_->setEnabled(client_ != nullptr);
    sunBack_->setEnabled(client_ != nullptr && sunWas_.has_value());
}

bool UnitySceneView::setFov(double degrees, QString* error) {
    if (!freeCam_ || !client_) {
        if (error) *error = tr("Tick Free camera first.");
        return false;
    }
    std::string e;
    if (!client_->free_camera_fov(freeCam_->camera, degrees, &e)) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    return true;
}

bool UnitySceneView::setSun(double height, double direction, QString* error) {
    if (!client_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return false;
    }
    std::string e;
    if (!sunWas_) {
        sunWas_ = client_->sun_rotation(&e);
        if (!sunWas_) {
            if (error) *error = QString::fromStdString(e);
            return false;
        }
        emit logMessage(tr("Sun: turning the scene's sun; Sun back puts it where the game had it."));
    }
    // A light shines along its forward direction: pitched down by the sun's height.
    if (!client_->set_sun_rotation(mmod::free_look::to_unity({direction, height}), &e)) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    updatePhoto();
    return true;
}

bool UnitySceneView::restoreSun(QString* error) {
    if (!sunWas_) return true;
    std::string e;
    const bool ok = client_ && client_->set_sun_rotation(*sunWas_, &e);
    sunWas_.reset();
    updatePhoto();
    if (ok) emit logMessage(tr("Sun: back where the game had it."));
    else if (error && client_) *error = QString::fromStdString(e);
    return ok || !client_;
}

}  // namespace mmod::app
