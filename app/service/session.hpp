#pragma once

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

// What MMOD offers to local agents (CLI and MCP): one session with an attached game, its Unreal
// reader, a scanner, an address list with freezes, and every tool the in-app assistant has.
//
// The tool list is the assistant's (ai::Toolbox::definitions()) plus the session tools below, so
// a tool added to MMOD is available to agents automatically.
class Session final : public QObject {
    Q_OBJECT

public:
    explicit Session(QObject* parent = nullptr);
    ~Session() override;

    // attach, detach, list_processes, undo, open_project, save_project, allow_writes
    static QJsonArray sessionToolDefinitions();
    // Session tools first, then the assistant's tools. Each has name, description, input_schema.
    static QJsonArray allToolDefinitions();
    static bool isReadOnly(const QString& tool);

    // {"tool": "<name>", "input": {...}} -> {"ok": true, "result": "<text>", "is_error": bool}
    QJsonObject handle(const QJsonObject& request);
    ai::ToolResult call(const QString& tool, const QJsonObject& input);

    bool hasFrozenValues() const;
    bool isAttached() const { return process_.has_value(); }

private:
    ai::ToolResult attach(const QJsonObject& input);
    ai::ToolResult detach();
    ai::ToolResult listProcesses(const QJsonObject& input) const;
    ai::ToolResult openProject(const QJsonObject& input);
    ai::ToolResult saveProject(const QJsonObject& input);
    void checkAlive();

    std::optional<mmod::Process> process_;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    AddressListModel model_;
    ai::Toolbox toolbox_;
    QString lastProcessName_;
    QTimer* freezeTimer_ = nullptr;
    QTimer* aliveTimer_ = nullptr;
    int aliveTicks_ = 0;
};

}  // namespace mmod::app::service
