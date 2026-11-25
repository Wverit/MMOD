#include "session.hpp"

#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <QTimer>

#include <system_error>

#include "../project_file.hpp"

namespace mmod::app::service {
namespace {

QJsonObject schema(const QJsonObject& properties, const QStringList& required = {}) {
    QJsonObject s{{"type", "object"}, {"properties", properties}};
    if (!required.isEmpty()) s["required"] = QJsonArray::fromStringList(required);
    return s;
}

QJsonObject tool(const QString& name, const QString& description, const QJsonObject& inputSchema) {
    return {{"name", name}, {"description", description}, {"input_schema", inputSchema}};
}

}  // namespace

QJsonArray Session::sessionToolDefinitions() {
    QJsonArray tools;
    tools.append(tool("attach",
                      "Attaches to a running game by process name (e.g. MISERY-Win64-Shipping.exe, or part of it "
                      "like MISERY) or PID, and checks whether it's an Unreal Engine 5 game. Replaces any earlier "
                      "attachment. For single-player or offline play only.",
                      schema({{"target", QJsonObject{{"type", "string"}, {"description", "Process name (or part of it) or PID"}}}},
                             {"target"})));
    tools.append(tool("detach", "Detaches from the game. Frozen values stop being held.", schema({})));
    tools.append(tool("list_processes",
                      "Lists running programs (Windows components and services hidden unless include_system).",
                      schema({{"filter", QJsonObject{{"type", "string"}, {"description", "Only names containing this"}}},
                              {"include_system", QJsonObject{{"type", "boolean"}, {"description", "Also list Windows components and services"}}}})));
    tools.append(tool("undo", "Reverts the most recent write_value or freeze_value made in this session.", schema({})));
    tools.append(tool("open_project",
                      "Loads an MMOD project file (.mmod) into the session's address list (as saved by MMOD's window or save_project).",
                      schema({{"path", QJsonObject{{"type", "string"}, {"description", "Path to a .mmod file"}}}}, {"path"})));
    tools.append(tool("save_project", "Saves the session's address list to an MMOD project file (.mmod), which MMOD's window can open.",
                      schema({{"path", QJsonObject{{"type", "string"}, {"description", "Path to write, e.g. C:\\Mods\\game.mmod"}}}},
                             {"path"})));
    tools.append(tool("allow_writes",
                      "Turns changes to the game (write_value, freeze_value) on or off for this session. On by default.",
                      schema({{"allowed", QJsonObject{{"type", "boolean"}, {"description", "true to allow changes"}}}}, {"allowed"})));
    return tools;
}

QJsonArray Session::allToolDefinitions() {
    QJsonArray all = sessionToolDefinitions();
    for (const auto& t : ai::Toolbox::definitions()) all.append(t);
    return all;
}

bool Session::isReadOnly(const QString& tool) {
    static const QStringList readOnly{"list_processes", "get_context", "unreal_find_objects", "unreal_describe",
                                      "read_value", "scan_results"};
    return readOnly.contains(tool);
}

Session::Session(QObject* parent) : QObject(parent) {
    toolbox_.setAddressList(&model_);
    toolbox_.setFrontend(ai::Toolbox::Frontend::Agent);
    freezeTimer_ = new QTimer(this);
    freezeTimer_->setInterval(100);
    connect(freezeTimer_, &QTimer::timeout, &model_, &AddressListModel::applyFreezes);
    aliveTimer_ = new QTimer(this);
    aliveTimer_->setInterval(1000);
    connect(aliveTimer_, &QTimer::timeout, this, &Session::checkAlive);
}

Session::~Session() {
    detach();
}

bool Session::hasFrozenValues() const {
    for (const auto& e : model_.entries()) {
        if (e.frozen) return true;
    }
    return false;
}

QJsonObject Session::handle(const QJsonObject& request) {
    const QString name = request.value("tool").toString();
    const ai::ToolResult result = call(name, request.value("input").toObject());
    return {{"ok", true}, {"result", result.content}, {"is_error", result.isError}};
}

ai::ToolResult Session::call(const QString& name, const QJsonObject& input) {
    if (name == "attach") return attach(input);
    if (name == "detach") return detach();
    if (name == "list_processes") return listProcesses(input);
    if (name == "open_project") return openProject(input);
    if (name == "save_project") return saveProject(input);
    if (name == "allow_writes") {
        if (!input.value("allowed").isBool()) return {"Give allowed: true or false.", true};
        toolbox_.setWritesAllowed(input.value("allowed").toBool());
        return {toolbox_.writesAllowed() ? "Changes to the game are allowed." : "Changes to the game are switched off."};
    }
    if (name == "undo") {
        const QString what = toolbox_.undoLast();
        return what.isEmpty() ? ai::ToolResult{"Nothing to undo.", true} : ai::ToolResult{"Undid the change to " + what + "."};
    }

    bool known = false;
    for (const auto& t : ai::Toolbox::definitions()) known = known || t.toObject().value("name").toString() == name;
    if (!known) return {QStringLiteral("Unknown tool '%1'. `mmod-cli tools` lists them.").arg(name), true};

    model_.refresh();  // so get_context shows current values
    const ai::ToolCall toolCall{QStringLiteral("cli"), name, input};
    if (ai::Toolbox::needsApproval(name)) {
        // Agents' own permission prompts are the approval here; MMOD applies the change directly.
        auto prepared = toolbox_.prepare(toolCall);
        if (auto* error = std::get_if<ai::ToolResult>(&prepared)) return *error;
        auto result = toolbox_.apply(std::get<ai::Change>(prepared));
        result.content.replace(QStringLiteral("Approved and done: "), QStringLiteral("Done: "));
        return result;
    }
    return toolbox_.run(toolCall);
}

ai::ToolResult Session::attach(const QJsonObject& input) {
    const QString target = input.value("target").toString().trimmed();
    if (target.isEmpty()) return {"Give a process name or PID.", true};

    std::uint32_t pid = 0;
    bool isNumber = false;
    const uint number = target.toUInt(&isNumber);
    QStringList others;
    if (isNumber) {
        pid = number;
    } else {
        // Exact name first, then names containing the text; programs before system processes.
        const auto processes = mmod::list_processes();
        auto pick = [&](auto matches) {
            for (const bool system : {false, true}) {
                for (const auto& p : processes) {
                    if (p.is_system != system || !matches(QString::fromStdWString(p.name))) continue;
                    if (!pid) {
                        pid = p.pid;
                    } else if (others.size() < 5) {
                        others << QStringLiteral("%1 (PID %2)").arg(QString::fromStdWString(p.name)).arg(p.pid);
                    }
                }
            }
        };
        pick([&](const QString& n) { return n.compare(target, Qt::CaseInsensitive) == 0 ||
                                            n.compare(target + ".exe", Qt::CaseInsensitive) == 0; });
        if (!pid) pick([&](const QString& n) { return n.contains(target, Qt::CaseInsensitive); });
        if (!pid) return {QStringLiteral("No running program matches '%1'. list_processes shows what's running.").arg(target), true};
    }

    mmod::Process opened;
    try {
        opened = mmod::Process::open(pid);
    } catch (const std::system_error& e) {
        return {QStringLiteral("Can't open PID %1: %2 (games started as administrator need MMOD run as administrator too).")
                    .arg(pid)
                    .arg(QString::fromLocal8Bit(e.what())),
                true};
    }
    detach();
    process_.emplace(std::move(opened));
    lastProcessName_ = QString::fromStdWString(process_->name());
    modules_ = mmod::ModuleMap(process_->modules());
    model_.setProcess(&*process_, modules_);
    toolbox_.setProcess(&*process_, modules_);
    std::string error;
    reader_ = std::shared_ptr<mmod::unreal::Reader>(mmod::unreal::Reader::attach(*process_, modules_, &error));
    toolbox_.setReader(reader_);
    freezeTimer_->start();
    aliveTicks_ = 0;
    aliveTimer_->start();

    QString text = QStringLiteral("Attached to %1 (PID %2).").arg(lastProcessName_).arg(process_->pid());
    if (reader_) {
        text += QStringLiteral(" Unreal Engine 5: %1 objects, world %2; Unreal paths (player..., world...) work.")
                    .arg(reader_->object_count())
                    .arg(QString::fromStdString(reader_->object_name(reader_->world())));
    } else {
        text += QStringLiteral(" Not an Unreal Engine 5 game (%1); use the memory scanner.").arg(QString::fromStdString(error));
    }
    if (!others.isEmpty()) text += QStringLiteral(" Other matches: %1.").arg(others.join(", "));
    return {text};
}

ai::ToolResult Session::detach() {
    if (!process_) return {"Not attached."};
    freezeTimer_->stop();
    aliveTimer_->stop();
    toolbox_.setProcess(nullptr, {});
    toolbox_.setReader(nullptr);
    model_.setProcess(nullptr, {});
    reader_.reset();
    const QString name = QString::fromStdWString(process_->name());
    process_.reset();
    return {QStringLiteral("Detached from %1.").arg(name)};
}

ai::ToolResult Session::listProcesses(const QJsonObject& input) const {
    const QString filter = input.value("filter").toString().trimmed();
    const bool includeSystem = input.value("include_system").toBool();
    QStringList lines;
    for (const auto& p : mmod::list_processes()) {
        if (p.is_system && !includeSystem) continue;
        const QString name = QString::fromStdWString(p.name);
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive)) continue;
        lines << QStringLiteral("%1  PID %2  %3").arg(name).arg(p.pid).arg(p.is64bit ? "x64" : "x86");
    }
    lines.sort(Qt::CaseInsensitive);
    return {QStringLiteral("%1 programs%2:\n").arg(lines.size()).arg(filter.isEmpty() ? QString() : " matching '" + filter + "'") +
            lines.join('\n')};
}

ai::ToolResult Session::openProject(const QJsonObject& input) {
    const QString path = input.value("path").toString();
    QString error;
    QString processName;
    if (!readProjectFile(path, &model_, &processName, &error)) return {error, true};
    model_.refresh();
    return {QStringLiteral("Opened %1: %2 entries%3.")
                .arg(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()))
                .arg(model_.rowCount())
                .arg(processName.isEmpty() ? QString() : QStringLiteral(" (made for %1)").arg(processName))};
}

ai::ToolResult Session::saveProject(const QJsonObject& input) {
    const QString path = input.value("path").toString();
    if (path.isEmpty()) return {"Give a path.", true};
    QString error;
    if (!writeProjectFile(path, model_, lastProcessName_, &error)) return {error, true};
    return {QStringLiteral("Saved %1 entries to %2.").arg(model_.rowCount()).arg(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()))};
}

void Session::checkAlive() {
    if (!process_) return;
    if (!process_->is_running()) {
        detach();
        return;
    }
    if (++aliveTicks_ % 5 == 0) {  // pick up newly loaded DLLs
        modules_ = mmod::ModuleMap(process_->modules());
        model_.setProcess(&*process_, modules_);
        toolbox_.setModules(modules_);
    }
}

}  // namespace mmod::app::service
