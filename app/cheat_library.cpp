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
#include <QRegularExpression>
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
    add(QStringLiteral("Slow motion"), QStringLiteral("Unreal: the whole world slower (half speed; the speed is a setting)."),
        QStringLiteral("local speed = 0.5  -- setting: Speed (times normal)\n"
                       "local before = unreal.gameSpeed() or 1\n"
                       "unreal.setGameSpeed(speed)\n"
                       "function onDisable() unreal.setGameSpeed(before) end\n"));
    add(QStringLiteral("Double speed"), QStringLiteral("Unreal: the whole world faster (twice; the speed is a setting)."),
        QStringLiteral("local speed = 2  -- setting: Speed (times normal)\n"
                       "local before = unreal.gameSpeed() or 1\n"
                       "unreal.setGameSpeed(speed)\n"
                       "function onDisable() unreal.setGameSpeed(before) end\n"));
    add(QStringLiteral("Fast character"),
        QStringLiteral("Unreal: only you move faster, the world doesn't (twice as fast; how fast is a setting)."),
        QStringLiteral("local speed = 2  -- setting: Speed (times normal)\n"
                       "local before = unreal.characterSpeed() or 1\n"
                       "assert(unreal.setCharacterSpeed(speed))\n"
                       "function onDisable() unreal.setCharacterSpeed(before) end\n"));
    add(QStringLiteral("Super jump"), QStringLiteral("Unreal characters: jump higher (three times; how high is a setting)."),
        QStringLiteral("local times = 3  -- setting: Jump (times the game's)\n"
                       "local path = 'player.CharacterMovement.JumpZVelocity'\n"
                       "local before = assert(unreal.read(path))\n"
                       "unreal.write(path, before * times)\n"
                       "function onDisable() unreal.write(path, before) end\n"));
    add(QStringLiteral("Gravity"),
        QStringLiteral("Unreal characters: your own gravity, as a setting (1 is the game's; 0.33 like the moon, falling "
                       "slowly; 2 twice as heavy; 0 floats). Only your character: things around you fall as before."),
        QStringLiteral("local times = 0.33  -- setting: Gravity (times the game's)\n"
                       "local path = 'player.CharacterMovement.GravityScale'\n"
                       "local before = assert(unreal.read(path))\n"
                       "unreal.write(path, before * times)\n"
                       "function onDisable() unreal.write(path, before) end\n"));
    add(QStringLiteral("Many jumps"), QStringLiteral("Unreal characters: jump again in the air (10 jumps; how many is a setting)."),
        QStringLiteral("local jumps = 10  -- setting: Jumps\n"
                       "local before = assert(unreal.read('player.JumpMaxCount'))\n"
                       "unreal.write('player.JumpMaxCount', math.max(1, math.floor(jumps)))\n"
                       "function onDisable() unreal.write('player.JumpMaxCount', before) end\n"));
    add(QStringLiteral("No damage"),
        QStringLiteral("Unreal: you take no damage (the engine's own \"can be damaged\" switch on your character). Games "
                       "that work out damage their own way may still hurt you. Switching it off puts the switch back."),
        QStringLiteral("local path = 'player.bCanBeDamaged'\n"
                       "local before = unreal.read(path)\n"
                       "assert(before ~= nil, \"This game's character has no 'can be damaged' switch\")\n"
                       "assert(unreal.write(path, false))\n"
                       "-- Some games switch it back (e.g. after loading): kept off\n"
                       "createTimer(500, function() if unreal.read(path) then unreal.write(path, false) end end)\n"
                       "function onDisable() unreal.write(path, before) end\n"));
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
        QStringLiteral("Unreal: a field of view wider than the game's (20 degrees; how much is a setting). Switching it "
                       "off gives the game its own back."),
        QStringLiteral("local wider = 20  -- setting: Wider by (degrees)\n"
                       "local pc = 'world.OwningGameInstance.LocalPlayers[0].PlayerController'\n"
                       "local now = (unreal.call(pc .. '.PlayerCameraManager', 'GetFOVAngle') or ''):match('ReturnValue = (.+)')\n"
                       "local fov = math.max(5, math.min((tonumber(now) or 90) + wider, 170))\n"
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
    add(QStringLiteral("Slow motion (Unity)"),
        QStringLiteral("Unity: the whole game slower (half speed; the speed is a setting; Time.timeScale)."),
        QStringLiteral("local speed = 0.5  -- setting: Speed (times normal)\n"
                       "assert(mono.connect())\n"
                       "local now = mono.call('UnityEngine.Time:get_timeScale') or ''\n"
                       "local before = tonumber((now:gsub(',', '.'))) or 1  -- '0,5' in some languages\n"
                       "assert(mono.call('UnityEngine.Time:set_timeScale', speed))\n"
                       "function onDisable() mono.call('UnityEngine.Time:set_timeScale', before) end\n"));
    add(QStringLiteral("Double speed (Unity)"),
        QStringLiteral("Unity: the whole game faster (twice; the speed is a setting; Time.timeScale)."),
        QStringLiteral("local speed = 2  -- setting: Speed (times normal)\n"
                       "assert(mono.connect())\n"
                       "local now = mono.call('UnityEngine.Time:get_timeScale') or ''\n"
                       "local before = tonumber((now:gsub(',', '.'))) or 1  -- '0,5' in some languages\n"
                       "assert(mono.call('UnityEngine.Time:set_timeScale', speed))\n"
                       "function onDisable() mono.call('UnityEngine.Time:set_timeScale', before) end\n"));
    add(QStringLiteral("Gravity (Unity)"),
        QStringLiteral("Unity: the game's gravity, as a setting (1 is the game's; 0.33 like the moon, things fall "
                       "slowly; 2 twice as heavy; 0 everything floats). The whole world's, in 3D and 2D games. Games "
                       "that do their own falling (many character controllers) aren't changed. Switching it off puts "
                       "back the gravity as Unity shows it (to 2 decimals: -9.81 stays -9.81)."),
        QStringLiteral("local times = 0.33  -- setting: Gravity (times the game's)\n"
                       "assert(mono.connect())\n"
                       "-- Unity shows it as (0.00, -9.81, 0.00); in some languages (0,00, -9,81, 0,00)\n"
                       "local function numbers(text)\n"
                       "  local out = {}\n"
                       "  for p in (text or ''):gsub('[()]', ''):gmatch('[^ ]+') do\n"
                       "    out[#out + 1] = tonumber((p:gsub(',$', ''):gsub(',', '.')))\n"
                       "  end\n"
                       "  return out\n"
                       "end\n"
                       "local changed = {}\n"
                       "for _, kind in ipairs({'Physics', 'Physics2D'}) do  -- 3D games, 2D games (some have both)\n"
                       "  local was = numbers(mono.call('UnityEngine.' .. kind .. ':get_gravity'))\n"
                       "  if #was >= 2 then\n"
                       "    local now = {}\n"
                       "    for i, n in ipairs(was) do now[i] = n * times end\n"
                       "    if mono.call('UnityEngine.' .. kind .. ':set_gravity', table.concat(now, ',')) then\n"
                       "      changed[#changed + 1] = {kind, table.concat(was, ',')}\n"
                       "    end\n"
                       "  end\n"
                       "end\n"
                       "assert(#changed > 0, \"This game's Unity doesn't let MMOD change its gravity\")\n"
                       "print(('Gravity: %g times the game\\'s'):format(times))\n"
                       "function onDisable()\n"
                       "  for _, c in ipairs(changed) do mono.call('UnityEngine.' .. c[1] .. ':set_gravity', c[2]) end\n"
                       "end\n"));
    add(QStringLiteral("Pause key (Unity)"),
        QStringLiteral("Unity: F8 stops the game where it is and starts it again (Time.timeScale), e.g. to look around "
                       "with the free camera. Switching the cheat off lets the game go on."),
        QStringLiteral("assert(mono.connect())\n"
                       "local paused, before = false, 1\n"
                       "createHotkey('F8', function()\n"
                       "  if paused then\n"
                       "    mono.call('UnityEngine.Time:set_timeScale', before)\n"
                       "    paused = false\n"
                       "    print('Going on')\n"
                       "  else\n"
                       "    before = tonumber(((mono.call('UnityEngine.Time:get_timeScale') or '1'):gsub(',', '.'))) or 1\n"
                       "    assert(mono.call('UnityEngine.Time:set_timeScale', 0))\n"
                       "    paused = true\n"
                       "    print('Paused (F8 again to go on)')\n"
                       "  end\n"
                       "end)\n"
                       "function onDisable() if paused then mono.call('UnityEngine.Time:set_timeScale', before) end end\n"));
    add(QStringLiteral("Free mouse (Unity)"),
        QStringLiteral("Unity: the mouse pointer shown and free to leave the game's window, for games that hide and "
                       "hold it (kept free: games take it again). While it's on, looking around with the mouse may "
                       "stop working. Switching it off gives the game the pointer back as it was."),
        QStringLiteral("assert(mono.connect())\n"
                       "local modes = {None = 0, Locked = 1, Confined = 2}  -- CursorLockMode\n"
                       "local lock = mono.call('UnityEngine.Cursor:get_lockState')\n"
                       "local shown = mono.call('UnityEngine.Cursor:get_visible')\n"
                       "local function free()\n"
                       "  mono.call('UnityEngine.Cursor:set_lockState', 0)\n"
                       "  mono.call('UnityEngine.Cursor:set_visible', true)\n"
                       "end\n"
                       "assert(mono.call('UnityEngine.Cursor:set_lockState', 0), \"This game's Unity doesn't let MMOD free the mouse\")\n"
                       "free()\n"
                       "createTimer(250, free)\n"
                       "function onDisable()\n"
                       "  local mode = lock and (modes[lock] or tonumber(lock))\n"
                       "  if mode then mono.call('UnityEngine.Cursor:set_lockState', mode) end\n"
                       "  -- some games' Unity can't say whether it was shown: hidden if it was held, else shown\n"
                       "  if shown then mono.call('UnityEngine.Cursor:set_visible', shown:lower() == 'true' or shown == '1')\n"
                       "  elseif mode then mono.call('UnityEngine.Cursor:set_visible', mode ~= 1) end\n"
                       "end\n"));
    add(QStringLiteral("Field of view (Unity)"),
        QStringLiteral("Unity: the main camera's field of view, as a setting (degrees; most games use 60 to 90). Kept "
                       "there: games that set it back are set again. Switching it off gives the game its own back."),
        QStringLiteral("local fov = 90  -- setting: Field of view (degrees)\n"
                       "assert(mono.connect())\n"
                       "local _, camera = mono.call('UnityEngine.Camera:get_main')\n"
                       "assert(camera, 'The game has no main camera right now')\n"
                       "local before = mono.callOn(camera, 'UnityEngine.Camera:get_fieldOfView')\n"
                       "fov = math.max(5, math.min(fov, 170))\n"
                       "assert(mono.callOn(camera, 'UnityEngine.Camera:set_fieldOfView', fov))\n"
                       "print(('Field of view: %g degrees (it was %s)'):format(fov, before or 'unknown'))\n"
                       "-- often: many games ease it back to their own a little every frame\n"
                       "createTimer(20, function() mono.callOn(camera, 'UnityEngine.Camera:set_fieldOfView', fov) end)\n"
                       "function onDisable()\n"
                       "  if before then mono.callOn(camera, 'UnityEngine.Camera:set_fieldOfView', (before:gsub(',', '.'))) end\n"
                       "end\n"));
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

namespace {
// "local <variable> = <number>  -- setting: <label>", a line of its own.
const QRegularExpression& settingLine() {
    static const QRegularExpression re(
        QStringLiteral(R"(^([ \t]*local[ \t]+([A-Za-z_]\w*)[ \t]*=[ \t]*)(-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)([ \t]*--[ \t]*setting:[ \t]*([^\r\n]*?)[ \t]*)$)"),
        QRegularExpression::MultilineOption);
    return re;
}
}  // namespace

QList<CheatSetting> cheatSettings(const QString& script) {
    QList<CheatSetting> out;
    auto it = settingLine().globalMatch(script);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString label = m.captured(5).isEmpty() ? m.captured(2) : m.captured(5);
        out.append({m.captured(2), label, m.captured(3).toDouble()});
    }
    return out;
}

QString withCheatSetting(const QString& script, const QString& variable, double value) {
    QString out = script;
    auto it = settingLine().globalMatch(script);
    while (it.hasNext()) {
        const auto m = it.next();
        if (m.captured(2) != variable) continue;
        out.replace(m.capturedStart(3), m.capturedLength(3), QString::number(value, 'g', 10));
        break;
    }
    return out;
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
