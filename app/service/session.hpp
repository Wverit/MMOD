#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>
#include <optional>

#include <mmod/core/process.hpp>
#include <mmod/core/unreal.hpp>

#include "../address_list.hpp"
#include "../ai/toolbox.hpp"

class QTimer;

namespace mmod::app::service {

// When the session runs inside MMOD's window, the window does attaching and project files itself
// (so the user sees them happen) through this interface.
class SessionHost {
public:
    virtual ~SessionHost() = default;
    virtual ai::ToolResult hostAttach(std::uint32_t pid) = 0;
    virtual ai::ToolResult hostDetach() = 0;
    virtual ai::ToolResult hostOpenProject(const QString& path) = 0;
    virtual ai::ToolResult hostSaveProject(const QString& path) = 0;
};

// One finished agent command, for the Agent Activity panel.
struct Activity {
    QDateTime time;
    QString client;      // "cli", "mcp", ...
    QString tool;
    QJsonObject input;
    QString result;
    bool isError = false;
    bool changesGame = false;  // write_value, freeze_value, undo
    qint64 milliseconds = 0;
};

// What MMOD offers to local agents (CLI and MCP): a session with an attached game, its Unreal
// reader, a scanner, an address list with freezes, and every tool the in-app assistant has.
//
// The tool list is the assistant's (ai::Toolbox::definitions()) plus the session tools below, so
// a tool added to MMOD is available to agents automatically.
//
// Two modes:
//  - standalone (the hidden background service): owns its process, address list and freezes;
//  - hosted in MMOD's window: uses the window's game, address list and Unreal reader, so
//    everything an agent does shows up in the window. The window calls setTarget()/setReader().
class Session final : public QObject {
    Q_OBJECT

public:
    explicit Session(QObject* parent = nullptr);                                // standalone
    Session(AddressListModel* model, SessionHost* host, QObject* parent = nullptr);  // hosted
    ~Session() override;

    // attach, detach, list_processes, undo, open_project, save_project, allow_writes
    static QJsonArray sessionToolDefinitions();
    // Session tools first, then the assistant's tools. Each has name, description, input_schema.
    static QJsonArray allToolDefinitions();
    static bool isReadOnly(const QString& tool);
    static bool changesGame(const QString& tool);

    // Finds a running program by name (exact, then partial; programs before system processes)
    // or PID. Returns 0 and sets *error if nothing matches; *others lists further matches.
    static std::uint32_t findProcess(const QString& target, QStringList* others, QString* error);

    // {"tool": "<name>", "input": {...}, "client": "cli"} -> {"ok": true, "result": "...", "is_error": bool}
    QJsonObject handle(const QJsonObject& request);
    ai::ToolResult call(const QString& tool, const QJsonObject& input);

    // Hosted mode: the window's current game (nullptr when detached), its modules and reader.
    void setTarget(mmod::Process* process, const mmod::ModuleMap& modules);
    void shareScanner(std::shared_ptr<mmod::Scanner> scanner, std::function<QString()> busy) {
        toolbox_.shareScanner(std::move(scanner), std::move(busy));
    }
    void shareAssembler(std::shared_ptr<mmod::AutoAssembler> assembler) { toolbox_.shareAssembler(std::move(assembler)); }
    void shareLua(std::shared_ptr<LuaRuntime> lua) { toolbox_.shareLua(std::move(lua)); }
    void shareClock(std::shared_ptr<GameClock> clock) { toolbox_.shareClock(std::move(clock)); }
    void setModules(const mmod::ModuleMap& modules);
    void setReader(std::shared_ptr<mmod::unreal::Reader> reader);

    bool isHosted() const { return host_ != nullptr; }
    bool hasFrozenValues() const;
    bool isAttached() const { return process_ != nullptr; }

signals:
    void activityStarted(const QString& client, const QString& tool, const QJsonObject& input);
    void activityFinished(const mmod::app::service::Activity& activity);

private:
    ai::ToolResult attach(const QJsonObject& input);
    ai::ToolResult detach();
    ai::ToolResult listProcesses(const QJsonObject& input) const;
    ai::ToolResult openProject(const QJsonObject& input);
    ai::ToolResult saveProject(const QJsonObject& input);
    void checkAlive();

    SessionHost* host_ = nullptr;
    std::optional<mmod::Process> ownProcess_;  // standalone
    std::unique_ptr<AddressListModel> ownModel_;  // standalone
    AddressListModel* model_ = nullptr;
    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    ai::Toolbox toolbox_;
    std::shared_ptr<LuaRuntime> ownLua_;  // standalone: Lua scripts run here
    std::shared_ptr<GameClock> ownClock_;  // standalone: the speedhack
    QJsonObject projectExtras_;  // project sections this service doesn't use (kept when saving)
    QString lastProcessName_;
    QTimer* freezeTimer_ = nullptr;
    QTimer* aliveTimer_ = nullptr;
    int aliveTicks_ = 0;
    bool busy_ = false;  // a command is running (scans and watches let events through meanwhile)
    QString busyWith_;
};

}  // namespace mmod::app::service

Q_DECLARE_METATYPE(mmod::app::service::Activity)
