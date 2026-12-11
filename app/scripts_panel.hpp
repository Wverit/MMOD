#pragma once

#include <QJsonArray>
#include <QList>
#include <QStringList>
#include <QWidget>

#include <memory>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/unreal.hpp>

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QSyntaxHighlighter;

namespace mmod::scripting {
struct LuaResult;
}

namespace mmod::app {

class LuaRuntime;

// The Scripts tab: Auto Assembler scripts (code injections and patches) and Lua scripts, each with
// a checkbox. Auto Assembler: ticking runs the [ENABLE] part, unticking the [DISABLE] part. Lua:
// ticking runs the script (its timers and hotkeys keep going), unticking calls its onDisable()
// and stops them. A Lua console below the log runs single lines. Scripts are kept in the project
// file; they always load disabled.
class ScriptsPanel final : public QWidget {
    Q_OBJECT

public:
    struct Script {
        QString name;
        QString text;
        bool enabled = false;
        bool lua = false;  // a Lua script (else Auto Assembler)
        // What the script runs as in the Lua engine / Auto Assembler (its memory, timers): the
        // name, unless an agent's script had to be listed under another name.
        QString owner;
        QString runsAs() const { return owner.isEmpty() ? name : owner; }
    };

    explicit ScriptsPanel(QWidget* parent = nullptr);
    ~ScriptsPanel() override;

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules);
    void setReader(std::shared_ptr<mmod::unreal::Reader> reader);
    // The Auto Assembler for the attached game (shared with agents), or null when detached.
    std::shared_ptr<mmod::AutoAssembler> assembler() const { return assembler_; }
    // The Lua engine (shared with agents).
    std::shared_ptr<LuaRuntime> luaRuntime() const { return lua_; }

    // Scripts.
    QString addScript(const QString& name, const QString& text, bool lua = false);  // returns the (unique) name used
    bool removeScript(const QString& name);
    QList<Script> scripts() const { return scripts_; }
    bool setText(const QString& name, const QString& text);
    // Auto Assembler: runs the [ENABLE] or [DISABLE] part. Lua: runs the script or stops it.
    // On failure *error has the problem (with its line).
    bool setEnabled(const QString& name, bool enabled, QString* error = nullptr);
    bool isEnabled(const QString& name) const;
    // Checks a script without changing the game (Auto Assembler: parses, assembles, checks
    // asserts; Lua: the syntax).
    bool check(const QString& name, QString* report = nullptr);
    // A new code injection script for the instruction at `address` (AOB: found by bytes).
    QString createInjection(mmod::Address address, bool aob, QString* error = nullptr);
    // A script an agent ran (shown in the list with its state).
    void noteAgentScript(const QString& name, const QString& text, bool enabled, bool lua = false);
    void select(const QString& name);

    // The Lua console: runs one line (an expression shows its value). Returns false on an error.
    bool runConsole(const QString& line);

    // Ready-made Lua scripts to start from.
    static QStringList luaStarterNames();
    static QString luaStarter(const QString& name);

    QJsonArray scriptsJson() const;
    void loadScriptsJson(const QJsonArray& json);

signals:
    void scriptsChanged();  // added, removed or edited (the project has unsaved changes)
    void logMessage(const QString& message);

private:
    int indexOf(const QString& name) const;
    void fillList();
    void showSelected();
    void saveEditor();
    void report(const mmod::ScriptResult& result, const QString& what);
    void reportLua(const mmod::scripting::LuaResult& result, const QString& what);
    void showProblem(const QString& text, int line);
    void updateControls();
    void syncLuaState();  // the Lua scripts' checkboxes follow the engine (agents, undo, errors)
    void luaScriptRan(const QString& owner, const QString& code);  // list scripts run from elsewhere
    int indexOfOwner(const QString& owner, bool lua) const;
    void newScript(bool lua, const QString& starter = {});
    // The selected Lua script's settings ("-- setting:" lines, see cheatSettings) as number boxes;
    // rebuilt only when which settings it has changes (not while one is being typed in).
    void showSettings();
    void settingChanged(const QString& variable, double value);

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::AutoAssembler> assembler_;
    std::shared_ptr<LuaRuntime> lua_;
    QList<Script> scripts_;
    QString current_;
    bool filling_ = false;
    QStringList history_;  // console lines, oldest first
    int historyPos_ = 0;

    QListWidget* list_ = nullptr;
    QPlainTextEdit* editor_ = nullptr;
    QSyntaxHighlighter* highlighter_ = nullptr;
    QPlainTextEdit* log_ = nullptr;
    QLineEdit* console_ = nullptr;
    QLabel* status_ = nullptr;
    QWidget* settings_ = nullptr;
    QString settingsShown_;  // which settings the boxes are for (script and variables)
    QPushButton* newButton_ = nullptr;
    QPushButton* deleteButton_ = nullptr;
    QPushButton* checkButton_ = nullptr;
    QPushButton* toggleButton_ = nullptr;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
};

}  // namespace mmod::app
