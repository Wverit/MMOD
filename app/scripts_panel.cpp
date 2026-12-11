#include "scripts_panel.hpp"
#include "cheat_library.hpp"

#include <QAction>
#include <QApplication>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QVBoxLayout>

#include <mmod/scripting/lua_engine.hpp>

#include "format.hpp"
#include "lua_runtime.hpp"
#include "mono_link.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

const char* kNewScript =
    "{ A new script. Right-click an instruction in the Memory tab for a code injection template. }\n"
    "[ENABLE]\n"
    "\n"
    "[DISABLE]\n";

const char* kNewLuaScript =
    "-- A new Lua script. Tick it to run it; untick it to stop its timers and hotkeys.\n"
    "-- MMOD's functions are listed in docs/LUA.md, e.g. readInteger(\"Game.exe+1A2B0\"),\n"
    "-- unreal.object(\"player\"), createTimer(100, function() ... end).\n"
    "\n"
    "print(\"Hello from Lua!\")\n"
    "\n"
    "function onDisable()\n"
    "  -- Runs when the script is unticked: put things back here.\n"
    "end\n";

const char* kConsoleOwner = "Console";

struct Starter {
    const char* name;
    const char* text;
};

const Starter kLuaStarters[] = {
    {"Hotkey: double game speed (Unreal)",
     "-- F6 switches the game between normal and double speed (Unreal Engine games).\n"
     "-- Untick the script to stop; the speed goes back to normal.\n"
     "local fast = false\n"
     "\n"
     "createHotkey(\"F6\", function()\n"
     "  fast = not fast\n"
     "  unreal.setGameSpeed(fast and 2 or 1)\n"
     "  print(\"Game speed: \" .. unreal.gameSpeed() .. \"x\")\n"
     "end)\n"
     "\n"
     "function onDisable()\n"
     "  if unreal.isUnreal() then unreal.setGameSpeed(1) end\n"
     "end\n"
     "\n"
     "print(\"Press F6 in the game to switch the speed.\")\n"},
    {"Faster character (Unreal)",
     "-- Your character moves and animates twice as fast; the world, enemies and timers don't.\n"
     "-- Set again every half second, so it comes back after the character is replaced (death,\n"
     "-- a new map). Untick the script for normal speed. Works in an exported trainer too.\n"
     "local speed = 2\n"
     "\n"
     "local timer = createTimer(500, function() unreal.setCharacterSpeed(speed) end)\n"
     "\n"
     "function onDisable()\n"
     "  timer:stop()\n"
     "  if unreal.isUnreal() then unreal.setCharacterSpeed(1) end\n"
     "end\n"},
    {"Keep a value topped up",
     "-- Keeps a value from dropping below a minimum, checking 10 times a second.\n"
     "-- target: an Unreal path (they know their type) or an address such as \"Game.exe+1A2B0\".\n"
     "local target = \"player.PlayerInventory.CurrentHunger\"\n"
     "local valueType = \"double\"  -- addresses only: int8, int16, int32, int64, float or double\n"
     "local minimum, fill = 90, 100\n"
     "\n"
     "local isUnrealPath = target:match(\"^player\") or target:match(\"^world\") or target:match(\"^object:\")\n"
     "\n"
     "createTimer(100, function()\n"
     "  if isUnrealPath then\n"
     "    local value = unreal.read(target)\n"
     "    if value and value < minimum then unreal.write(target, fill) end\n"
     "  else\n"
     "    local value = readValue(target, valueType)\n"
     "    if value and value < minimum then writeValue(target, valueType, fill) end\n"
     "  end\n"
     "end)\n"
     "\n"
     "print(\"Keeping \" .. target .. \" at \" .. minimum .. \" or more.\")\n"},
    {"Unreal: list the player's values",
     "-- Prints the player's fields that hold plain values (Unreal Engine games).\n"
     "local player = unreal.object(\"player\")\n"
     "print(player)\n"
     "\n"
     "for _, field in ipairs(unreal.fields(player)) do\n"
     "  local ok, value = pcall(function() return player[field.name] end)\n"
     "  if ok and value ~= nil and type(value) ~= \"table\" then\n"
     "    print(string.format(\"  %-40s %-16s %s\", field.name, field.type, tostring(value)))\n"
     "  end\n"
     "end\n"
     "\n"
     "-- Objects can be followed and changed by field name, for example:\n"
     "-- local inventory = player.PlayerInventory\n"
     "-- inventory.CurrentHunger = 100\n"},
    {"Read a pointer chain",
     "-- Follows a pointer chain (from the pointer scanner or the address list) and prints the\n"
     "-- value at its end. Replace the chain with your own.\n"
     "local chain = \"Game.exe+1A2B0 -> 30 -> 8\"\n"
     "\n"
     "local at, problem = getAddress(chain)\n"
     "if not at then\n"
     "  print(\"Can't follow it: \" .. problem)\n"
     "  return\n"
     "end\n"
     "print(string.format(\"%s is at 0x%X and holds %d\", chain, at, readInteger(at)))\n"
     "\n"
     "-- The same with memory() views:\n"
     "-- local object = memory(\"Game.exe+1A2B0\"):follow(0x30)\n"
     "-- print(object:int32(0x8)); object:setInt32(0x8, 999)\n"},
    {"Patch code found by bytes (AOB)",
     "-- Finds an instruction by its bytes and patches it with an Auto Assembler script; unticking\n"
     "-- puts the original bytes back. Replace the pattern and the patch with your own (the\n"
     "-- pattern below is only an example and probably won't be found).\n"
     "local module = getModules()[1].name\n"
     "local script = [[\n"
     "[ENABLE]\n"
     "aobscanmodule(lua_patch, \"]] .. module .. [[\", 89 01 ?? C3)\n"
     "registersymbol(lua_patch)\n"
     "lua_patch:\n"
     "  nop 2\n"
     "[DISABLE]\n"
     "lua_patch:\n"
     "  db 89 01\n"
     "unregistersymbol(lua_patch)\n"
     "]]\n"
     "\n"
     "local ok, problem = autoAssemble(script)\n"
     "if not ok then error(problem) end\n"
     "print(string.format(\"Patched at 0x%X\", getAddress(\"lua_patch\")))\n"
     "\n"
     "function onDisable()\n"
     "  autoAssemble(script, true)\n"
     "end\n"},
};

// Colours Auto Assembler scripts (sections, directives, comments) or Lua (keywords, MMOD's
// functions, strings, comments).
class ScriptHighlighter final : public QSyntaxHighlighter {
public:
    explicit ScriptHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}

    void setLua(bool lua) {
        if (lua_ == lua) return;
        lua_ = lua;
        rehighlight();
    }

protected:
    void highlightBlock(const QString& text) override {
        if (lua_) {
            highlightLua(text);
        } else {
            highlightAutoAssembler(text);
        }
    }

private:
    void highlightLua(const QString& text) {
        const QPalette pal = QApplication::palette();
        QTextCharFormat keyword;
        keyword.setForeground(pal.color(QPalette::Link));
        keyword.setFontWeight(QFont::Bold);
        QTextCharFormat api;
        api.setForeground(staticAddressColor(pal));
        QTextCharFormat string;
        string.setForeground(QColor(0x6A, 0x99, 0x55));
        QTextCharFormat comment;
        comment.setForeground(pal.color(QPalette::PlaceholderText));

        static const QRegularExpression keywordRe(QStringLiteral(
            R"(\b(and|break|do|else|elseif|end|false|for|function|goto|if|in|local|nil|not|or|repeat|return|then|true|until|while)\b)"));
        static const QRegularExpression apiRe(QStringLiteral(
            R"(\b(read\w+|write\w+|getAddress|getModules?|getProcess\w+|isAttached|allocateMemory|freeMemory|aobScan\w*|autoAssemble|assemble|disassemble|readStruct|createTimer|createHotkey|sleep|getTickCount|memory|unreal|scan|addressList|onDisable|print)\b)"));
        for (auto it = keywordRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedLength()), keyword);
        }
        for (auto it = apiRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedLength()), api);
        }
        // Strings and comments, left to right. State 2: inside a --[[ ]] comment, 3: a [[ ]] string.
        const int n = static_cast<int>(text.size());
        int i = 0;
        setCurrentBlockState(0);
        auto closeLong = [&](int from, const QTextCharFormat& format, int state) {
            const int end = static_cast<int>(text.indexOf(QStringLiteral("]]"), from));
            if (end < 0) {
                setFormat(from, n - from, format);
                setCurrentBlockState(state);
                return n;
            }
            setFormat(from, end + 2 - from, format);
            return end + 2;
        };
        if (previousBlockState() == 2) i = closeLong(0, comment, 2);
        if (previousBlockState() == 3) i = closeLong(0, string, 3);
        while (i < n) {
            const QChar c = text[i];
            if (c == QLatin1Char('-') && i + 1 < n && text[i + 1] == QLatin1Char('-')) {
                if (text.mid(i + 2, 2) == QLatin1String("[[")) {
                    i = closeLong(i, comment, 2);
                    continue;
                }
                setFormat(i, n - i, comment);
                return;
            }
            if (c == QLatin1Char('[') && i + 1 < n && text[i + 1] == QLatin1Char('[')) {
                i = closeLong(i, string, 3);
                continue;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                int j = i + 1;
                while (j < n && text[j] != c) j += text[j] == QLatin1Char('\\') ? 2 : 1;
                setFormat(i, std::min(j + 1, n) - i, string);
                i = j + 1;
                continue;
            }
            ++i;
        }
    }

    void highlightAutoAssembler(const QString& text) {
        const QPalette pal = QApplication::palette();
        QTextCharFormat section;
        section.setForeground(staticAddressColor(pal));
        section.setFontWeight(QFont::Bold);
        QTextCharFormat directive;
        directive.setForeground(pal.color(QPalette::Link));
        QTextCharFormat comment;
        comment.setForeground(pal.color(QPalette::PlaceholderText));
        QTextCharFormat label;
        label.setFontWeight(QFont::Bold);

        static const QRegularExpression sectionRe(QStringLiteral(R"(^\s*\[(ENABLE|DISABLE)\]\s*$)"),
                                                  QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression directiveRe(
            QStringLiteral(R"(\b(alloc|dealloc|label|define|registersymbol|unregistersymbol|aobscan|aobscanmodule|assert|readmem|db|dw|dd|dq)\b)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression labelRe(QStringLiteral(R"(^\s*[^\s]+:\s*$)"));
        setCurrentBlockState(0);
        if (sectionRe.match(text).hasMatch()) {
            setFormat(0, static_cast<int>(text.size()), section);
            return;
        }
        if (labelRe.match(text).hasMatch()) setFormat(0, static_cast<int>(text.size()), label);
        for (auto it = directiveRe.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            setFormat(static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedLength()), directive);
        }
        // { } comments can span lines: state 1 = inside one.
        int start = previousBlockState() == 1 ? 0 : -1;
        for (int i = 0; i < text.size(); ++i) {
            if (start < 0 && text[i] == QLatin1Char('/') && i + 1 < text.size() && text[i + 1] == QLatin1Char('/')) {
                setFormat(i, static_cast<int>(text.size()) - i, comment);
                return;
            }
            if (start < 0 && text[i] == QLatin1Char('{')) start = i;
            if (start >= 0 && text[i] == QLatin1Char('}')) {
                setFormat(start, i - start + 1, comment);
                start = -1;
            }
        }
        if (start >= 0) {
            setFormat(start, static_cast<int>(text.size()) - start, comment);
            setCurrentBlockState(1);
        }
    }

    bool lua_ = false;
};

}  // namespace

ScriptsPanel::ScriptsPanel(QWidget* parent) : QWidget(parent), lua_(std::make_shared<LuaRuntime>()) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    auto* hint = new QLabel(tr("Auto Assembler scripts: tick one to run its [ENABLE] part, untick to run [DISABLE]; numbers "
                               "are hex unless written #decimal. Lua scripts: tick to run, untick to call onDisable() and "
                               "stop their timers and hotkeys. Scripts are saved with the project and load disabled."));
    hint->setWordWrap(true);
    hint->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(hint);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    auto* left = new QWidget(this);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("scriptsList"));
    leftLayout->addWidget(list_, 1);
    auto* listButtons = new QHBoxLayout;
    newButton_ = new QPushButton(tr("New"));
    newButton_->setObjectName(QStringLiteral("scriptNewButton"));
    auto* newMenu = new QMenu(newButton_);
    auto* newAA = newMenu->addAction(tr("Auto Assembler script"));
    newAA->setObjectName(QStringLiteral("newAutoAssemblerScript"));
    auto* newLua = newMenu->addAction(tr("Lua script"));
    newLua->setObjectName(QStringLiteral("newLuaScript"));
    auto* starters = newMenu->addMenu(tr("Lua script from a starter"));
    for (const auto& s : kLuaStarters) {
        const QString name = QString::fromUtf8(s.name);
        auto* action = starters->addAction(name);
        connect(action, &QAction::triggered, this, [this, name] { newScript(true, name); });
    }
    connect(newAA, &QAction::triggered, this, [this] { newScript(false); });
    connect(newLua, &QAction::triggered, this, [this] { newScript(true); });
    newButton_->setMenu(newMenu);
    deleteButton_ = new QPushButton(tr("Delete"));
    deleteButton_->setObjectName(QStringLiteral("scriptDeleteButton"));
    listButtons->addWidget(newButton_);
    listButtons->addWidget(deleteButton_);
    auto* library = new QPushButton(tr("Cheat library…"));
    library->setObjectName(QStringLiteral("cheatLibraryButton"));
    library->setToolTip(tr("Ready-made Lua cheats (MMOD's own for Unreal games, and your own .lua files)"));
    connect(library, &QPushButton::clicked, this, [this] {
        auto* dialog = new CheatLibraryDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &CheatLibraryDialog::addRequested, this, [this](const QString& name, const QString& script, bool turnOn) {
            const QString added = addScript(name, script, true);
            select(added);
            if (turnOn) {
                QString error;
                if (!setEnabled(added, true, &error)) emit logMessage(tr("%1 didn't start: %2").arg(added, error));
            }
            emit logMessage(tr("Added %1 from the cheat library.").arg(added));
        });
        dialog->show();
    });
    listButtons->addWidget(library);
    leftLayout->addLayout(listButtons);

    auto* right = new QWidget(this);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    editor_ = new QPlainTextEdit(this);
    editor_->setObjectName(QStringLiteral("scriptEditor"));
    editor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor_->setTabStopDistance(editor_->fontMetrics().horizontalAdvance(QLatin1Char(' ')) * 2);
    highlighter_ = new ScriptHighlighter(editor_->document());
    rightLayout->addWidget(editor_, 3);
    settings_ = new QWidget(this);
    settings_->setObjectName(QStringLiteral("scriptSettings"));
    new QHBoxLayout(settings_);
    settings_->layout()->setContentsMargins(0, 0, 0, 0);
    settings_->hide();
    rightLayout->addWidget(settings_);
    auto* buttons = new QHBoxLayout;
    checkButton_ = new QPushButton(tr("Check"));
    checkButton_->setObjectName(QStringLiteral("scriptCheckButton"));
    checkButton_->setToolTip(tr("Check the script without changing the game"));
    toggleButton_ = new QPushButton(tr("Enable"));
    toggleButton_->setObjectName(QStringLiteral("scriptToggleButton"));
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("scriptStatus"));
    status_->setWordWrap(true);
    buttons->addWidget(checkButton_);
    buttons->addWidget(toggleButton_);
    buttons->addWidget(status_, 1);
    rightLayout->addLayout(buttons);
    log_ = new QPlainTextEdit(this);
    log_->setObjectName(QStringLiteral("scriptLog"));
    log_->setReadOnly(true);
    log_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    log_->setMaximumBlockCount(2000);
    rightLayout->addWidget(log_, 1);
    console_ = new QLineEdit(this);
    console_->setObjectName(QStringLiteral("luaConsole"));
    console_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    console_->setPlaceholderText(tr("Lua console: type Lua and press Enter, e.g. readInteger(\"Game.exe+1A2B0\") or "
                                    "unreal.read(\"player.Health\"). Up/Down for earlier lines."));
    console_->installEventFilter(this);
    rightLayout->addWidget(console_);

    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 4);
    layout->addWidget(splitter, 1);

    connect(console_, &QLineEdit::returnPressed, this, [this] {
        const QString line = console_->text();
        if (line.trimmed().isEmpty()) return;
        console_->clear();
        runConsole(line);
    });
    connect(lua_.get(), &LuaRuntime::printed, this, [this](const QString& owner, const QString& text) {
        log_->appendPlainText(owner == QLatin1String(kConsoleOwner) ? text : QStringLiteral("[%1] %2").arg(owner, text));
    });
    connect(lua_.get(), &LuaRuntime::stateChanged, this, &ScriptsPanel::syncLuaState);
    connect(lua_.get(), &LuaRuntime::scriptRan, this, &ScriptsPanel::luaScriptRan);
    connect(deleteButton_, &QPushButton::clicked, this, [this] {
        if (current_.isEmpty()) return;
        if (isEnabled(current_)) {
            QMessageBox::information(this, tr("Delete script"), tr("Disable the script first."));
            return;
        }
        removeScript(current_);
    });
    connect(checkButton_, &QPushButton::clicked, this, [this] {
        saveEditor();
        check(current_);
    });
    connect(toggleButton_, &QPushButton::clicked, this, [this] {
        saveEditor();
        QString error;
        if (!setEnabled(current_, !isEnabled(current_), &error)) QMessageBox::warning(this, tr("Script"), error);
    });
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (filling_) return;
        saveEditor();
        current_ = row >= 0 && row < scripts_.size() ? scripts_[row].name : QString();
        showSelected();
    });
    connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (filling_) return;
        const int row = list_->row(item);
        if (row < 0 || row >= scripts_.size()) return;
        const bool wanted = item->checkState() == Qt::Checked;
        if (wanted == scripts_[row].enabled) return;
        saveEditor();
        QString error;
        if (!setEnabled(scripts_[row].name, wanted, &error)) QMessageBox::warning(this, tr("Script"), error);
    });
    connect(editor_, &QPlainTextEdit::textChanged, this, [this] {
        if (filling_ || current_.isEmpty()) return;
        const int i = indexOf(current_);
        if (i >= 0 && scripts_[i].text != editor_->toPlainText()) {
            scripts_[i].text = editor_->toPlainText();
            emit scriptsChanged();
            showSettings();
        }
    });
    updateControls();
}

ScriptsPanel::~ScriptsPanel() {
    // The runtime may outlive the panel (agents share it); it must not call back into it.
    disconnect(lua_.get(), nullptr, this, nullptr);
}

bool ScriptsPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == console_ && event->type() == QEvent::KeyPress && !history_.isEmpty()) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Up || key == Qt::Key_Down) {
            historyPos_ = std::clamp(historyPos_ + (key == Qt::Key_Up ? -1 : 1), 0, static_cast<int>(history_.size()));
            console_->setText(historyPos_ < history_.size() ? history_[historyPos_] : QString());
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ScriptsPanel::newScript(bool lua, const QString& starter) {
    bool ok = false;
    const QString suggested = !starter.isEmpty() ? starter : lua ? tr("New Lua script") : tr("New script");
    const QString name = QInputDialog::getText(this, tr("New script"), tr("Name:"), QLineEdit::Normal, suggested, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    const QString text = !starter.isEmpty() ? luaStarter(starter) : QString::fromLatin1(lua ? kNewLuaScript : kNewScript);
    select(addScript(name.trimmed(), text, lua));
}

QStringList ScriptsPanel::luaStarterNames() {
    QStringList out;
    for (const auto& s : kLuaStarters) out << QString::fromUtf8(s.name);
    return out;
}

QString ScriptsPanel::luaStarter(const QString& name) {
    for (const auto& s : kLuaStarters) {
        if (name == QString::fromUtf8(s.name)) return QString::fromUtf8(s.text);
    }
    return {};
}

int ScriptsPanel::indexOfOwner(const QString& owner, bool lua) const {
    for (int i = 0; i < scripts_.size(); ++i) {
        if (scripts_[i].lua == lua && scripts_[i].runsAs() == owner) return i;
    }
    return -1;
}

void ScriptsPanel::luaScriptRan(const QString& owner, const QString& code) {
    const int i = indexOfOwner(owner, true);
    if (i >= 0) {
        if (scripts_[i].text == code) return;  // run from this tab
        scripts_[i].text = code;               // run again by an agent, with new code
        if (current_.compare(scripts_[i].name, Qt::CaseInsensitive) == 0) showSelected();
    } else {
        // Ran from an agent or the assistant: list it, under a free name if its own is taken.
        QString unique = owner;
        for (int n = 2; indexOf(unique) >= 0; ++n) unique = QStringLiteral("%1 (%2)").arg(owner).arg(n);
        scripts_.append({unique, code, false, true, unique == owner ? QString() : owner});
    }
    fillList();
    emit scriptsChanged();
}

int ScriptsPanel::indexOf(const QString& name) const {
    for (int i = 0; i < scripts_.size(); ++i) {
        if (scripts_[i].name.compare(name, Qt::CaseInsensitive) == 0) return i;
    }
    return -1;
}

void ScriptsPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    // Auto Assembler scripts enabled in the old game stay active there (until it restarts); here
    // they're off. Lua scripts are stopped (setTarget below). If the game has closed, everything
    // it had enabled is simply gone.
    const bool gameClosed = process_ && !process_->is_running();
    QStringList stillActive;
    QStringList switchedOff;
    for (auto& s : scripts_) {
        if (s.enabled) switchedOff << s.name;
        if (s.enabled && !s.lua) stillActive << s.name;
        if (!s.lua) s.enabled = false;
    }
    if (gameClosed && !switchedOff.isEmpty()) {
        emit logMessage(tr("The game closed, so these scripts are off now: %1. Tick them again after attaching to the "
                           "game once it's running again.")
                            .arg(switchedOff.join(QStringLiteral(", "))));
    } else if (!stillActive.isEmpty()) {
        emit logMessage(tr("Detached with these scripts still active in the game (until it restarts): %1.")
                            .arg(stillActive.join(QStringLiteral(", "))));
    }
    process_ = process;
    modules_ = modules;
    assembler_ = process ? std::make_shared<mmod::AutoAssembler>(*process) : nullptr;
    if (assembler_) {
        assembler_->set_modules(modules);
        // Unity games: "mono:Namespace.Class:Method" is the method's compiled code.
        assembler_->set_symbol_resolver(monoSymbols(process->pid()));
    }
    lua_->setTarget(process, modules, assembler_);
    syncLuaState();
    fillList();
    updateControls();
}

void ScriptsPanel::setModules(const mmod::ModuleMap& modules) {
    modules_ = modules;
    if (assembler_) assembler_->set_modules(modules);
    lua_->setModules(modules);
}

void ScriptsPanel::setReader(std::shared_ptr<mmod::unreal::Reader> reader) {
    lua_->setReader(std::move(reader));
}

QString ScriptsPanel::addScript(const QString& name, const QString& text, bool lua) {
    QString unique = name;
    for (int n = 2; indexOf(unique) >= 0; ++n) unique = QStringLiteral("%1 (%2)").arg(name).arg(n);
    scripts_.append({unique, text, false, lua});
    fillList();
    emit scriptsChanged();
    return unique;
}

bool ScriptsPanel::removeScript(const QString& name) {
    const int i = indexOf(name);
    if (i < 0 || scripts_[i].enabled) return false;
    scripts_.removeAt(i);
    if (current_.compare(name, Qt::CaseInsensitive) == 0) current_.clear();
    fillList();
    showSelected();
    emit scriptsChanged();
    return true;
}

bool ScriptsPanel::setText(const QString& name, const QString& text) {
    const int i = indexOf(name);
    if (i < 0) return false;
    scripts_[i].text = text;
    if (current_.compare(name, Qt::CaseInsensitive) == 0) showSelected();
    emit scriptsChanged();
    return true;
}

bool ScriptsPanel::isEnabled(const QString& name) const {
    const int i = indexOf(name);
    return i >= 0 && scripts_[i].enabled;
}

void ScriptsPanel::showProblem(const QString& text, int line) {
    status_->setStyleSheet(QStringLiteral("color: #e5534b;"));
    status_->setText(text);
    log_->appendPlainText(text);
    // Put the cursor on the line with the problem.
    if (line > 0) {
        const QTextBlock block = editor_->document()->findBlockByNumber(line - 1);
        if (block.isValid()) {
            QTextCursor cursor(block);
            cursor.select(QTextCursor::LineUnderCursor);
            editor_->setTextCursor(cursor);
        }
    }
}

void ScriptsPanel::report(const mmod::ScriptResult& result, const QString& what) {
    for (const auto& line : result.log) log_->appendPlainText(QString::fromStdString(line));
    if (result.ok) {
        status_->setStyleSheet({});
        status_->setText(what);
        log_->appendPlainText(what);
        return;
    }
    QString text = QString::fromStdString(result.error);
    if (result.line > 0) text = tr("Line %1: %2").arg(result.line).arg(text);
    showProblem(text, result.line);
}

void ScriptsPanel::reportLua(const mmod::scripting::LuaResult& result, const QString& what) {
    if (result.ok) {
        status_->setStyleSheet({});
        status_->setText(what);
        if (!what.isEmpty()) log_->appendPlainText(what);
        return;
    }
    QString text = QString::fromStdString(result.error);
    if (result.line > 0) text = tr("Line %1: %2").arg(result.line).arg(text);
    showProblem(text, result.line);
}

bool ScriptsPanel::setEnabled(const QString& name, bool enabled, QString* error) {
    const int i = indexOf(name);
    if (i >= 0 && scripts_[i].lua) {
        if (scripts_[i].enabled == enabled) return true;
        if (current_.compare(name, Qt::CaseInsensitive) != 0) select(name);
        const QString scriptName = scripts_[i].name;
        const QString owner = scripts_[i].runsAs();
        if (!enabled) {
            lua_->stop(owner);  // syncLuaState() unticks it
            if (const int k = indexOf(scriptName); k >= 0) scripts_[k].enabled = false;
            reportLua(mmod::scripting::LuaResult{true}, tr("%1 stopped.").arg(scriptName));
            emit logMessage(tr("Stopped the Lua script %1.").arg(scriptName));
            fillList();
            updateControls();
            return true;
        }
        const auto result = lua_->run(scripts_[i].text, owner);
        reportLua(result, tr("%1 is running.").arg(scriptName));
        if (!result.ok) {
            if (error) {
                *error = result.line > 0 ? tr("Line %1: %2").arg(result.line).arg(QString::fromStdString(result.error))
                                         : QString::fromStdString(result.error);
            }
            fillList();  // undo the checkbox
            return false;
        }
        if (const int k = indexOf(scriptName); k >= 0) scripts_[k].enabled = lua_->isRunning(owner);
        emit logMessage(tr("Ran the Lua script %1.").arg(scriptName));
        fillList();
        updateControls();
        return true;
    }
    if (i < 0 || !assembler_) {
        if (error) *error = tr("Attach to a game first.");
        return false;
    }
    if (scripts_[i].enabled == enabled) return true;
    const auto result = assembler_->run(scripts_[i].text.toStdString(),
                                        enabled ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                        scripts_[i].runsAs().toStdString());
    if (current_.compare(name, Qt::CaseInsensitive) != 0) select(name);
    report(result, enabled ? tr("%1 enabled.").arg(scripts_[i].name) : tr("%1 disabled.").arg(scripts_[i].name));
    if (!result.ok) {
        if (error) {
            *error = result.line > 0 ? tr("Line %1: %2").arg(result.line).arg(QString::fromStdString(result.error))
                                     : QString::fromStdString(result.error);
        }
        fillList();  // undo the checkbox
        return false;
    }
    scripts_[i].enabled = enabled;
    emit logMessage(enabled ? tr("Enabled the script %1.").arg(scripts_[i].name) : tr("Disabled the script %1.").arg(scripts_[i].name));
    fillList();
    updateControls();
    return true;
}

bool ScriptsPanel::check(const QString& name, QString* report_) {
    const int i = indexOf(name);
    if (i >= 0 && scripts_[i].lua) {
        const auto result = mmod::scripting::LuaEngine::check(scripts_[i].text.toStdString(), scripts_[i].runsAs().toStdString());
        const QString what = tr("Looks good: the Lua syntax is fine (it hasn't been run).");
        reportLua(result, what);
        if (report_) *report_ = result.ok ? what : status_->text();
        return result.ok;
    }
    if (i < 0 || !assembler_) return false;
    // Check the part that would run next.
    const bool enabling = !scripts_[i].enabled;
    const auto result = assembler_->run(scripts_[i].text.toStdString(),
                                        enabling ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                        scripts_[i].runsAs().toStdString(), true);
    QString what;
    if (result.ok) {
        std::size_t bytes = 0;
        for (const auto& w : result.writes) bytes += w.bytes.size();
        what = tr("Looks good: the %1 part would write %2 bytes in %3 place(s).")
                   .arg(enabling ? QStringLiteral("[ENABLE]") : QStringLiteral("[DISABLE]"))
                   .arg(bytes)
                   .arg(result.writes.size());
    }
    report(result, what);
    if (report_) *report_ = result.ok ? what : status_->text();
    return result.ok;
}

bool ScriptsPanel::runConsole(const QString& line) {
    history_.removeAll(line);
    history_.append(line);
    while (history_.size() > 100) history_.removeFirst();
    historyPos_ = static_cast<int>(history_.size());
    log_->appendPlainText(QStringLiteral("> %1").arg(line));
    const auto result = lua_->run(line, QString::fromLatin1(kConsoleOwner), true);
    if (!result.ok) {
        log_->appendPlainText(tr("Error: %1").arg(QString::fromStdString(result.error)));
        return false;
    }
    if (!result.values.empty()) {
        QStringList values;
        for (const auto& v : result.values) values << QString::fromStdString(v);
        log_->appendPlainText(QStringLiteral("= %1").arg(values.join(QStringLiteral(", "))));
    }
    return true;
}

QString ScriptsPanel::createInjection(mmod::Address address, bool aob, QString* error) {
    if (!process_) return {};
    std::string problem;
    const auto text = mmod::injection_template(*process_, modules_, address, aob, &problem);
    if (!text) {
        if (error) *error = QString::fromStdString(problem);
        return {};
    }
    QString where = formatAddress(address);
    if (const auto* m = modules_.find(address)) where = formatModuleOffset(QString::fromStdWString(m->name), address - m->base);
    const QString name = addScript((aob ? tr("AOB injection at %1") : tr("Injection at %1")).arg(where), QString::fromStdString(*text));
    select(name);
    return name;
}

void ScriptsPanel::noteAgentScript(const QString& rawName, const QString& text, bool enabled, bool lua) {
    const QString name = rawName.trimmed();  // what the agent's script ran as
    int i = indexOfOwner(name, lua);
    if (i < 0) {
        QString unique = name;
        for (int n = 2; indexOf(unique) >= 0; ++n) unique = QStringLiteral("%1 (%2)").arg(name).arg(n);
        scripts_.append({unique, text, enabled, lua, unique == name ? QString() : name});
        i = static_cast<int>(scripts_.size()) - 1;
    } else {
        scripts_[i].text = text;
        scripts_[i].enabled = enabled;
    }
    fillList();
    select(scripts_[i].name);
    emit scriptsChanged();
}

void ScriptsPanel::syncLuaState() {
    bool changed = false;
    for (auto& s : scripts_) {
        if (!s.lua) continue;
        const bool running = lua_->isRunning(s.runsAs());
        if (s.enabled != running) {
            s.enabled = running;
            changed = true;
        }
    }
    if (changed) {
        fillList();
        updateControls();
    }
}

void ScriptsPanel::select(const QString& name) {
    const int i = indexOf(name);
    if (i < 0) return;
    saveEditor();
    current_ = scripts_[i].name;
    filling_ = true;
    list_->setCurrentRow(i);
    filling_ = false;
    showSelected();
}

void ScriptsPanel::fillList() {
    filling_ = true;
    list_->clear();
    for (const auto& s : scripts_) {
        auto* item = new QListWidgetItem(s.lua ? tr("%1  [Lua]").arg(s.name) : s.name, list_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(s.enabled ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(s.lua ? tr("Lua script") : tr("Auto Assembler script"));
    }
    const int i = indexOf(current_);
    if (i >= 0) list_->setCurrentRow(i);
    filling_ = false;
    updateControls();
}

void ScriptsPanel::showSelected() {
    filling_ = true;
    const int i = indexOf(current_);
    static_cast<ScriptHighlighter*>(highlighter_)->setLua(i >= 0 && scripts_[i].lua);
    editor_->setPlainText(i >= 0 ? scripts_[i].text : QString());
    editor_->setEnabled(i >= 0);
    filling_ = false;
    status_->clear();
    showSettings();
    updateControls();
}

void ScriptsPanel::showSettings() {
    const int i = indexOf(current_);
    const QList<CheatSetting> settings = i >= 0 && scripts_[i].lua ? cheatSettings(scripts_[i].text) : QList<CheatSetting>();
    QString shown = current_;
    for (const auto& s : settings) shown += QLatin1Char('\n') + s.variable + QLatin1Char('\t') + s.label;
    auto* layout = static_cast<QHBoxLayout*>(settings_->layout());
    if (shown == settingsShown_) {
        // The same settings: only numbers changed by hand in the editor are shown.
        for (const auto& s : settings) {
            auto* box = settings_->findChild<QDoubleSpinBox*>(QStringLiteral("scriptSetting_") + s.variable);
            if (box && !box->hasFocus() && box->value() != s.value) {
                const QSignalBlocker block(box);
                box->setValue(s.value);
            }
        }
        return;
    }
    settingsShown_ = shown;
    while (QLayoutItem* item = layout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const auto& s : settings) {
        auto* label = new QLabel(s.label + QLatin1Char(':'), settings_);
        auto* box = new QDoubleSpinBox(settings_);
        box->setObjectName(QStringLiteral("scriptSetting_") + s.variable);
        box->setRange(-1e6, 1e6);
        box->setDecimals(3);
        box->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
        box->setKeyboardTracking(false);  // a change when Enter is pressed or the box is left, not per key
        box->setValue(s.value);
        box->setToolTip(tr("Changes the number in the script (the line with \"setting:\"); a running script starts "
                           "again with it."));
        const QString variable = s.variable;
        connect(box, &QDoubleSpinBox::valueChanged, this, [this, variable](double v) { settingChanged(variable, v); });
        layout->addWidget(label);
        layout->addWidget(box);
    }
    layout->addStretch(1);
    settings_->setVisible(!settings.isEmpty());
}

void ScriptsPanel::settingChanged(const QString& variable, double value) {
    const int i = indexOf(current_);
    if (i < 0) return;
    const QString text = withCheatSetting(scripts_[i].text, variable, value);
    if (text == scripts_[i].text) return;
    const QString name = scripts_[i].name;
    const bool running = scripts_[i].enabled;
    // The editor shows the new number (its cursor kept); the boxes stay as they are.
    scripts_[i].text = text;
    filling_ = true;
    const int at = editor_->textCursor().position();
    editor_->setPlainText(text);
    QTextCursor cursor = editor_->textCursor();
    cursor.setPosition(std::min(at, static_cast<int>(text.size())));
    editor_->setTextCursor(cursor);
    filling_ = false;
    emit scriptsChanged();
    if (running) {
        QString error;
        if (!setEnabled(name, false, &error) || !setEnabled(name, true, &error)) {
            showProblem(tr("%1 didn't start again with the new setting: %2").arg(name, error), 0);
        } else {
            status_->setStyleSheet(QString());
            status_->setText(tr("Running again with the new setting."));
        }
    }
}

void ScriptsPanel::saveEditor() {
    const int i = indexOf(current_);
    if (i >= 0 && scripts_[i].text != editor_->toPlainText() && editor_->isEnabled()) {
        scripts_[i].text = editor_->toPlainText();
        emit scriptsChanged();
    }
}

void ScriptsPanel::updateControls() {
    const int i = indexOf(current_);
    const bool lua = i >= 0 && scripts_[i].lua;
    const bool usable = lua || assembler_ != nullptr;  // Lua runs without a game too
    deleteButton_->setEnabled(i >= 0 && !scripts_[i].enabled);
    checkButton_->setEnabled(i >= 0 && usable);
    toggleButton_->setEnabled(i >= 0 && usable);
    toggleButton_->setText(i >= 0 && scripts_[i].enabled ? (lua ? tr("Stop") : tr("Disable")) : (lua ? tr("Run") : tr("Enable")));
}

QJsonArray ScriptsPanel::scriptsJson() const {
    QJsonArray out;
    for (const auto& s : scripts_) {
        QJsonObject o{{"name", s.name}, {"text", s.text}};
        if (s.lua) o["language"] = QStringLiteral("lua");
        out.append(o);
    }
    return out;
}

void ScriptsPanel::loadScriptsJson(const QJsonArray& json) {
    // Keep scripts that are enabled right now (their [DISABLE] part or onDisable is still needed).
    QList<Script> kept;
    for (const auto& s : scripts_) {
        if (s.enabled) kept.append(s);
    }
    scripts_ = kept;
    for (const auto& v : json) {
        const QJsonObject o = v.toObject();
        const QString name = o.value("name").toString();
        if (name.isEmpty() || indexOf(name) >= 0) continue;
        scripts_.append({name, o.value("text").toString(), false, o.value("language").toString() == QLatin1String("lua")});
    }
    current_ = scripts_.isEmpty() ? QString() : scripts_.front().name;
    fillList();
    showSelected();
}

}  // namespace mmod::app
