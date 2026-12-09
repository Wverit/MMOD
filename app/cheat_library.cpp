#include "cheat_library.hpp"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace mmod::app {
namespace {

// MMOD's own: each uses only what every Unreal game (and character) has, and puts back what it
// changed when switched off.
QList<LibraryCheat> builtIns() {
    QList<LibraryCheat> out;
    auto add = [&out](const QString& name, const QString& description, const QString& script) {
        out.append({name, description, QString(), script, true, QString()});
    };
    add(QStringLiteral("Fly"), QStringLiteral("Unreal: fly where you look; Space up, Ctrl down."),
        QStringLiteral("assert(unreal.fly(true))\n"
                       "createTimer(15, function()\n"
                       "  local up, down = isKeyDown('Space'), isKeyDown('Ctrl')\n"
                       "  if up ~= down then unreal.flyVertical(up and 1 or -1) end\n"
                       "end)\n"
                       "function onDisable() unreal.fly(false) end\n"));
    add(QStringLiteral("Fly through walls"), QStringLiteral("Unreal: fly and pass through walls; Space up, Ctrl down."),
        QStringLiteral("assert(unreal.fly(true, true))\n"
                       "createTimer(15, function()\n"
                       "  local up, down = isKeyDown('Space'), isKeyDown('Ctrl')\n"
                       "  if up ~= down then unreal.flyVertical(up and 1 or -1) end\n"
                       "end)\n"
                       "function onDisable() unreal.fly(false) end\n"));
    add(QStringLiteral("Slow motion"), QStringLiteral("Unreal: the whole world at half speed."),
        QStringLiteral("local before = unreal.gameSpeed() or 1\n"
                       "unreal.setGameSpeed(0.5)\n"
                       "function onDisable() unreal.setGameSpeed(before) end\n"));
    add(QStringLiteral("Double speed"), QStringLiteral("Unreal: the whole world twice as fast."),
        QStringLiteral("local before = unreal.gameSpeed() or 1\n"
                       "unreal.setGameSpeed(2)\n"
                       "function onDisable() unreal.setGameSpeed(before) end\n"));
    add(QStringLiteral("Fast character"), QStringLiteral("Unreal: only you move twice as fast (the world doesn't)."),
        QStringLiteral("local before = unreal.characterSpeed() or 1\n"
                       "assert(unreal.setCharacterSpeed(2))\n"
                       "function onDisable() unreal.setCharacterSpeed(before) end\n"));
    add(QStringLiteral("Super jump"), QStringLiteral("Unreal characters: jump three times as high."),
        QStringLiteral("local path = 'player.CharacterMovement.JumpZVelocity'\n"
                       "local before = assert(unreal.read(path))\n"
                       "unreal.write(path, before * 3)\n"
                       "function onDisable() unreal.write(path, before) end\n"));
    add(QStringLiteral("Moon gravity"), QStringLiteral("Unreal characters: fall slowly (a third of the gravity)."),
        QStringLiteral("local path = 'player.CharacterMovement.GravityScale'\n"
                       "local before = assert(unreal.read(path))\n"
                       "unreal.write(path, before / 3)\n"
                       "function onDisable() unreal.write(path, before) end\n"));
    add(QStringLiteral("Many jumps"), QStringLiteral("Unreal characters: jump again in the air (up to 10 times)."),
        QStringLiteral("local before = assert(unreal.read('player.JumpMaxCount'))\n"
                       "unreal.write('player.JumpMaxCount', 10)\n"
                       "function onDisable() unreal.write('player.JumpMaxCount', before) end\n"));
    add(QStringLiteral("Save spot and go back"),
        QStringLiteral("Unreal: F6 remembers where you are, F7 takes you back there."),
        QStringLiteral("local spot\n"
                       "createHotkey('F6', function() spot = {unreal.position()} print('Spot saved') end)\n"
                       "createHotkey('F7', function()\n"
                       "  if spot then unreal.teleport(spot[1], spot[2], spot[3]) else print('Press F6 first') end\n"
                       "end)\n"));
    add(QStringLiteral("Show FPS"), QStringLiteral("Unreal: the game's own frame-rate counter (stat fps)."),
        QStringLiteral("unreal.console('stat fps')\n"
                       "function onDisable() unreal.console('stat fps') end\n"));
    add(QStringLiteral("Hide HUD"),
        QStringLiteral("Unreal: hides what's drawn over the game (the HUD and the on-screen widgets) for screenshots, "
                       "e.g. with the free camera. Switching it off shows them again."),
        QStringLiteral("local pc = 'world.OwningGameInstance.LocalPlayers[0].PlayerController'\n"
                       "local hudWasShown = false\n"
                       "local ok, shown = pcall(unreal.read, pc .. '.MyHUD.bShowHUD')\n"
                       "if ok and shown then hudWasShown = unreal.write(pc .. '.MyHUD.bShowHUD', false) end\n"
                       "local hidden = {}\n"
                       "for _, w in ipairs(unreal.instances('UserWidget', 3000)) do\n"
                       "  local inView = unreal.call(w.address, 'IsInViewport')\n"
                       "  if inView and inView:find('true') then\n"
                       "    local before = (unreal.call(w.address, 'GetVisibility') or ''):match('ReturnValue = (.+)')\n"
                       "    if before and not before:find('Hidden') and not before:find('Collapsed')\n"
                       "        and unreal.call(w.address, 'SetVisibility', 'Hidden') then\n"
                       "      hidden[#hidden + 1] = {w.address, before}\n"
                       "    end\n"
                       "  end\n"
                       "end\n"
                       "print(('Hid %d widget(s) on screen%s'):format(#hidden, hudWasShown and ' and the HUD' or ''))\n"
                       "function onDisable()\n"
                       "  if hudWasShown then pcall(unreal.write, pc .. '.MyHUD.bShowHUD', true) end\n"
                       "  for _, h in ipairs(hidden) do unreal.call(h[1], 'SetVisibility', h[2]) end\n"
                       "end\n"));
    add(QStringLiteral("Wider view"),
        QStringLiteral("Unreal: a field of view 20 degrees wider than the game's (change the number in the script for "
                       "more or less). Switching it off gives the game its own back."),
        QStringLiteral("local pc = 'world.OwningGameInstance.LocalPlayers[0].PlayerController'\n"
                       "local now = (unreal.call(pc .. '.PlayerCameraManager', 'GetFOVAngle') or ''):match('ReturnValue = (.+)')\n"
                       "local fov = math.min((tonumber(now) or 90) + 20, 150)\n"
                       "assert(unreal.call(pc, 'FOV', fov))\n"
                       "print(('Field of view: %g degrees (it was %s)'):format(fov, now or 'unknown'))\n"
                       "function onDisable() unreal.call(pc, 'FOV', 0) end  -- 0: the game's own again\n"));
    add(QStringLiteral("No frame-rate limit"),
        QStringLiteral("Unreal: takes off the game's frame-rate cap and vertical sync, through the game's own settings "
                       "(not saved to them). Switching it off puts both back."),
        QStringLiteral("local settings = unreal.instances('GameUserSettings', 1)[1]\n"
                       "assert(settings, \"The game's settings object wasn't found\")\n"
                       "local function value(r) return r and r:match('ReturnValue = (.+)') end\n"
                       "local limit = value(unreal.call(settings.address, 'GetFrameRateLimit'))\n"
                       "local vsync = value(unreal.call(settings.address, 'IsVSyncEnabled'))\n"
                       "assert(unreal.call(settings.address, 'SetFrameRateLimit', 0))\n"
                       "unreal.call(settings.address, 'SetVSyncEnabled', false)\n"
                       "assert(unreal.call(settings.address, 'ApplyNonResolutionSettings'))\n"
                       "function onDisable()\n"
                       "  if limit then unreal.call(settings.address, 'SetFrameRateLimit', tonumber(limit) or 0) end\n"
                       "  if vsync then unreal.call(settings.address, 'SetVSyncEnabled', vsync == 'true') end\n"
                       "  unreal.call(settings.address, 'ApplyNonResolutionSettings')\n"
                       "end\n"));
    add(QStringLiteral("Big screenshot"),
        QStringLiteral("Unreal: F9 takes a screenshot at twice the screen's size (the engine's HighResShot), into the "
                       "game's Saved\\Screenshots folder (usually %LOCALAPPDATA%\\<game>\\Saved\\Screenshots)."),
        QStringLiteral("createHotkey('F9', function()\n"
                       "  local ok, why = unreal.console('HighResShot 2')\n"
                       "  print(ok and \"Screenshot taken: it's in the game's Saved\\\\Screenshots folder (usually under %LOCALAPPDATA%)\" or why)\n"
                       "end)\n"));

    // Unity games (Mono or IL2CPP): Unity's own Time and Physics, and the player as MMOD's map
    // finds it. They connect to the game's C# code first (loading MMOD's helper).
    add(QStringLiteral("Slow motion (Unity)"), QStringLiteral("Unity: the whole game at half speed (Time.timeScale)."),
        QStringLiteral("assert(mono.connect())\n"
                       "local now = mono.call('UnityEngine.Time:get_timeScale') or ''\n"
                       "local before = tonumber((now:gsub(',', '.'))) or 1  -- '0,5' in some languages\n"
                       "assert(mono.call('UnityEngine.Time:set_timeScale', 0.5))\n"
                       "function onDisable() mono.call('UnityEngine.Time:set_timeScale', before) end\n"));
    add(QStringLiteral("Double speed (Unity)"), QStringLiteral("Unity: the whole game twice as fast (Time.timeScale)."),
        QStringLiteral("assert(mono.connect())\n"
                       "local now = mono.call('UnityEngine.Time:get_timeScale') or ''\n"
                       "local before = tonumber((now:gsub(',', '.'))) or 1  -- '0,5' in some languages\n"
                       "assert(mono.call('UnityEngine.Time:set_timeScale', 2))\n"
                       "function onDisable() mono.call('UnityEngine.Time:set_timeScale', before) end\n"));
    add(QStringLiteral("Moon gravity (Unity)"),
        QStringLiteral("Unity: things fall slowly (a third of the gravity). Games that move their player with "
                       "physics; some games do their own falling. Switching it off puts back the gravity as Unity "
                       "shows it (to 2 decimals: -9.81 stays -9.81)."),
        QStringLiteral("assert(mono.connect())\n"
                       "local now = assert(mono.call('UnityEngine.Physics:get_gravity'))  -- e.g. (0.00, -9.81, 0.00)\n"
                       "-- In some languages the decimals are commas: (0,00, -9,81, 0,00)\n"
                       "local parts = {}\n"
                       "for p in now:gsub('[()]', ''):gmatch('[^ ]+') do\n"
                       "  parts[#parts + 1] = tonumber((p:gsub(',$', ''):gsub(',', '.')))\n"
                       "end\n"
                       "local x, y, z = parts[1], parts[2], parts[3]\n"
                       "assert(#parts == 3 and x and y and z, 'Unity says the gravity is ' .. now)\n"
                       "local before = x .. ',' .. y .. ',' .. z\n"
                       "assert(mono.call('UnityEngine.Physics:set_gravity', (x / 3) .. ',' .. (y / 3) .. ',' .. (z / 3)))\n"
                       "function onDisable() mono.call('UnityEngine.Physics:set_gravity', before) end\n"));
    add(QStringLiteral("Save spot and go back (Unity)"),
        QStringLiteral("Unity: F6 remembers where you are, F7 takes you back there (the player as the map finds it)."),
        QStringLiteral("assert(mono.connect())\n"
                       "local spot\n"
                       "local function player() return assert(unity.player()) end\n"
                       "createHotkey('F6', function() spot = {unity.position(player().id)} print('Spot saved') end)\n"
                       "createHotkey('F7', function()\n"
                       "  if not spot then print('Press F6 first') return end\n"
                       "  assert(unity.setPosition(player().id, spot[1], spot[2], spot[3]))\n"
                       "end)\n"));
    add(QStringLiteral("Hide HUD (Unity)"),
        QStringLiteral("Unity: hides what's drawn over the game (its on-screen canvases; screens inside the world stay) "
                       "for screenshots. Switching it off shows them again. Takes a few seconds."),
        QStringLiteral("assert(mono.connect())\n"
                       "local hidden = {}\n"
                       "for _, c in ipairs(mono.instances('UnityEngine.Canvas', 2000)) do\n"
                       "  local o = ('object:%X'):format(c)\n"
                       "  local root = mono.callOn(o, 'UnityEngine.Canvas:get_isRootCanvas')\n"
                       "  if root and root:lower() == 'true' then\n"
                       "    local shown = mono.callOn(o, 'UnityEngine.Behaviour:get_isActiveAndEnabled')\n"
                       "    local mode = mono.callOn(o, 'UnityEngine.Canvas:get_renderMode')  -- 2: in the world\n"
                       "    if shown and shown:lower() == 'true' and mode and mode ~= '2' and not mode:find('World')\n"
                       "        and mono.callOn(o, 'UnityEngine.Behaviour:set_enabled', false) then\n"
                       "      hidden[#hidden + 1] = o\n"
                       "    end\n"
                       "  end\n"
                       "end\n"
                       "print(('Hid %d on-screen canvas(es)'):format(#hidden))\n"
                       "function onDisable()\n"
                       "  for _, o in ipairs(hidden) do mono.callOn(o, 'UnityEngine.Behaviour:set_enabled', true) end\n"
                       "end\n"));
    add(QStringLiteral("No frame-rate limit (Unity)"),
        QStringLiteral("Unity: vertical sync and the game's frame-rate cap off. Switching it off puts vertical sync "
                       "back, and the cap when the game lets MMOD read it (else it comes back when the game sets it "
                       "again, e.g. from its settings)."),
        QStringLiteral("assert(mono.connect())\n"
                       "local vsync = mono.call('UnityEngine.QualitySettings:get_vSyncCount')\n"
                       "local cap = mono.call('UnityEngine.Application:get_targetFrameRate')  -- nil if the game left it out\n"
                       "assert(mono.call('UnityEngine.QualitySettings:set_vSyncCount', 0))\n"
                       "mono.call('UnityEngine.Application:set_targetFrameRate', -1)\n"
                       "function onDisable()\n"
                       "  if vsync then mono.call('UnityEngine.QualitySettings:set_vSyncCount', vsync) end\n"
                       "  if cap then mono.call('UnityEngine.Application:set_targetFrameRate', cap) end\n"
                       "end\n"));
    return out;
}

}  // namespace

QString cheatLibraryFolder() {
    QString folder = qEnvironmentVariable("MMOD_CHEATS_DIR");
    if (folder.isEmpty()) {
        folder = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)).filePath(QStringLiteral("MMOD/Cheats"));
    }
    QDir().mkpath(folder);
    return folder;
}

LibraryCheat cheatFromLua(const QString& text, const QString& fallbackName) {
    LibraryCheat c;
    c.name = fallbackName;
    c.script = text;
    for (const QString& line : text.split('\n')) {
        const QString t = line.trimmed();
        if (t.startsWith(QStringLiteral("-- name:"), Qt::CaseInsensitive)) c.name = t.mid(8).trimmed();
        if (t.startsWith(QStringLiteral("-- hotkey:"), Qt::CaseInsensitive)) c.hotkey = t.mid(10).trimmed();
        if (t.startsWith(QStringLiteral("-- description:"), Qt::CaseInsensitive)) c.description = t.mid(15).trimmed();
    }
    return c;
}

QList<LibraryCheat> cheatLibrary() {
    QList<LibraryCheat> out = builtIns();
    QList<LibraryCheat> own;
    const QDir dir(cheatLibraryFolder());
    for (const QString& file : dir.entryList({QStringLiteral("*.lua")}, QDir::Files)) {
        QFile f(dir.filePath(file));
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        LibraryCheat c = cheatFromLua(QString::fromUtf8(f.readAll()), QFileInfo(file).completeBaseName());
        c.file = dir.filePath(file);
        own.append(c);
    }
    std::sort(own.begin(), own.end(), [](const LibraryCheat& a, const LibraryCheat& b) { return a.name.compare(b.name, Qt::CaseInsensitive) < 0; });
    out += own;
    return out;
}

CheatLibraryDialog::CheatLibraryDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("cheatLibrary"));
    setWindowTitle(tr("Cheat library"));
    resize(820, 520);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Ready-made Lua cheats. MMOD's own work in Unreal and Unity games; your own are the .lua files in "
                                "your Cheats folder (a '-- name:', '-- hotkey:' and '-- description:' line each). Add one "
                                "to the Scripts tab to switch it on and off there, or put it in a trainer."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* split = new QSplitter;
    list_ = new QListWidget;
    list_->setObjectName(QStringLiteral("cheatLibraryList"));
    preview_ = new QPlainTextEdit;
    preview_->setObjectName(QStringLiteral("cheatLibraryPreview"));
    preview_->setReadOnly(true);
    split->addWidget(list_);
    split->addWidget(preview_);
    split->setStretchFactor(1, 2);
    layout->addWidget(split, 1);
    auto* row = new QHBoxLayout;
    auto* add = new QPushButton(tr("Add to Scripts"));
    add->setObjectName(QStringLiteral("cheatLibraryAdd"));
    auto* on = new QPushButton(tr("Add and turn on"));
    on->setObjectName(QStringLiteral("cheatLibraryTurnOn"));
    auto* folder = new QPushButton(tr("Open my Cheats folder"));
    auto* refresh = new QPushButton(tr("Refresh"));
    auto* close = new QPushButton(tr("Close"));
    row->addWidget(add);
    row->addWidget(on);
    row->addStretch(1);
    row->addWidget(folder);
    row->addWidget(refresh);
    row->addWidget(close);
    layout->addLayout(row);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int r) {
        if (r < 0 || r >= cheats_.size()) {
            preview_->clear();
            return;
        }
        const auto& c = cheats_[r];
        preview_->setPlainText((c.description.isEmpty() ? QString() : QStringLiteral("-- %1\n").arg(c.description)) +
                               (c.file.isEmpty() ? QString() : QStringLiteral("-- %1\n").arg(QDir::toNativeSeparators(c.file))) +
                               QStringLiteral("\n") + c.script);
    });
    auto request = [this](bool turnOn) {
        const int r = list_->currentRow();
        if (r < 0 || r >= cheats_.size()) return;
        emit addRequested(cheats_[r].name, cheats_[r].script, turnOn);
    };
    connect(add, &QPushButton::clicked, this, [request] { request(false); });
    connect(on, &QPushButton::clicked, this, [request] { request(true); });
    connect(list_, &QListWidget::itemDoubleClicked, this, [request] { request(false); });
    connect(folder, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(cheatLibraryFolder())); });
    connect(refresh, &QPushButton::clicked, this, &CheatLibraryDialog::reload);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    reload();
}

void CheatLibraryDialog::reload() {
    cheats_ = cheatLibrary();
    list_->clear();
    for (const auto& c : cheats_) {
        auto* item = new QListWidgetItem((c.builtIn ? QString() : tr("(yours) ")) + c.name);
        item->setToolTip(c.description);
        list_->addItem(item);
    }
    if (list_->count()) list_->setCurrentRow(0);
}

}  // namespace mmod::app
