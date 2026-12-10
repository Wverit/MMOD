#include "unreal_panel.hpp"
#include "unreal_call_dialog.hpp"
#include "map_dialog.hpp"
#include "teleport_dialog.hpp"
#include "usmap_file.hpp"

#include <mmod/core/unreal_call.hpp>
#include <mmod/core/unreal_path.hpp>

#include <QDir>
#include <QSet>
#include <QDoubleSpinBox>
#include <QListWidget>
#include <QSignalBlocker>
#include <QSlider>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QProgressDialog>
#include <QStandardPaths>
#include <QFile>
#include <QCheckBox>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QInputDialog>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cmath>

#include <windows.h>

#include "format.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

// Value comes second so it stays visible in a narrow panel.
enum Column { NameColumn, ValueColumn, TypeColumn, OffsetColumn };
constexpr int kMaxArrayElements = 200;
constexpr int kAddressRole = Qt::UserRole + 1;

mmod::PointerPath withOffset(mmod::PointerPath path, std::int64_t delta) {
    if (path.offsets.empty()) {
        path.base += static_cast<mmod::Address>(delta);
    } else {
        path.offsets.back() += delta;
    }
    return path;
}

// The object a pointer field points to: read the pointer, add nothing.
mmod::PointerPath deref(mmod::PointerPath path) {
    path.offsets.push_back(0);
    return path;
}

QString typeText(const mmod::unreal::Property& p, const mmod::unreal::Reader& reader) {
    QString t = QString::fromStdString(p.type);
    if (t.endsWith(QLatin1String("Property"))) t.chop(8);
    if (p.is_object() && p.object_class) t += QStringLiteral("<%1>").arg(QString::fromStdString(reader.object_name(p.object_class)));
    if (p.is_struct() && p.struct_type) t = QString::fromStdString(reader.object_name(p.struct_type));
    if (p.array_dim > 1) t += QStringLiteral("[%1]").arg(p.array_dim);
    return t;
}

bool expandable(const mmod::unreal::Property& p) {
    return p.type == "ObjectProperty" || p.is_struct() || p.is_array() || (p.is_map() && p.map_stride > 0) ||
           (p.is_set() && p.map_stride > 0);
}

}  // namespace

UnrealPanel::UnrealPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    statusLabel_ = new QLabel(tr("Attach to an Unreal Engine game (4.25 or newer) to browse its objects."));
    statusLabel_->setObjectName(QStringLiteral("unrealStatusLabel"));
    statusLabel_->setWordWrap(true);
    layout->addWidget(statusLabel_);

    auto* buttons = new QHBoxLayout;
    playerButton_ = new QPushButton(tr("Player"));
    playerButton_->setObjectName(QStringLiteral("unrealPlayerButton"));
    playerButton_->setToolTip(tr("The local player's character (pawn)"));
    worldButton_ = new QPushButton(tr("World"));
    worldButton_->setObjectName(QStringLiteral("unrealWorldButton"));
    worldButton_->setToolTip(tr("The current level (GWorld)"));
    searchEdit_ = new QLineEdit;
    searchEdit_->setObjectName(QStringLiteral("unrealSearchEdit"));
    searchEdit_->setPlaceholderText(tr("Find objects by name, e.g. Inventory"));
    searchEdit_->setClearButtonEnabled(true);
    searchButton_ = new QPushButton(tr("Find"));
    searchButton_->setObjectName(QStringLiteral("unrealSearchButton"));
    buttons->addWidget(playerButton_);
    buttons->addWidget(worldButton_);
    buttons->addWidget(searchEdit_, 1);
    buttons->addWidget(searchButton_);
    layout->addLayout(buttons);

    auto* splitter = new QSplitter(Qt::Vertical, this);
    searchResults_ = new QTableWidget(0, 2, this);
    searchResults_->setObjectName(QStringLiteral("unrealSearchResults"));
    searchResults_->setHorizontalHeaderLabels({tr("Object"), tr("Class")});
    searchResults_->setSelectionBehavior(QAbstractItemView::SelectRows);
    searchResults_->setSelectionMode(QAbstractItemView::SingleSelection);
    searchResults_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    searchResults_->verticalHeader()->hide();
    searchResults_->horizontalHeader()->setStretchLastSection(true);
    searchResults_->setColumnWidth(0, 300);
    searchResults_->setToolTip(tr("Double-click an object to browse it"));
    searchResults_->hide();  // shown after a search

    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("unrealTree"));
    tree_->setHeaderLabels({tr("Name"), tr("Value"), tr("Type"), tr("Offset")});
    tree_->setColumnWidth(NameColumn, 320);
    tree_->setColumnWidth(ValueColumn, 280);
    tree_->setColumnWidth(TypeColumn, 260);
    tree_->setAlternatingRowColors(true);
    tree_->setUniformRowHeights(true);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    splitter->addWidget(searchResults_);
    splitter->addWidget(tree_);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    // The game's console: commands typed here run in the game (through the engine), and a console
    // the game left out can be put back.
    auto* consoleRow = new QHBoxLayout;
    consoleRow->addWidget(new QLabel(tr("Console:")));
    consoleEdit_ = new QLineEdit;
    consoleEdit_->setObjectName(QStringLiteral("unrealConsoleEdit"));
    consoleEdit_->setPlaceholderText(tr("A console command, e.g. stat fps, slomo 0.5, fov 100"));
    consoleEdit_->setToolTip(tr("Runs in the game as if typed into its own console (through the engine's "
                                "ExecuteConsoleCommand). Shipping games leave many commands out; those do nothing. "
                                "Commands that go online are refused."));
    consoleRun_ = new QPushButton(tr("Run"));
    consoleRun_->setObjectName(QStringLiteral("unrealConsoleRun"));
    unlockConsole_ = new QPushButton(tr("In-game console…"));
    unlockConsole_->setObjectName(QStringLiteral("unrealUnlockConsole"));
    unlockConsole_->setToolTip(tr("Says whether the game has its console and which keys open it; if the game left it "
                                  "out, offers to make it"));
    consoleRow->addWidget(consoleEdit_, 1);
    consoleRow->addWidget(consoleRun_);
    consoleRow->addWidget(unlockConsole_);
    teleport_ = new QPushButton(tr("Teleport…"));
    teleport_->setObjectName(QStringLiteral("unrealTeleport"));
    teleport_->setToolTip(tr("Where the player is, saved spots for this game, and moving the player there"));
    consoleRow->addWidget(teleport_);
    map_ = new QPushButton(tr("Map…"));
    map_->setObjectName(QStringLiteral("unrealMap"));
    map_->setToolTip(tr("The world from above, with you on it: double-click a spot to go there"));
    consoleRow->addWidget(map_);
    changes_ = new QPushButton(tr("What changed?…"));
    changes_->setObjectName(QStringLiteral("unrealChanges"));
    changes_->setToolTip(tr("Take a snapshot of the player's numbers, do something in the game, and see which changed"));
    consoleRow->addWidget(changes_);
    connect(changes_, &QPushButton::clicked, this, [this] {
        QString error;
        if (!openChanges(&error)) QMessageBox::warning(this, tr("What changed?"), error);
    });
    spawn_ = new QPushButton(tr("Spawn…"));
    spawn_->setObjectName(QStringLiteral("unrealSpawn"));
    spawn_->setToolTip(tr("Put a new object (an item, a vehicle, a creature: any class the game has loaded) in front of "
                          "the player"));
    consoleRow->addWidget(spawn_);
    connect(spawn_, &QPushButton::clicked, this, [this] {
        QString error;
        if (!openSpawn(&error)) QMessageBox::warning(this, tr("Spawn"), error);
    });
    usmapWatcher_ = new QFutureWatcher<std::pair<bool, QString>>(this);
    usmap_ = new QPushButton(tr("Save .usmap…"));
    usmap_->setObjectName(QStringLiteral("unrealSaveUsmap"));
    usmap_->setToolTip(tr("Save the game's mappings file: every class, struct and enum with its fields' names and "
                          "types, which FModel and other asset tools need to open most Unreal 5 games' files"));
    consoleRow->addWidget(usmap_);
    connect(usmap_, &QPushButton::clicked, this, [this] {
        if (!reader_) return;
        const QString game = QFileInfo(QString::fromStdWString(reader_->main_module().name)).completeBaseName();
        const QString start = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                                  .filePath(game.section(QLatin1Char('-'), 0, 0) + QStringLiteral(".usmap"));
        const QString path = QFileDialog::getSaveFileName(this, tr("Save the game's mappings"), start,
                                                          tr("Unreal mappings (*.usmap)"));
        if (path.isEmpty() || !reader_ || usmapWatcher_->isRunning()) return;
        // Reading every class takes a few seconds in a big game: off the window's thread.
        // (setProcess waits for it before the game's reader goes.)
        QProgressDialog wait(tr("Reading the game's classes, structs and enums…"), QString(), 0, 0, this);
        wait.setWindowTitle(tr("Save .usmap"));
        wait.setWindowModality(Qt::WindowModal);
        wait.setMinimumDuration(300);
        const auto reader = reader_;
        QEventLoop loop;
        const auto done = connect(usmapWatcher_, &QFutureWatcher<std::pair<bool, QString>>::finished, &loop, &QEventLoop::quit);
        usmapWatcher_->setFuture(QtConcurrent::run([reader, path]() -> std::pair<bool, QString> {
            QString error;
            mmod::unreal::UsmapSummary summary;
            if (!save_usmap(*reader, path, &summary, &error)) return {false, error};
            return {true, usmap_saved_text(path, summary)};
        }));
        loop.exec();
        disconnect(done);
        wait.close();
        const auto [ok, text] = usmapWatcher_->result();
        statusLabel_->setText(text);
        if (ok) {
            QMessageBox::information(this, tr("Save .usmap"), text);
        } else {
            QMessageBox::warning(this, tr("Save .usmap"), text);
        }
    });
    fly_ = new QCheckBox(tr("Fly"));
    fly_->setObjectName(QStringLiteral("unrealFly"));
    walls_ = new QCheckBox(tr("Through walls"));
    walls_->setObjectName(QStringLiteral("unrealThroughWalls"));
    walls_->setToolTip(tr("The player passes through walls and floors (no collision); best with Fly"));
    consoleRow->addWidget(fly_);
    consoleRow->addWidget(walls_);
    freeCam_ = new QCheckBox(tr("Free camera"));
    freeCam_->setObjectName(QStringLiteral("unrealFreeCamera"));
    freeCam_->setToolTip(tr("Photo mode: the game is shown through a camera you fly around with WASD, Space and Ctrl "
                            "(Shift: faster; the mouse looks around), while your character holds still. Untick to "
                            "get your own view back."));
    consoleRow->addWidget(freeCam_);
    connect(freeCam_, &QCheckBox::clicked, this, [this](bool on) {
        QString error;
        if (!setFreeCamera(on, &error)) {
            QMessageBox::warning(this, tr("Free camera"), error);
            freeCam_->setChecked(freeCameraOn());
        }
    });
    fly_->setToolTip(tr("The player flies where it looks (the engine's Flying movement); hold Space to go up and Ctrl "
                        "to go down while the game is in front. Untick to walk again"));
    flyKeys_ = new QTimer(this);
    flyKeys_->setInterval(15);
    connect(flyKeys_, &QTimer::timeout, this, &UnrealPanel::flyTick);
    for (auto* box : {fly_, walls_}) {
        connect(box, &QCheckBox::clicked, this, [this, box] {
            // Through walls needs flying (walking without collision falls through the floor).
            if (box == walls_ && walls_->isChecked()) fly_->setChecked(true);
            if (box == fly_ && !fly_->isChecked()) walls_->setChecked(false);
            QString error;
            if (!setMovement(fly_->isChecked(), walls_->isChecked(), &error)) {
                QMessageBox::warning(this, tr("Fly"), error);
            }
            if (fly_->isChecked()) flyKeys_->start();
            else flyKeys_->stop();
        });
    }
    connect(map_, &QPushButton::clicked, this, [this] {
        QString error;
        if (!openMap(&error)) QMessageBox::warning(this, tr("Map"), error);
    });
    connect(teleport_, &QPushButton::clicked, this, [this] {
        QString error;
        if (!openTeleport(&error)) QMessageBox::warning(this, tr("Teleport"), error);
    });
    layout->addLayout(consoleRow);

    // Photo tools: the free camera's lens (while it's on) and the sun.
    photoRow_ = new QWidget;
    photoRow_->setObjectName(QStringLiteral("unrealPhotoRow"));
    auto* photo = new QHBoxLayout(photoRow_);
    photo->setContentsMargins(0, 0, 0, 0);
    auto slider = [this, photo](const QString& label, const char* name, int low, int high, int value, const QString& tip) {
        auto* text = new QLabel(label);
        auto* s = new QSlider(Qt::Horizontal);
        s->setObjectName(QLatin1String(name));
        s->setRange(low, high);
        s->setValue(value);
        s->setToolTip(tip);
        text->setToolTip(tip);
        s->setMinimumWidth(70);
        photo->addWidget(text);
        photo->addWidget(s, 1);
        return s;
    };
    fovSlider_ = slider(tr("View"), "unrealPhotoFov", 20, 140, 90, tr("The free camera's field of view: narrow (zoomed in) to wide"));
    focusSlider_ = slider(tr("Focus"), "unrealPhotoFocus", 0, 100, 0,
                          tr("Depth of field: how far away the camera focuses (all the way left: off). Things nearer "
                             "and farther blur. Games set to low effects may not blur at all"));
    blurSlider_ = slider(tr("Blur"), "unrealPhotoBlur", 0, 100, 60, tr("How much what's out of focus blurs (the lens's aperture)"));
    lensLabel_ = new QLabel;
    lensLabel_->setObjectName(QStringLiteral("unrealPhotoLens"));
    photo->addWidget(lensLabel_);
    photo->addSpacing(12);
    sunHeight_ = slider(tr("Sun height"), "unrealSunHeight", -10, 90, 45,
                        tr("Moves the level's sun (a directional light that can move): how high above the horizon. Games "
                           "with their own day and night cycle move it back"));
    sunDirection_ = slider(tr("Sun direction"), "unrealSunDirection", 0, 359, 0, tr("Where the sun is, around the horizon"));
    sunBack_ = new QPushButton(tr("Sun back"));
    sunBack_->setObjectName(QStringLiteral("unrealSunBack"));
    sunBack_->setToolTip(tr("Puts the sun back where the game had it"));
    photo->addWidget(sunBack_);
    layout->addWidget(photoRow_);
    auto lensTimer = new QTimer(this);
    lensTimer->setSingleShot(true);
    lensTimer->setInterval(40);
    auto sunTimer = new QTimer(this);
    sunTimer->setSingleShot(true);
    sunTimer->setInterval(80);
    for (auto* s : {fovSlider_, focusSlider_, blurSlider_}) connect(s, &QSlider::valueChanged, lensTimer, qOverload<>(&QTimer::start));
    for (auto* s : {sunHeight_, sunDirection_}) {
        connect(s, &QSlider::valueChanged, sunTimer, [this, s, sunTimer] {
            sunTouched_ = s;
            sunTimer->start();
        });
    }
    connect(lensTimer, &QTimer::timeout, this, [this] {
        const int focusStep = focusSlider_->value();
        const double focus = focusStep == 0 ? 0.0 : 30.0 * std::pow(10.0, focusStep * 3.8 / 100.0);  // 30 cm to 1.9 km
        const double fstop = 22.0 * std::pow(1.2 / 22.0, blurSlider_->value() / 100.0);             // f/22 to f/1.2
        QString error;
        if (freeCameraOn() && !setLens(fovSlider_->value(), focus, fstop, &error)) statusLabel_->setText(error);
    });
    // Half a second after the sun was last moved: whether the game turned it again (a day cycle).
    auto sunCheck = new QTimer(this);
    sunCheck->setSingleShot(true);
    sunCheck->setInterval(500);
    connect(sunCheck, &QTimer::timeout, this, [this] {
        if (suns_.empty() || !reader_ || !helper_ || !processEvent_ || !process_) return;
        const int all = static_cast<int>(suns_.size());
        const int held = mmod::unreal::suns_held(*reader_, *process_, *helper_, *processEvent_, suns_, sunHeight_->value(),
                                                 sunDirection_->value());
        if (held == all) return;
        statusLabel_->setText(held == 0 ? tr("The game turns its sun itself (a day cycle), so it moved back; MMOD can't hold it.")
                                        : tr("%1 of %2 suns stayed; the game turns the others itself (a day cycle).").arg(held).arg(all));
    });
    connect(sunTimer, &QTimer::timeout, this, [this, sunCheck] {
        QString error;
        if (suns_.empty()) {
            // The first move: the other slider starts where the sun is.
            if (!loadSuns(&error)) return statusLabel_->setText(error);
            const auto& r = suns_.front().rotation;
            const QSignalBlocker a(sunHeight_), b(sunDirection_);
            if (sunTouched_ != sunHeight_) sunHeight_->setValue(qRound(-r.x));
            if (sunTouched_ != sunDirection_) sunDirection_->setValue((qRound(r.y) % 360 + 360) % 360);
        }
        if (!setSun(sunHeight_->value(), sunDirection_->value(), &error)) statusLabel_->setText(error);
        else sunCheck->start();
    });
    connect(sunBack_, &QPushButton::clicked, this, [this] {
        QString error;
        if (!restoreSun(&error)) statusLabel_->setText(error);
    });

    connect(consoleEdit_, &QLineEdit::returnPressed, consoleRun_, &QPushButton::click);
    connect(consoleRun_, &QPushButton::clicked, this, [this] {
        QString error;
        if (runConsoleCommand(consoleEdit_->text(), &error)) {
            consoleEdit_->clear();
        } else {
            QMessageBox::warning(this, tr("Console"), error);
        }
    });
    connect(unlockConsole_, &QPushButton::clicked, this, [this] {
        if (!reader_ || !process_) return;
        const auto state = mmod::unreal::console_state(*reader_, *process_);
        QStringList keys;
        for (const auto& k : state.keys) keys << QString::fromStdString(k);
        if (state.console) {
            QMessageBox::information(this, tr("In-game console"),
                                     keys.isEmpty() ? tr("The game has its console, but no key opens it. Use the Console box "
                                                         "here to run commands.")
                                                    : tr("The game has its console: press %1 in the game to open it.")
                                                          .arg(keys.join(tr(" or "))));
            return;
        }
        const auto answer = QMessageBox::question(
            this, tr("In-game console"),
            tr("This game left its console out. MMOD can make it, the way the engine itself does (its helper calls "
               "GameplayStatics.SpawnObject in the game and gives the console to the game's viewport).\n\n"
               "It changes the running game, so save first. Only for single-player games.\n\nMake the console?"));
        if (answer != QMessageBox::Yes) return;
        QString error;
        const QString done = unlockConsole(&error);
        if (done.isEmpty()) QMessageBox::warning(this, tr("In-game console"), error);
        else QMessageBox::information(this, tr("In-game console"), done);
    });

    auto* bottom = new QHBoxLayout;
    auto* hint = new QLabel(tr("Expand objects, structs and arrays like folders. "
                               "Numbers and booleans can be added to the address list as pointers."));
    hint->setForegroundRole(QPalette::PlaceholderText);
    hint->setWordWrap(true);
    addButton_ = new QPushButton(tr("Add to address list"));
    addButton_->setObjectName(QStringLiteral("unrealAddButton"));
    bottom->addWidget(hint, 1);
    bottom->addWidget(addButton_);
    layout->addLayout(bottom);

    attachWatcher_ = new QFutureWatcher<AttachOutcome>(this);
    searchWatcher_ = new QFutureWatcher<std::vector<mmod::unreal::ObjectInfo>>(this);
    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(500);

    connect(attachWatcher_, &QFutureWatcher<AttachOutcome>::finished, this, &UnrealPanel::finishAttach);
    connect(searchWatcher_, &QFutureWatcher<std::vector<mmod::unreal::ObjectInfo>>::finished, this,
            &UnrealPanel::finishSearch);
    connect(playerButton_, &QPushButton::clicked, this, &UnrealPanel::showPlayer);
    connect(worldButton_, &QPushButton::clicked, this, &UnrealPanel::showWorld);
    connect(searchButton_, &QPushButton::clicked, this, &UnrealPanel::search);
    connect(searchEdit_, &QLineEdit::returnPressed, this, &UnrealPanel::search);
    connect(searchResults_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        const auto address = searchResults_->item(row, 0)->data(kAddressRole).toULongLong();
        setRoot({L"", static_cast<mmod::Address>(address), {}}, searchResults_->item(row, 0)->text());
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, &UnrealPanel::populate);
    connect(tree_, &QTreeWidget::itemSelectionChanged, this, &UnrealPanel::updateControls);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {
        // Double-click a value to change it; anywhere else on a field, add it to the address list.
        if (column == ValueColumn && isEditable(item)) {
            editValue(item);
        } else if (item->childCount() == 0) {
            addSelectedToList();
        }
    });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (!tree_->itemAt(pos)) return;
        QMenu menu(this);
        menu.addAction(tr("Add to address list"), this, &UnrealPanel::addSelectedToList)->setEnabled(addButton_->isEnabled());
        auto* clicked = tree_->itemAt(pos);
        menu.addAction(tr("Change value…"), this, [this, clicked] { editValue(clicked); })->setEnabled(isEditable(clicked));
        // Where the selected field (or object) is in memory right now.
        const auto it = nodes_.find(tree_->itemAt(pos));
        std::optional<mmod::Address> at;
        int size = 4;
        if (it != nodes_.end() && process_) {
            at = mmod::resolve(*process_, modules_, it->second.path);
            if (it->second.kind == Kind::Field) {
                if (const auto t = valueTypeOf(it->second.property)) size = std::clamp(t->second, 1, 8);
            }
        }
        menu.addSeparator();
        auto* browse = menu.addAction(tr("Browse memory here"), this, [this, at] { emit browseMemoryRequested(*at); });
        // Objects and structs can be dissected with their engine layout.
        if (it != nodes_.end() && at && (it->second.kind == Kind::Object || it->second.property.is_struct() ||
                                         it->second.property.type == "ObjectProperty")) {
            auto* item = tree_->itemAt(pos);
            menu.addAction(tr("Dissect with its Unreal layout"), this, [this, item, at] {
                const auto node = nodes_.find(item);
                if (node == nodes_.end()) return;
                if (node->second.property.is_struct()) {
                    emit dissectStructRequested(*at, node->second.property.struct_type, describe(item));
                    return;
                }
                const auto object = node->second.kind == Kind::Object ? *at : process_->read<mmod::Address>(*at).value_or(0);
                if (object) emit dissectRequested(QStringLiteral("0x%1").arg(object, 0, 16));
            });
        }
        // Objects (and fields holding one) can run their functions.
        if (it != nodes_.end() && at && (it->second.kind == Kind::Object || it->second.property.type == "ObjectProperty")) {
            const auto object = it->second.kind == Kind::Object ? *at : process_->read<mmod::Address>(*at).value_or(0);
            if (object && reader_->is_object(object)) {
                menu.addAction(tr("Call a function…"), this, [this, object] { openCallDialog(object); });
            }
        }
        auto* writes = menu.addAction(tr("Find out what writes to this field"), this,
                                      [this, at, size] { emit watchRequested(*at, size, mmod::WatchKind::Writes); });
        auto* accesses = menu.addAction(tr("Find out what accesses this field"), this,
                                        [this, at, size] { emit watchRequested(*at, size, mmod::WatchKind::Accesses); });
        browse->setEnabled(at.has_value());
        const bool field = it != nodes_.end() && it->second.kind == Kind::Field && at.has_value();
        writes->setEnabled(field);
        accesses->setEnabled(field);
        menu.exec(tree_->viewport()->mapToGlobal(pos));
    });
    connect(addButton_, &QPushButton::clicked, this, &UnrealPanel::addSelectedToList);
    connect(refreshTimer_, &QTimer::timeout, this, &UnrealPanel::refreshValues);

    updateControls();
}

UnrealPanel::~UnrealPanel() {
    setFreeCamera(false);
    restoreSun();
    // The map first, while the game's reader is still here (it puts the player's view back).
    if (mapDialog_) {
        mapDialog_->waitForLoad();
        delete mapDialog_;
    }
    attachWatcher_->waitForFinished();
    searchWatcher_->waitForFinished();
    usmapWatcher_->waitForFinished();
}

void UnrealPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    // Background work holds the old process; let it finish before letting go.
    attachWatcher_->waitForFinished();
    searchWatcher_->waitForFinished();
    usmapWatcher_->waitForFinished();
    if (spawnDialog_) spawnDialog_->close();  // it's about the old game
    if (mapDialog_) {
        mapDialog_->waitForLoad();
        mapDialog_->close();  // it's about the old game
    }
    setFreeCamera(false);  // the player's own view back, while the old game's reader is still here
    restoreSun();
    attaching_ = false;
    searching_ = false;
    reader_.reset();
    spawned_.clear();  // about the old game
    registryClasses_.clear();
    helper_.reset();  // the game's helper connection (MMOD's detach decides whether the helper stays)
    processEvent_.reset();
    groundTrace_ = std::make_shared<SharedTrace>();
    overhead_.reset();
    shots_ = std::make_shared<OverheadShots>();
    if (flyKeys_) flyKeys_->stop();
    if (freeCam_) freeCam_->setChecked(false);
    if (fly_) fly_->setChecked(false);
    if (walls_) walls_->setChecked(false);
    tree_->clear();
    nodes_.clear();
    searchResults_->setRowCount(0);
    searchResults_->hide();
    refreshTimer_->stop();
    process_ = process;
    modules_ = modules;

    if (!process_) {
        statusLabel_->setText(tr("Attach to an Unreal Engine game (4.25 or newer) to browse its objects."));
        updateControls();
        return;
    }
    statusLabel_->setText(tr("Looking for Unreal Engine…"));
    attaching_ = true;
    updateControls();
    const mmod::Process* p = process_;
    const mmod::ModuleMap m = modules_;
    attachWatcher_->setFuture(QtConcurrent::run([p, m]() -> AttachOutcome {
        AttachOutcome outcome;
        std::string error;
        outcome.reader = std::shared_ptr<mmod::unreal::Reader>(mmod::unreal::Reader::attach(*p, m, &error));
        if (!outcome.reader) outcome.error = QString::fromStdString(error);
        return outcome;
    }));
}

void UnrealPanel::finishAttach() {
    if (!attaching_) return;  // superseded by setProcess()
    attaching_ = false;
    const AttachOutcome outcome = attachWatcher_->result();
    reader_ = outcome.reader;
    lastError_ = outcome.error;
    if (!reader_) {
        statusLabel_->setText(tr("Not an Unreal Engine game MMOD can read (%1)").arg(outcome.error));
        updateControls();
        emit checkFinished(false);
        return;
    }
    const QString world = QString::fromStdString(reader_->object_name(reader_->world()));
    statusLabel_->setText(
        tr("%3: %L1 objects. World: %2.")
            .arg(reader_->object_count())
            .arg(world.isEmpty() ? tr("(none found)") : world)
            .arg(QString::fromStdString(reader_->engine_name())));
    emit logMessage(tr("Unreal Engine found: names at %1, objects at %2, GWorld at %3.")
                        .arg(formatModuleOffset(QString::fromStdWString(reader_->main_module().name),
                                                reader_->name_pool() - reader_->main_module().base),
                             formatModuleOffset(QString::fromStdWString(reader_->main_module().name),
                                                reader_->object_array() - reader_->main_module().base),
                             reader_->gworld() ? formatModuleOffset(QString::fromStdWString(reader_->main_module().name),
                                                                    reader_->gworld() - reader_->main_module().base)
                                               : tr("(not found)")));
    refreshTimer_->start();
    updateControls();
    emit ready();
    emit checkFinished(true);
}

void UnrealPanel::showPlayer() {
    if (!reader_) return;
    std::vector<std::int64_t> offsets;
    const mmod::Address pawn = reader_->player_pawn(&offsets);
    if (!pawn) {
        statusLabel_->setText(tr("No player character right now (in a menu or loading?)."));
        return;
    }
    const auto& main = reader_->main_module();
    setRoot({main.name, reader_->gworld() - main.base, offsets},
            QString::fromStdString(reader_->object_name(pawn)));
}

void UnrealPanel::showWorld() {
    if (!reader_ || !reader_->gworld()) return;
    const auto& main = reader_->main_module();
    setRoot({main.name, reader_->gworld() - main.base, {0}},
            QString::fromStdString(reader_->object_name(reader_->world())));
}

bool UnrealPanel::showPath(const QString& path) {
    if (!reader_ || !process_) return false;
    QString text = path.trimmed();
    while (!text.isEmpty()) {
        const auto target = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.toStdString());
        if (target && target->is_object) {
            setRoot(target->path, QString::fromStdString(target->description));
            return true;
        }
        const int dot = text.lastIndexOf(QLatin1Char('.'));
        if (dot < 0) break;
        text.truncate(dot);  // a field: show the object that holds it
    }
    return false;
}

bool UnrealPanel::isEditable(QTreeWidgetItem* item) const {
    const auto it = item ? nodes_.find(item) : nodes_.end();
    return it != nodes_.end() && it->second.kind == Kind::Field && valueTypeOf(it->second.property).has_value() && process_;
}

bool UnrealPanel::setValue(QTreeWidgetItem* item, const QString& text, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    if (!isEditable(item)) return fail(tr("This field can't be edited here."));
    const auto& node = nodes_.at(item);
    const auto& property = node.property;
    const auto at = mmod::resolve(*process_, modules_, node.path);
    if (!at) return fail(tr("The field can't be followed right now."));
    if (property.type == "BoolProperty") {
        const QString t = text.trimmed().toLower();
        bool on = false;
        if (t == "true" || t == "1" || t == "yes" || t == "on") {
            on = true;
        } else if (!(t == "false" || t == "0" || t == "no" || t == "off")) {
            return fail(tr("Enter true or false."));
        }
        const mmod::Address byte = *at + static_cast<mmod::Address>(property.bool_byte_offset);
        const auto current = process_->read<std::uint8_t>(byte);
        if (!current) return fail(tr("Couldn't read the field."));
        const std::uint8_t mask = property.bool_mask ? property.bool_mask : 0xFF;
        const std::uint8_t next = on ? static_cast<std::uint8_t>(*current | mask) : static_cast<std::uint8_t>(*current & ~mask);
        if (!process_->write(byte, next)) return fail(tr("The write failed."));
    } else {
        const auto type = valueTypeOf(property);
        try {
            const auto parsed = mmod::parse_value(type->first, text.trimmed().toStdString());
            if (static_cast<int>(parsed.bytes.size()) != type->second) throw std::invalid_argument("Wrong size for this field.");
            if (!process_->write(*at, parsed.bytes.data(), parsed.bytes.size())) return fail(tr("The write failed."));
        } catch (const std::invalid_argument& e) {
            return fail(QString::fromUtf8(e.what()));
        }
    }
    emit logMessage(tr("Set %1 to %2.").arg(describe(item), text.trimmed()));
    refreshValues();
    return true;
}

void UnrealPanel::editValue(QTreeWidgetItem* item) {
    if (!isEditable(item)) return;
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Change value"), tr("New value for %1:").arg(describe(item)),
                                               QLineEdit::Normal, item->text(ValueColumn).section(QLatin1Char(' '), 0, 0), &ok);
    if (!ok) return;
    QString error;
    if (!setValue(item, text, &error)) QMessageBox::warning(this, tr("Change value"), error);
}

void UnrealPanel::searchFor(const QString& text) {
    if (!reader_ || searching_) return;
    searchEdit_->setText(text);
    search();
}

void UnrealPanel::search() {
    if (!reader_ || searching_) return;
    searching_ = true;
    updateControls();
    statusLabel_->setText(tr("Searching %L1 objects…").arg(reader_->object_count()));
    const auto reader = reader_;
    const std::string text = searchEdit_->text().trimmed().toStdString();
    searchWatcher_->setFuture(QtConcurrent::run([reader, text] { return reader->find_objects(text, 1000); }));
}

void UnrealPanel::finishSearch() {
    if (!searching_) return;
    searching_ = false;
    const auto found = searchWatcher_->result();
    searchResults_->setRowCount(static_cast<int>(found.size()));
    for (int row = 0; row < static_cast<int>(found.size()); ++row) {
        const auto& o = found[static_cast<std::size_t>(row)];
        auto* name = new QTableWidgetItem(QString::fromStdString(o.name));
        name->setData(kAddressRole, static_cast<qulonglong>(o.address));
        searchResults_->setItem(row, 0, name);
        searchResults_->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(o.class_name)));
    }
    searchResults_->setVisible(true);
    statusLabel_->setText(found.size() >= 1000 ? tr("Showing the first 1,000 matches. Double-click one to browse it.")
                                               : tr("%n match(es). Double-click one to browse it.", nullptr,
                                                    static_cast<int>(found.size())));
    updateControls();
}

void UnrealPanel::setRoot(const mmod::PointerPath& objectPath, const QString& label) {
    tree_->clear();
    nodes_.clear();
    const auto object = mmod::resolve(*process_, modules_, objectPath);
    auto* root = new QTreeWidgetItem(tree_);
    root->setText(NameColumn, label);
    root->setText(TypeColumn, object ? QString::fromStdString(reader_->class_name(*object)) : QString());
    root->setText(ValueColumn, object ? formatAddress(*object) : tr("(can't be followed)"));
    if (!objectPath.module.empty()) {
        root->setToolTip(NameColumn, tr("Reached from a game file through a pointer chain, so fields added to the "
                                        "address list keep working after a restart."));
    } else {
        root->setToolTip(NameColumn, tr("Found by search: fields are added by absolute address and change on restart. "
                                        "Use the pointer scanner to find a stable chain."));
    }
    nodes_[root] = Node{Kind::Object, objectPath, {}, false};
    root->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    root->setExpanded(true);  // populates through itemExpanded
    tree_->setCurrentItem(root);
    emit logMessage(tr("Browsing %1.").arg(label));
}

QTreeWidgetItem* UnrealPanel::addFieldItem(QTreeWidgetItem* parent, const mmod::PointerPath& path,
                                           const mmod::unreal::Property& property) {
    auto* item = new QTreeWidgetItem(parent);
    item->setText(NameColumn, QString::fromStdString(property.name));
    item->setText(TypeColumn, typeText(property, *reader_));
    item->setToolTip(NameColumn, item->text(NameColumn));
    item->setToolTip(TypeColumn, item->text(TypeColumn));
    item->setText(OffsetColumn, QStringLiteral("0x") + QString::number(property.offset, 16).toUpper());
    if (expandable(property)) item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    nodes_[item] = Node{Kind::Field, path, property, false};
    return item;
}

void UnrealPanel::populate(QTreeWidgetItem* item) {
    auto it = nodes_.find(item);
    if (it == nodes_.end() || it->second.populated || !reader_) return;
    it->second.populated = true;
    const Node node = it->second;  // copy: adding children rehashes nodes_

    // Where an object's fields start, as a path.
    std::optional<mmod::PointerPath> objectPath;
    std::vector<mmod::unreal::Property> children;
    if (node.kind == Kind::Object) {
        objectPath = node.path;
    } else if (node.property.type == "ObjectProperty") {
        objectPath = deref(node.path);
    }
    if (objectPath) {
        const auto object = mmod::resolve(*process_, modules_, *objectPath);
        if (!object || !*object || !reader_->is_object(*object)) {
            item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
            return;
        }
        for (const auto& p : reader_->properties(reader_->class_of(*object))) {
            addFieldItem(item, withOffset(*objectPath, p.offset), p);
        }
    } else if (node.property.is_struct()) {
        for (const auto& p : reader_->properties(node.property.struct_type)) {
            addFieldItem(item, withOffset(node.path, p.offset), p);
        }
    } else if (node.property.is_array() && node.property.inner) {
        // TArray: { T* Data; int32 Num; int32 Max; }. Element i: read Data, add i * size.
        const auto at = mmod::resolve(*process_, modules_, node.path);
        const std::int32_t count = at ? process_->read<std::int32_t>(*at + 8).value_or(0) : 0;
        auto inner = reader_->read_property(node.property.inner);
        inner.offset = 0;
        for (std::int32_t i = 0; i < std::min(count, kMaxArrayElements); ++i) {
            auto element = inner;
            element.name = "[" + std::to_string(i) + "]";
            auto path = node.path;
            path.offsets.push_back(static_cast<std::int64_t>(i) * inner.element_size);
            QTreeWidgetItem* child = addFieldItem(item, path, element);
            child->setText(OffsetColumn, QStringLiteral("+0x") + QString::number(i * inner.element_size, 16).toUpper());
        }
        if (count > kMaxArrayElements) {
            auto* more = new QTreeWidgetItem(item);
            more->setText(NameColumn, tr("… %L1 more").arg(count - kMaxArrayElements));
        }
    } else if ((node.property.is_map() && node.property.map_key && node.property.map_value) ||
               (node.property.is_set() && node.property.inner)) {
        // TMap / TSet: entries live in a sparse array; skip the free slots. A map entry is shown
        // as its value, named after its key: "[Walking] = 250".
        const auto at = mmod::resolve(*process_, modules_, node.path);
        const bool isMap = node.property.is_map();
        const auto used = at ? reader_->map_entries(*at, node.property, kMaxArrayElements) : std::vector<mmod::unreal::MapEntry>{};
        auto value = reader_->read_property(isMap ? node.property.map_value : node.property.inner);
        value.offset = 0;
        for (const auto& entry : used) {
            auto element = value;
            element.name = "[" + entry.key + "]";
            auto path = node.path;
            const std::int64_t offset = static_cast<std::int64_t>(entry.slot) * node.property.map_stride +
                                        (isMap ? node.property.map_value_offset : 0);
            path.offsets.push_back(offset);
            QTreeWidgetItem* child = addFieldItem(item, path, element);
            child->setText(OffsetColumn, QStringLiteral("+0x") + QString::number(offset, 16).toUpper());
        }
        const std::int32_t count = at ? reader_->container_count(*at) : 0;
        if (count > static_cast<std::int32_t>(used.size())) {
            auto* more = new QTreeWidgetItem(item);
            more->setText(NameColumn, tr("… %L1 more").arg(count - static_cast<std::int32_t>(used.size())));
        }
    }
    if (item->childCount() == 0) item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
    refreshValues();
    // Fit the name column to what's shown, within reason.
    tree_->resizeColumnToContents(NameColumn);
    tree_->setColumnWidth(NameColumn, std::clamp(tree_->columnWidth(NameColumn), 240, 520));
}

void UnrealPanel::refreshValues() {
    if (!reader_ || !process_) return;
    for (auto& [item, node] : nodes_) {
        if (node.kind != Kind::Field) continue;
        // Only rows that can be seen (their parents are expanded).
        bool visible = true;
        for (auto* p = item->parent(); p; p = p->parent()) visible = visible && p->isExpanded();
        if (!visible) continue;
        const auto at = mmod::resolve(*process_, modules_, node.path);
        QString text;
        if (at) {
            const mmod::Address container = *at - static_cast<mmod::Address>(node.property.offset);
            text = QString::fromStdString(reader_->format_value(container, node.property));
            if (node.property.enum_type && node.property.element_size == 1) {
                const std::string name = reader_->enum_name(node.property.enum_type, process_->read<std::uint8_t>(*at).value_or(0));
                if (!name.empty()) text += QStringLiteral(" (%1)").arg(QString::fromStdString(name));
            }
        } else {
            text = tr("(can't be followed)");
        }
        if (item->text(ValueColumn) != text) {
            item->setText(ValueColumn, text);
            item->setToolTip(ValueColumn, text);
        }
    }
}

std::optional<std::pair<mmod::ValueType, int>> UnrealPanel::valueTypeOf(const mmod::unreal::Property& p) const {
    using mmod::ValueType;
    const std::string& t = p.type;
    if (t == "BoolProperty") return std::pair{ValueType::Bool, 1};
    if (t == "Int8Property" || t == "ByteProperty") return std::pair{ValueType::Int8, 1};
    if (t == "EnumProperty" && p.element_size == 1) return std::pair{ValueType::Int8, 1};
    if (t == "Int16Property" || t == "UInt16Property") return std::pair{ValueType::Int16, 2};
    if (t == "IntProperty" || t == "UInt32Property") return std::pair{ValueType::Int32, 4};
    if (t == "Int64Property" || t == "UInt64Property") return std::pair{ValueType::Int64, 8};
    if (t == "FloatProperty") return std::pair{ValueType::Float, 4};
    if (t == "DoubleProperty") return std::pair{ValueType::Double, 8};
    return std::nullopt;
}

QString UnrealPanel::describe(QTreeWidgetItem* item) const {
    QStringList parts;
    for (auto* i = item; i; i = i->parent()) parts.prepend(i->text(NameColumn));
    return parts.join(QLatin1Char('.')).replace(QStringLiteral(".["), QStringLiteral("["));
}

void UnrealPanel::addSelectedToList() {
    auto* item = tree_->currentItem();
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end() || it->second.kind != Kind::Field) return;
    const auto& property = it->second.property;
    if (property.type == "StrProperty") {
        // FString: { TCHAR* Data; int32 Num; ... }. The text is at Data; keep its current length.
        const auto at = mmod::resolve(*process_, modules_, it->second.path);
        const std::int32_t num = at ? process_->read<std::int32_t>(*at + 8).value_or(0) : 0;
        auto path = it->second.path;
        path.offsets.push_back(0);
        emit addPath(path, mmod::ValueType::Text16, std::clamp((num - 1) * 2, 2, 512), describe(item), 0);
        return;
    }
    const auto type = valueTypeOf(property);
    if (!type) return;
    auto path = it->second.path;
    if (property.type == "BoolProperty") path = withOffset(path, property.bool_byte_offset);
    emit addPath(path, type->first, type->second, describe(item), property.type == "BoolProperty" ? property.bool_mask : 0);
}

bool UnrealPanel::prepareCalls(QString* error) {
    if (!reader_ || !process_) {
        *error = tr("Attach to an Unreal Engine game first.");
        return false;
    }
    std::string why;
    if (!processEvent_ || processEventPid_ != process_->pid()) {
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &why);
        if (!pe) {
            *error = QString::fromStdString(why);
            return false;
        }
        processEvent_ = *pe;
        processEventPid_ = process_->pid();
    }
    helper_ = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &why);
    if (!helper_) {
        *error = tr("MMOD's helper couldn't go into the game: %1").arg(QString::fromStdString(why));
        return false;
    }
    return true;
}

UnrealCallDialog* UnrealPanel::openCallDialog(mmod::Address object, QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        else QMessageBox::warning(this, tr("Call a function"), problem);
        return nullptr;
    }
    auto functions = mmod::unreal::functions_of(*reader_, *process_, *processEvent_, object);
    const QString name = QString::fromStdString(reader_->object_name(object));
    auto* dialog = new UnrealCallDialog(
        name, std::move(functions),
        [this, object](const mmod::unreal::UFunctionInfo& function, const std::vector<std::string>& arguments,
                       QString* why) -> std::optional<std::string> {
            QString problem;
            if (!prepareCalls(&problem)) {
                *why = problem;
                return std::nullopt;
            }
            std::string error;
            const auto result = mmod::unreal::call_function(*reader_, *process_, *helper_, *processEvent_, object, function,
                                                            arguments, &error);
            if (!result) {
                *why = QString::fromStdString(error);
                return std::nullopt;
            }
            emit logMessage(tr("Called %1 on %2%3.")
                                .arg(QString::fromStdString(function.name), QString::fromStdString(reader_->object_name(object)),
                                     result->empty() ? QString() : tr(": %1").arg(QString::fromStdString(*result))));
            return result;
        },
        this);
    dialog->show();
    return dialog;
}

bool UnrealPanel::setMovement(bool fly, bool throughWalls, QString* error) {
    QString problem;
    const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
    if (!pawn) {
        if (error) *error = tr("There's no player right now (is a level loaded?).");
        return false;
    }
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return false;
    }
    std::string why;
    if (!mmod::unreal::set_move_state(*reader_, *process_, *helper_, *processEvent_, pawn, {fly, !throughWalls}, &why)) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    emit logMessage(tr("The player %1%2.").arg(fly ? tr("flies") : tr("walks"), throughWalls ? tr(", through walls") : QString()));
    return true;
}

TeleportDialog* UnrealPanel::openTeleport(QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return nullptr;
    }
    TeleportDialog::Mover mover;
    mover.what = tr("the player");
    mover.gameKey = QString::fromStdWString(process_->name());
    mover.units = tr("Unreal units are centimetres; Z is up.");
    mover.level = [this]() -> QString {
        return reader_ && reader_->world() ? QString::fromStdString(reader_->object_name(reader_->world())) : QString();
    };
    // The player as it is now (it changes when the game loads a level or respawns).
    auto player = [this](QString* why) -> mmod::Address {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        if (!pawn) *why = tr("There's no player right now (is a level loaded?).");
        return pawn;
    };
    mover.get = [this, player](QString* why) -> std::optional<mmod::unreal::Position> {
        const mmod::Address pawn = player(why);
        if (!pawn || !prepareCalls(why)) return std::nullopt;
        std::string e;
        const auto at = mmod::unreal::actor_location(*reader_, *process_, *helper_, *processEvent_, pawn, &e);
        if (!at) *why = QString::fromStdString(e);
        return at;
    };
    mover.set = [this, player](const mmod::unreal::Position& to, QString* why) {
        const mmod::Address pawn = player(why);
        if (!pawn || !prepareCalls(why)) return false;
        std::string e;
        if (!mmod::unreal::set_actor_location(*reader_, *process_, *helper_, *processEvent_, pawn, to, &e)) {
            *why = QString::fromStdString(e);
            return false;
        }
        emit logMessage(tr("Teleported the player to %1.").arg(QString::fromStdString(to.text())));
        return true;
    };
    auto* dialog = new TeleportDialog(std::move(mover), this);
    dialog->show();
    return dialog;
}

void UnrealPanel::flyTick() {
    if (!reader_ || !process_ || !fly_->isChecked()) {
        flyKeys_->stop();
        return;
    }
    // Only while the game is the window in front: the keys are the player's in-game keys then.
    DWORD front = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &front);
    if (front != process_->pid()) return;
    const bool up = GetAsyncKeyState(VK_SPACE) & 0x8000;
    const bool down = (GetAsyncKeyState(VK_LCONTROL) & 0x8000) || (GetAsyncKeyState(VK_RCONTROL) & 0x8000);
    if (up == down) return;
    const mmod::Address pawn = reader_->player_pawn();
    std::string why;
    if (pawn) mmod::unreal::push_vertical(*reader_, *process_, pawn, up ? 1.0 : -1.0, &why);
}

std::optional<mmod::unreal::GroundTrace> UnrealPanel::groundTrace(QString* error) {
    {
        std::lock_guard hold(groundTrace_->lock);
        if (groundTrace_->trace) return groundTrace_->trace;
    }
    std::string e;
    auto trace = mmod::unreal::find_ground_trace(*reader_, *process_, *processEvent_, &e);
    if (!trace) {
        *error = QString::fromStdString(e);
        return std::nullopt;
    }
    std::lock_guard hold(groundTrace_->lock);
    groundTrace_->trace = trace;
    return trace;
}

QList<QPair<QString, QString>> UnrealPanel::namedFields(const QString& word) const {
    QList<QPair<QString, QString>> out;
    const mmod::Address pawn = reader_ && process_ ? reader_->player_pawn() : 0;
    if (!pawn) return out;
    // Only the last part's name counts (player.PlayerInventory.Ammo matches "ammo").
    for (const auto& f : mmod::unreal::snapshot_fields(*reader_, *process_, pawn, "player")) {
        const QString path = QString::fromStdString(f.path);
        if (path.section('.', -1).contains(word, Qt::CaseInsensitive)) out.append({path, QString::fromStdString(f.value)});
        if (out.size() >= 50) break;
    }
    return out;
}

bool UnrealPanel::addField(const QString& path, QString* error) {
    std::string why;
    const auto target = reader_ ? mmod::unreal::resolve_path(*reader_, *process_, modules_, path.toStdString(), &why) : std::nullopt;
    const auto type = target ? mmod::unreal::value_type_of(target->property) : std::nullopt;
    if (!target || !type) {
        *error = target ? tr("%1 isn't a number").arg(path) : QString::fromStdString(why);
        return false;
    }
    emit addPath(mmod::unreal::value_path(*target), type->first, type->second, path,
                 target->property.type == "BoolProperty" ? target->property.bool_mask : 0);
    return true;
}

QString UnrealPanel::saveUsmap(const QString& path, QString* error) {
    if (!reader_) {
        if (error) *error = tr("This isn't an Unreal Engine game MMOD can read.");
        return {};
    }
    mmod::unreal::UsmapSummary summary;
    if (!save_usmap(*reader_, path, &summary, error)) return {};
    return usmap_saved_text(path, summary);
}

bool UnrealPanel::setLens(double fov, double focus, double fstop, QString* error) {
    if (!freeCamera_ || !reader_ || !process_) {
        if (error) *error = tr("Tick Free camera first.");
        return false;
    }
    std::string e;
    if (!mmod::unreal::set_free_camera_lens(*reader_, *process_, *freeCamera_, fov, focus, fstop, &e)) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    lensLabel_->setText(focus > 0 ? tr("%1°, focus %2 m, f/%3").arg(qRound(fov)).arg(focus / 100.0, 0, 'f', focus < 1000 ? 1 : 0).arg(fstop, 0, 'f', 1)
                                  : tr("%1°").arg(qRound(fov)));
    return true;
}

bool UnrealPanel::setSun(double height, double direction, QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return false;
    }
    std::string e;
    if (suns_.empty() && !loadSuns(error)) return false;
    if (!mmod::unreal::set_suns(*reader_, *process_, *helper_, *processEvent_, suns_, height, direction, &e)) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    updateControls();
    return true;
}

bool UnrealPanel::loadSuns(QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return false;
    }
    std::string e;
    suns_ = mmod::unreal::find_suns(*reader_, *process_, *helper_, *processEvent_, &e);
    if (suns_.empty()) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    emit logMessage(tr("Sun: moving %n light(s); Sun back puts them where the game had them.", nullptr, static_cast<int>(suns_.size())));
    return true;
}

bool UnrealPanel::restoreSun(QString* error) {
    if (suns_.empty()) return true;
    QString problem;
    if (!prepareCalls(&problem)) {
        suns_.clear();  // the game is gone or can't be called: nothing to put back
        if (error) *error = problem;
        return false;
    }
    std::string e;
    const bool ok = mmod::unreal::restore_suns(*reader_, *process_, *helper_, *processEvent_, suns_, &e);
    suns_.clear();
    updateControls();
    if (!ok && error) *error = QString::fromStdString(e);
    if (ok) emit logMessage(tr("Sun: back where the game had it."));
    return ok;
}

std::optional<mmod::Address> UnrealPanel::spawnInFront(const QString& className, double metres, QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return std::nullopt;
    }
    std::string e;
    const auto front = mmod::unreal::in_front_of_player(*reader_, *process_, *helper_, *processEvent_, metres * 100.0, &e);
    std::optional<mmod::Address> actor;
    if (front) actor = mmod::unreal::spawn_actor(*reader_, *process_, *helper_, *processEvent_, className.toStdString(), front->first, front->second, &e);
    if (!actor) {
        if (error) *error = QString::fromStdString(e);
        return std::nullopt;
    }
    const QString shown = className.section(QLatin1Char('.'), -1);
    spawned_.emplace_back(*actor, shown);
    const auto& at = front->first;
    double away = metres;
    if (const auto me = mmod::unreal::fast_location(*reader_, *process_, reader_->player_pawn())) {
        away = std::hypot(at.x - me->x, at.y - me->y) / 100.0;
    }
    lastSpawnText_ = tr("Placed a %1 %2 m in front of the player, where they're looking (on the floor there).")
                         .arg(shown).arg(away, 0, 'f', 1);
    if (away < 2.5) lastSpawnText_ += QLatin1Char(' ') + tr("That's close: look down if it isn't in view.");
    emit logMessage(tr("Spawn: %1").arg(lastSpawnText_));
    return actor;
}

QStringList UnrealPanel::allClasses(const QString& text, QString* error) {
    if (registryClasses_.isEmpty()) {
        QString problem;
        if (!prepareCalls(&problem)) {
            if (error) *error = problem;
            return {};
        }
        std::string e;
        for (const auto& c : mmod::unreal::registry_classes(*reader_, *process_, *helper_, *processEvent_, &e)) {
            registryClasses_ << QString::fromStdString(c);
        }
        if (registryClasses_.isEmpty()) {
            if (error) *error = QString::fromStdString(e);
            return {};
        }
    }
    QStringList out;
    for (const auto& c : registryClasses_) {
        if (text.isEmpty() || c.contains(text, Qt::CaseInsensitive)) out << c;
    }
    return out;
}

bool UnrealPanel::removeSpawned(mmod::Address actor, QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return false;
    }
    std::string e;
    if (!mmod::unreal::remove_actor(*reader_, *process_, *helper_, *processEvent_, actor, &e)) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    std::erase_if(spawned_, [actor](const auto& s) { return s.first == actor; });
    return true;
}

QDialog* UnrealPanel::openSpawn(QString* error) {
    if (!reader_ || !process_ || !reader_->gworld()) {
        if (error) *error = tr("Attach to an Unreal Engine game with a level loaded first.");
        return nullptr;
    }
    if (spawnDialog_) {
        spawnDialog_->raise();
        spawnDialog_->activateWindow();
        return spawnDialog_;
    }
    auto* dialog = new QDialog(this);
    spawnDialog_ = dialog;
    dialog->setObjectName(QStringLiteral("spawnDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Spawn"));
    dialog->resize(560, 520);
    auto* layout = new QVBoxLayout(dialog);
    auto* intro = new QLabel(tr("Find a class the game has loaded (only those can be placed: things already in the level "
                                "or that the game has used), then Place puts a new one where the player is looking. Some "
                                "classes need the game's own setup and do nothing, or fall through the floor."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* row = new QHBoxLayout;
    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("spawnSearch"));
    search->setPlaceholderText(tr("Part of a class name, e.g. Pickup, Vehicle, BP_"));
    search->setClearButtonEnabled(true);
    auto* find = new QPushButton(tr("Find"));
    find->setObjectName(QStringLiteral("spawnFind"));
    row->addWidget(search, 1);
    row->addWidget(find);
    layout->addLayout(row);
    auto* everything = new QCheckBox(tr("Also classes the game hasn't loaded yet (from its list of assets; loaded when placed)"));
    everything->setObjectName(QStringLiteral("spawnAllClasses"));
    everything->setToolTip(tr("Blueprint classes from the game's own list of what it has. Placing one loads it first, as the "
                              "game would. Many are parts of other things (attachments, effects) that do little alone."));
    layout->addWidget(everything);
    auto* classes = new QListWidget;
    classes->setObjectName(QStringLiteral("spawnClasses"));
    layout->addWidget(classes, 1);
    auto* placeRow = new QHBoxLayout;
    auto* distance = new QDoubleSpinBox;
    distance->setObjectName(QStringLiteral("spawnDistance"));
    distance->setRange(0.5, 100);
    distance->setValue(3);
    distance->setSuffix(tr(" m away at most"));
    distance->setToolTip(tr("How far along where the player looks it may go; nearer if something is in the way."));
    auto* place = new QPushButton(tr("Place"));
    place->setObjectName(QStringLiteral("spawnPlace"));
    placeRow->addWidget(distance);
    placeRow->addStretch(1);
    placeRow->addWidget(place);
    layout->addLayout(placeRow);
    layout->addWidget(new QLabel(tr("Placed:")));
    auto* placed = new QListWidget;
    placed->setObjectName(QStringLiteral("spawnPlaced"));
    placed->setMaximumHeight(110);
    layout->addWidget(placed);
    auto* removeRow = new QHBoxLayout;
    auto* remove = new QPushButton(tr("Remove"));
    remove->setObjectName(QStringLiteral("spawnRemove"));
    auto* removeAll = new QPushButton(tr("Remove all"));
    removeAll->setObjectName(QStringLiteral("spawnRemoveAll"));
    removeRow->addStretch(1);
    removeRow->addWidget(remove);
    removeRow->addWidget(removeAll);
    layout->addLayout(removeRow);
    auto* status = new QLabel;
    status->setObjectName(QStringLiteral("spawnStatus"));
    status->setWordWrap(true);
    layout->addWidget(status);

    auto showPlaced = [this, placed] {
        placed->clear();
        for (const auto& [actor, name] : spawned_) {
            auto* item = new QListWidgetItem(name, placed);
            item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(actor));
        }
    };
    showPlaced();
    auto runFind = [this, search, classes, status, everything] {
        classes->clear();
        if (!reader_) return status->setText(tr("Attach to an Unreal Engine game first."));
        const QString text = search->text().trimmed();
        const auto found = mmod::unreal::spawnable_classes(*reader_, text.toStdString(), 500);
        QSet<QString> loaded;
        for (const auto& name : found) {
            const QString n = QString::fromStdString(name);
            loaded.insert(n);
            auto* item = new QListWidgetItem(n, classes);
            item->setData(Qt::UserRole, n);
        }
        int more = 0;
        if (everything->isChecked()) {
            QString why;
            const QStringList all = allClasses(text, &why);
            if (all.isEmpty() && !why.isEmpty()) return status->setText(why);
            for (const auto& path : all) {
                const QString n = path.section(QLatin1Char('.'), -1);
                if (loaded.contains(n) || more >= 2000) continue;
                auto* item = new QListWidgetItem(tr("%1 (not loaded)").arg(n), classes);
                item->setData(Qt::UserRole, path);
                item->setToolTip(path);
                ++more;
            }
        }
        const int total = static_cast<int>(found.size()) + more;
        status->setText(total == 0 ? tr("No class has that in its name.")
                                   : tr("%n class(es); pick one and press Place.", nullptr, total));
    };
    connect(find, &QPushButton::clicked, dialog, runFind);
    connect(search, &QLineEdit::returnPressed, dialog, runFind);
    auto placeIt = [this, classes, distance, status, showPlaced] {
        auto* item = classes->currentItem();
        if (!item) return status->setText(tr("Pick a class first."));
        QString why;
        const QString what = item->data(Qt::UserRole).toString();
        if (spawnInFront(what, distance->value(), &why)) {
            status->setText(lastSpawnText_);
            showPlaced();
        } else {
            status->setText(why);
        }
    };
    connect(place, &QPushButton::clicked, dialog, placeIt);
    connect(classes, &QListWidget::itemDoubleClicked, dialog, placeIt);
    connect(remove, &QPushButton::clicked, dialog, [this, placed, status, showPlaced] {
        auto* item = placed->currentItem();
        if (!item) return status->setText(tr("Pick something placed first."));
        QString why;
        if (!removeSpawned(item->data(Qt::UserRole).toULongLong(), &why)) status->setText(why);
        showPlaced();
    });
    connect(removeAll, &QPushButton::clicked, dialog, [this, status, showPlaced] {
        QString why;
        const auto all = spawned_;
        for (const auto& s : all) {
            if (!removeSpawned(s.first, &why)) status->setText(why);
        }
        showPlaced();
    });
    dialog->show();
    return dialog;
}

QDialog* UnrealPanel::openChanges(QString* error) {
    if (!reader_ || !process_) {
        if (error) *error = tr("Attach to an Unreal Engine game first.");
        return nullptr;
    }
    auto* dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("changesDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("What changed?"));
    dialog->resize(760, 560);
    auto* layout = new QVBoxLayout(dialog);
    auto* intro = new QLabel(tr("1. Take a snapshot. 2. Do something in the game (fire a shot, pick something up, get "
                                "hurt). 3. Compare: the player's numbers that changed, and what they were. Double-click "
                                "one to add it to the address list."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* row = new QHBoxLayout;
    auto* snap = new QPushButton(tr("Take snapshot"));
    snap->setObjectName(QStringLiteral("changesSnapshot"));
    auto* compare = new QPushButton(tr("Compare"));
    compare->setObjectName(QStringLiteral("changesCompare"));
    compare->setEnabled(false);
    auto* filter = new QLineEdit;
    filter->setObjectName(QStringLiteral("changesFilter"));
    filter->setPlaceholderText(tr("Only fields containing… (e.g. ammo)"));
    filter->setClearButtonEnabled(true);
    row->addWidget(snap);
    row->addWidget(compare);
    row->addWidget(filter, 1);
    layout->addLayout(row);
    auto* table = new QTableWidget(0, 3);
    table->setObjectName(QStringLiteral("changesTable"));
    table->setHorizontalHeaderLabels({tr("Field"), tr("Before"), tr("Now")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->verticalHeader()->hide();
    layout->addWidget(table, 1);
    auto* status = new QLabel(tr("No snapshot yet."));
    status->setObjectName(QStringLiteral("changesStatus"));
    layout->addWidget(status);

    auto snapshot = std::make_shared<std::vector<mmod::unreal::FieldValue>>();
    auto changes = std::make_shared<std::vector<mmod::unreal::FieldChange>>();
    auto show = [table, filter, changes, status] {
        const QString f = filter->text().trimmed();
        table->setRowCount(0);
        for (const auto& c : *changes) {
            const QString path = QString::fromStdString(c.path);
            if (!f.isEmpty() && !path.contains(f, Qt::CaseInsensitive)) continue;
            const int r = table->rowCount();
            table->insertRow(r);
            table->setItem(r, 0, new QTableWidgetItem(path));
            table->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(c.before)));
            table->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(c.after)));
        }
        status->setText(tr("%n field(s) changed since the snapshot.", nullptr, static_cast<int>(changes->size())) +
                        (f.isEmpty() ? QString() : tr(" %n shown.", nullptr, table->rowCount())));
    };
    auto read = [this]() -> std::vector<mmod::unreal::FieldValue> {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        if (!pawn) return {};
        return mmod::unreal::snapshot_fields(*reader_, *process_, pawn, "player");
    };
    connect(snap, &QPushButton::clicked, dialog, [read, snapshot, changes, compare, status, table] {
        *snapshot = read();
        changes->clear();
        table->setRowCount(0);
        compare->setEnabled(!snapshot->empty());
        status->setText(snapshot->empty() ? QObject::tr("There's no player right now (is a level loaded?).")
                                          : QObject::tr("Snapshot of %n value(s). Now do something in the game, then Compare.",
                                                        nullptr, static_cast<int>(snapshot->size())));
    });
    connect(compare, &QPushButton::clicked, dialog, [read, snapshot, changes, show] {
        *changes = mmod::unreal::compare_fields(*snapshot, read());
        show();
    });
    connect(filter, &QLineEdit::textChanged, dialog, show);
    connect(table, &QTableWidget::cellDoubleClicked, dialog, [this, table](int r) {
        const QString path = table->item(r, 0)->text();
        std::string why;
        const auto target = mmod::unreal::resolve_path(*reader_, *process_, modules_, path.toStdString(), &why);
        const auto type = target ? mmod::unreal::value_type_of(target->property) : std::nullopt;
        if (!target || !type) {
            QMessageBox::warning(this, tr("What changed?"), target ? tr("%1 can't be added.").arg(path) : QString::fromStdString(why));
            return;
        }
        emit addPath(mmod::unreal::value_path(*target), type->first, type->second, path,
                     target->property.type == "BoolProperty" ? target->property.bool_mask : 0);
        emit logMessage(tr("Added %1 to the address list.").arg(path));
    });
    dialog->show();
    return dialog;
}

bool UnrealPanel::setFreeCamera(bool on, QString* error) {
    if (!on) {
        if (freeCamThread_.joinable()) {
            freeCamRun_ = false;
            freeCamThread_.join();
        }
        if (freeCamera_ && reader_ && process_) {
            QString problem;
            std::string e;
            if (prepareCalls(&problem)) mmod::unreal::stop_free_camera(*reader_, *process_, *helper_, *processEvent_, *freeCamera_, &e);
            emit logMessage(tr("Free camera off: the player's own view is back."));
        }
        freeCamera_.reset();
        lensLabel_->clear();
        updateControls();
        return true;
    }
    if (freeCamera_) return true;
    if (!prepareCalls(error)) return false;
    std::string e;
    freeCamera_ = mmod::unreal::start_free_camera(*reader_, *process_, *helper_, *processEvent_, &e);
    if (!freeCamera_) {
        if (error) *error = QString::fromStdString(e);
        return false;
    }
    emit logMessage(tr("Free camera on: WASD, Space and Ctrl move it while the game is in front (Shift: faster)."));
    if (const auto fov = mmod::unreal::free_camera_fov(*reader_, *process_, *freeCamera_)) {
        const QSignalBlocker block(fovSlider_);
        fovSlider_->setValue(qRound(*fov));
        focusSlider_->setValue(0);
        lensLabel_->setText(tr("%1°").arg(qRound(*fov)));
    }
    updateControls();
    // Moving it: keys read while the game is in front, the camera moved about sixty times a second
    // (its own helper connection, off the window's thread).
    freeCamRun_ = true;
    freeCamThread_ = std::thread([this, reader = reader_, process = process_, pe = *processEvent_, cam = *freeCamera_]() mutable {
        std::string e;
        auto helper = mmod::HelperConnection::load(*process, mmod::ModuleMap(process->modules()), mmod::default_helper_path(), &e);
        if (!helper) return;
        auto held = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
        auto last = std::chrono::steady_clock::now();
        while (freeCamRun_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            const auto now = std::chrono::steady_clock::now();
            const double dt = std::min(std::chrono::duration<double>(now - last).count(), 0.1);
            last = now;
            const auto rot = mmod::unreal::view_rotation(*reader, *process, cam);
            if (!rot) continue;
            DWORD front = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &front);
            mmod::unreal::Position at = cam.at;
            if (front == process->pid()) {
                // Where the view looks (pitch, yaw in degrees): forward, right and up.
                const double p = rot->x * 3.14159265358979 / 180, y = rot->y * 3.14159265358979 / 180;
                const double fx = std::cos(p) * std::cos(y), fy = std::cos(p) * std::sin(y), fz = std::sin(p);
                const double rx = -std::sin(y), ry = std::cos(y);
                const double ahead = (held('W') ? 1 : 0) - (held('S') ? 1 : 0);
                const double side = (held('D') ? 1 : 0) - (held('A') ? 1 : 0);
                const double up = (held(VK_SPACE) ? 1 : 0) - (held(VK_CONTROL) ? 1 : 0);
                const double speed = (held(VK_SHIFT) ? 4000.0 : 1000.0) * dt;  // 10 m/s, 40 with Shift
                at.x += (fx * ahead + rx * side) * speed;
                at.y += (fy * ahead + ry * side) * speed;
                at.z += (fz * ahead + up) * speed;
            }
            mmod::unreal::move_free_camera(*reader, *process, *helper, pe, cam, at, *rot, &e);
        }
    });
    return true;
}

MapDialog* UnrealPanel::openMap(QString* error) {
    if (!reader_ || !process_) {
        if (error) *error = tr("Attach to an Unreal Engine game first.");
        return nullptr;
    }
    if (mapDialog_) {
        mapDialog_->raise();
        mapDialog_->activateWindow();
        return mapDialog_;
    }
    MapDialog::Hooks hooks;
    // Read from memory, off the window's thread (the reader is safe to share; setProcess waits for it).
    // ProcessEvent is found from memory (nothing goes into the game yet), so the ground trace can be
    // got ready with the actors.
    if (!processEvent_ || processEventPid_ != process_->pid()) {
        std::string why;
        if (const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &why)) {
            processEvent_ = *pe;
            processEventPid_ = process_->pid();
        }
    }
    hooks.actors = [reader = reader_, process = process_, pe = processEvent_, shared = groundTrace_] {
        if (pe) {
            std::string ignored;
            auto trace = mmod::unreal::find_ground_trace(*reader, *process, *pe, &ignored);
            std::lock_guard hold(shared->lock);
            if (!shared->trace) shared->trace = std::move(trace);
        }
        return mmod::unreal::actor_positions(*reader, *process);
    };
    hooks.player = [this]() -> std::optional<mmod::unreal::Position> {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        if (!pawn) return std::nullopt;
        return mmod::unreal::fast_location(*reader_, *process_, pawn);
    };
    hooks.ground = [this](double x, double y, double fromZ, double toZ, QString* why) -> std::optional<double> {
        if (!prepareCalls(why)) return std::nullopt;
        std::string e;
        const auto trace = groundTrace(why);
        if (!trace) return std::nullopt;
        const auto z = mmod::unreal::ground_height(*reader_, *process_, *helper_, *processEvent_, *trace, x, y, fromZ, toZ, &e);
        if (!z) *why = QString::fromStdString(e);
        return z;
    };
    hooks.teleport = [this](const mmod::unreal::Position& to, QString* why) {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        if (!pawn) {
            *why = tr("There's no player right now (is a level loaded?).");
            return false;
        }
        if (!prepareCalls(why)) return false;
        std::string e;
        if (!mmod::unreal::set_actor_location(*reader_, *process_, *helper_, *processEvent_, pawn, to, &e)) {
            *why = QString::fromStdString(e);
            return false;
        }
        emit logMessage(tr("Teleported the player to %1 (from the map).").arg(QString::fromStdString(to.text())));
        return true;
    };
    // The game view: a camera above the player, and the game's own picture.
    hooks.cameraOn = [this](const mmod::unreal::Position& at, QSize picture, QString* why) {
        if (!prepareCalls(why)) return false;
        std::string e;
        if (overhead_ && reader_->is_object(overhead_->camera)) {
            if (!mmod::unreal::move_overhead(*reader_, *process_, *helper_, *processEvent_, *overhead_, at, &e)) {
                *why = QString::fromStdString(e);
                return false;
            }
        } else {
            if (picture.isEmpty()) picture = QSize(960, 540);
            // Odd sizes, which nothing else in a game uses: the helper knows the camera's picture
            // on the graphics card by its size (it watches for it before the camera makes it).
            const int w = picture.width() | 1, h = picture.height() | 1;
            std::string liveName;
            std::string ignored;
            if (const auto reply = helper_->request("live start " + std::to_string(w) + " " + std::to_string(h), &ignored,
                                                    std::chrono::seconds(10));
                reply && reply->rfind("ok ", 0) == 0) {
                liveName = reply->substr(3);
            }
            overhead_ = mmod::unreal::start_overhead(*reader_, *process_, *helper_, *processEvent_, at, w, h, &e);
            if (!overhead_) {
                if (!liveName.empty()) helper_->request("live stop", &ignored, std::chrono::seconds(10));
                *why = QString::fromStdString(e);
                return false;
            }
            std::lock_guard hold(shots_->lock);
            shots_->liveName = liveName;
            shots_->live.reset();
            shots_->liveSeen = 0;
            shots_->liveMisses = 0;
            shots_->liveOn = !liveName.empty();
            emit logMessage(tr("Map: a camera is above the player for the game view."));
        }
        std::lock_guard hold(shots_->lock);
        shots_->camera = overhead_;
        shots_->aim.reset();
        return true;
    };
    hooks.cameraOff = [this] {
        {
            std::lock_guard hold(shots_->lock);
            shots_->camera.reset();
        }
        if (!overhead_) return;
        QString problem;
        std::string e;
        if (prepareCalls(&problem)) {
            if (!mmod::unreal::stop_overhead(*reader_, *process_, *helper_, *processEvent_, *overhead_, &e)) {
                emit logMessage(tr("Map: couldn't take the camera out (%1).").arg(QString::fromStdString(e)));
            }
            helper_->request("live stop", &e, std::chrono::seconds(10));  // the helper's watching ends
        }
        {
            std::lock_guard hold(shots_->lock);
            shots_->live.reset();
            shots_->liveName.clear();
            shots_->liveOn = false;
        }
        overhead_.reset();
        QFile::remove(QDir(QDir::tempPath()).filePath(QStringLiteral("MMOD/map-%1.png").arg(process_->pid())));
    };
    hooks.pick = [this](double u, double v, double aspect, const mmod::unreal::Position& from,
                        QString* why) -> std::optional<mmod::unreal::Position> {
        if (!overhead_ || !prepareCalls(why)) return std::nullopt;
        const auto trace = groundTrace(why);
        if (!trace) return std::nullopt;
        std::string e;
        mmod::unreal::OverheadCamera camera = *overhead_;
        camera.at = from;  // where it was for that picture
        const auto hit = mmod::unreal::pick_overhead(*reader_, *process_, *helper_, *processEvent_, *trace, camera, u, v, aspect, &e);
        if (!hit) *why = QString::fromStdString(e);
        return hit;
    };
    // A picture: the game draws one and saves it in MMOD's temporary folder; its brightness sets the
    // next one's exposure (scene captures come out dark or bright depending on the game).
    QDir().mkpath(QDir(QDir::tempPath()).filePath(QStringLiteral("MMOD")));
    hooks.frame = [reader = reader_, process = process_, pe = *processEvent_, shots = shots_,
                   folder = QDir::toNativeSeparators(QDir(QDir::tempPath()).filePath(QStringLiteral("MMOD"))).toStdString(),
                   file = QStringLiteral("map-%1.png").arg(process_->pid()).toStdString()](MapDialog::Look look) -> MapDialog::Picture {
        std::optional<mmod::unreal::OverheadCamera> camera;
        std::optional<mmod::unreal::Position> aim;
        {
            std::lock_guard hold(shots->lock);
            camera = shots->camera;
            aim = shots->aim;
        }
        if (!camera) return {};
        std::string e;
        if (!shots->helper) {
            shots->helper = mmod::HelperConnection::load(*process, mmod::ModuleMap(process->modules()), mmod::default_helper_path(), &e);
            if (!shots->helper) return {};
        }
        // Where the window wants the camera: moved there first, so the picture is from there.
        if (aim && (aim->x != camera->at.x || aim->y != camera->at.y || aim->z != camera->at.z) &&
            mmod::unreal::move_overhead(*reader, *process, *shots->helper, pe, *camera, *aim, &e)) {
            std::lock_guard hold(shots->lock);
            if (shots->camera) shots->camera->at = camera->at;
        }
        // Effects off: the raw map (the surfaces' own colours: no lighting, fog or particles).
        if (look.effects != shots->effectsShown) {
            mmod::unreal::set_overhead_raw(*reader, *process, *camera, !look.effects);
            shots->effectsShown = look.effects;
        }
        if (look.effects) mmod::unreal::set_overhead_exposure(*reader, *process, *camera, shots->exposure);
        QImage image;
        if (shots->liveOn) {
            // Live: the camera draws, and the helper hands over the picture as the game finishes
            // the frame (a few hundredths of a second, without holding the game up).
            std::string liveName;
            {
                std::lock_guard hold(shots->lock);
                liveName = shots->liveName;
            }
            if (!shots->live && !liveName.empty()) shots->live = mmod::LiveView::open(liveName, &e);
            if (shots->live && mmod::unreal::overhead_draw(*reader, *process, *shots->helper, pe, *camera, &e)) {
                // This drawing's picture (marked by the helper), not an earlier one.
                const std::uint32_t drawing = ++shots->drawings;
                std::string ignored;
                shots->helper->request("live want " + std::to_string(drawing), &ignored, std::chrono::seconds(5));
                mmod::LiveView::Frame frame;
                for (int wait = 0; wait < 100; ++wait) {
                    if (shots->live->latest(shots->liveSeen, &frame) && frame.drawing >= drawing) break;
                    frame.number = 0;
                    Sleep(3);
                }
                // A picture copied before the game drew into it is all black (the target's clear
                // colour): not shown, and not taken for how bright the scene is.
                bool drawn = false;
                for (std::size_t i = 0; i + 3 < frame.rgba.size() && !drawn; i += 4 * 97) {
                    drawn = frame.rgba[i] || frame.rgba[i + 1] || frame.rgba[i + 2];
                }
                if (frame.number) shots->liveSeen = frame.number;
                if (frame.number && drawn) {
                    shots->liveMisses = 0;
                    image = QImage(frame.rgba.data(), frame.width, frame.height, frame.width * 4, QImage::Format_RGBA8888)
                                .convertToFormat(QImage::Format_RGB32);
                } else if (++shots->liveMisses >= 4 && shots->liveSeen == 0) {
                    // Nothing has come (another kind of graphics, say): saved pictures from now on.
                    shots->liveOn = false;
                    shots->live.reset();
                    std::string ignored;
                    shots->helper->request("live stop", &ignored, std::chrono::seconds(10));
                }
            }
            if (image.isNull()) return {};
        } else {
            if (!mmod::unreal::overhead_draw(*reader, *process, *shots->helper, pe, *camera, &e) ||
                !mmod::unreal::overhead_save(*reader, *process, *shots->helper, pe, *camera, folder, file, &e)) {
                return {};
            }
            image = QImage(QString::fromStdString(folder + "\\" + file));
            if (image.isNull()) return {};
            image = image.convertToFormat(QImage::Format_RGB32);
        }
        if (!look.effects) {
            // The surfaces' colours come linear: made right for the screen (sRGB), no exposure needed.
            static const auto curve = [] {
                std::array<int, 256> c{};
                for (int i = 0; i < 256; ++i) {
                    const double v = i / 255.0;
                    c[i] = static_cast<int>(std::lround(255 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055)));
                }
                return c;
            }();
            for (int y = 0; y < image.height(); ++y) {
                auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
                for (int x = 0; x < image.width(); ++x) {
                    line[x] = qRgb(curve[qRed(line[x])], curve[qGreen(line[x])], curve[qBlue(line[x])]);
                }
            }
            return {image, camera->at};
        }
        double sum = 0;
        int n = 0;
        for (int y = 0; y < image.height(); y += 8) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); x += 8, ++n) sum += qGray(line[x]);
        }
        const double mean = n ? sum / n : 110;
        const double step = mean < 2 ? 2.0 : std::clamp(std::log2(110 / mean), -2.0, 2.0) * 0.6;
        shots->exposure = std::clamp(shots->exposure + step, -6.0, 14.0);
        return {image, camera->at};
    };
    hooks.live = [shots = shots_] { return shots->liveOn.load(); };
    hooks.pins = [this]() {
        std::vector<MapPin> pins;
        const QString level = reader_ && reader_->world() ? QString::fromStdString(reader_->object_name(reader_->world())) : QString();
        const auto json = QJsonDocument::fromJson(
                              QSettings().value("teleport/" + QString::fromStdWString(process_->name())).toByteArray())
                              .array();
        for (const auto& v : json) {
            const QJsonObject o = v.toObject();
            const QString spotLevel = o.value("level").toString();
            if (!spotLevel.isEmpty() && !level.isEmpty() && spotLevel != level) continue;  // another level's
            pins.push_back({o.value("name").toString(), {o.value("x").toDouble(), o.value("y").toDouble(), o.value("z").toDouble()}});
        }
        return pins;
    };
    hooks.aim = [shots = shots_](const mmod::unreal::Position& to) {
        std::lock_guard hold(shots->lock);
        shots->aim = to;
    };
    mapDialog_ = new MapDialog(std::move(hooks), this);
    mapDialog_->show();
    return mapDialog_;
}

bool UnrealPanel::runConsoleCommand(const QString& command, QString* error) {
    QString problem;
    std::string why;
    if (mmod::unreal::blocked_console_command(command.toStdString(), &why)) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return false;
    }
    if (!mmod::unreal::run_console_command(*reader_, *process_, *helper_, *processEvent_, command.trimmed().toStdString(), &why)) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    emit logMessage(tr("Console: ran \"%1\" in the game.").arg(command.trimmed()));
    return true;
}

QString UnrealPanel::unlockConsole(QString* error) {
    QString problem;
    if (!prepareCalls(&problem)) {
        if (error) *error = problem;
        return {};
    }
    std::string why;
    const auto done = mmod::unreal::unlock_console(*reader_, *process_, *helper_, *processEvent_, &why);
    if (!done) {
        if (error) *error = QString::fromStdString(why);
        return {};
    }
    emit logMessage(tr("Console: %1").arg(QString::fromStdString(*done)));
    return QString::fromStdString(*done);
}

void UnrealPanel::updateControls() {
    const bool ready = reader_ != nullptr;
    playerButton_->setEnabled(ready && reader_->gworld());
    worldButton_->setEnabled(ready && reader_->gworld());
    searchEdit_->setEnabled(ready);
    consoleEdit_->setEnabled(ready);
    consoleRun_->setEnabled(ready);
    unlockConsole_->setEnabled(ready);
    teleport_->setEnabled(ready);
    map_->setEnabled(ready);
    changes_->setEnabled(ready);
    usmap_->setEnabled(ready);
    spawn_->setEnabled(ready && reader_->gworld());
    for (auto* s : {fovSlider_, focusSlider_, blurSlider_}) s->setEnabled(ready && freeCameraOn());
    sunHeight_->setEnabled(ready);
    sunDirection_->setEnabled(ready);
    sunBack_->setEnabled(ready && !suns_.empty());
    fly_->setEnabled(ready);
    walls_->setEnabled(ready);
    freeCam_->setEnabled(ready);
    searchButton_->setEnabled(ready && !searching_);
    auto* item = tree_->currentItem();
    const auto it = item ? nodes_.find(item) : nodes_.end();
    addButton_->setEnabled(it != nodes_.end() && it->second.kind == Kind::Field &&
                           (valueTypeOf(it->second.property).has_value() || it->second.property.type == "StrProperty"));
}

}  // namespace mmod::app
