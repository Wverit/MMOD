#include "assistant.hpp"

#include <QJsonDocument>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>

namespace mmod::app::ai {
namespace {

struct Price {
    const char* prefix;
    double input, output, cacheRead, cacheWrite;  // US dollars per million tokens
};

// Claude API list prices (first-party). Cache writes are the 5-minute rate (1.25x input).
constexpr Price kPrices[] = {
    {"claude-opus-5-5", 4.0, 20.0, 0.20, 5.0},
    {"claude-sonnet-5-5", 2.0, 10.0, 0.10, 2.5},
    {"claude-haiku-5-5", 0.10, 0.50, 0.01, 0.125},
    {"claude-fable-5-2", 8.0, 40.0, 0.20, 10.0},
};

QJsonObject textBlock(const QString& text) {
    return {{"type", "text"}, {"text", text}};
}

}  // namespace

double Usage::estimatedCost(const QString& model) const {
    for (const auto& p : kPrices) {
        if (model == QLatin1String(p.prefix)) {
            return (inputTokens * p.input + outputTokens * p.output + cacheReadTokens * p.cacheRead +
                    cacheWriteTokens * p.cacheWrite) / 1e6;
        }
    }
    return -1;
}

QString Assistant::systemPrompt() {
    return QStringLiteral(R"(You are the assistant built into MMOD, a game-modding tool for Windows. You help the user find and change values in the single-player or offline game MMOD is attached to (health, stamina, ammo, money, hunger and so on), using MMOD's tools.

How to work:
- Start with get_context to see what MMOD is attached to and what's in the user's address list.
- In Unreal Engine games, values have names. Explore from "player" with unreal_describe (use `filter` with a word like "health"), follow fields that point to other objects (e.g. player.PlayerInventory), and read values. Survival and RPG stats often live in a component, not on the character itself. Unreal paths you add or change are saved as pointer chains that keep working after a restart.
- In other games, use the memory scanner: scan_first for the value shown on screen, ask the user to change it in the game (take damage, spend money), then scan_next (decreased, exact, ...) until a few addresses remain. Floats often display rounded; if an exact int32 scan finds nothing, try float. Unknown values (like a bar without a number) start with scan_type "unknown" and narrow with increased/decreased/changed/unchanged.
- When you need the user to do something in the game, say exactly what and end your turn; they'll reply when done.
- write_value and freeze_value always ask the user to approve first, and the user can switch changes off. Read the current value first, and give a short `reason`. Prefer add_to_address_list when the user just wants to keep track of something.
- Keep replies short and practical, in plain language: the user may not know memory-editing terms. When you find something, say what it is and where (the Unreal path or address).

Scope: MMOD is for single-player and offline play. If the user is in an online session with other players, or asks to get around anti-cheat or affect other players, decline that part and explain briefly.)");
}

Assistant::Assistant(Toolbox* toolbox, QObject* parent) : QObject(parent), toolbox_(toolbox) {
    toolWatcher_ = new QFutureWatcher<ToolResult>(this);
    connect(toolWatcher_, &QFutureWatcher<ToolResult>::finished, this, [this] {
        if (!backgroundCall_) return;  // stopped
        const ToolCall call = *backgroundCall_;
        backgroundCall_.reset();
        finishTool(call, toolWatcher_->result());
    });
    retryTimer_ = new QTimer(this);
    retryTimer_->setSingleShot(true);
    connect(retryTimer_, &QTimer::timeout, this, &Assistant::requestNext);
}

Assistant::~Assistant() {
    toolbox_->cancelScan();
    toolWatcher_->waitForFinished();
}

void Assistant::setTransport(Transport* transport) {
    if (transport_) disconnect(transport_, nullptr, this, nullptr);
    transport_ = transport;
    if (transport_) {
        connect(transport_, &Transport::replied, this, &Assistant::onReplied);
        connect(transport_, &Transport::failed, this, &Assistant::onFailed);
    }
}

void Assistant::setBusy(bool busy) {
    if (busy_ == busy) return;
    busy_ = busy;
    emit busyChanged(busy_);
}

QJsonObject Assistant::requestBody() const {
    QJsonObject body{
        {"model", model_},
        {"max_tokens", 16000},
        {"system", QJsonArray{textBlock(systemPrompt())}},
        {"tools", Toolbox::definitions()},
        {"messages", messages_},
        {"thinking", QJsonObject{{"type", "adaptive"}, {"display", "summarized"}}},
        {"output_config", QJsonObject{{"effort", effort_}}},
        // Caches the system prompt, tools and conversation so far; each round only pays for what's new.
        {"cache_control", QJsonObject{{"type", "ephemeral"}}},
    };
    // If Claude's safety checks decline a request, the API retries it on a fallback model.
    // (Haiku has no server-side fallback.)
    if (!model_.startsWith(QLatin1String("claude-haiku"))) body["fallbacks"] = "default";
    return body;
}

void Assistant::send(const QString& text) {
    const QString trimmed = text.trimmed();
    if (busy_ || trimmed.isEmpty()) return;
    if (!transport_) {
        emit notice(tr("Add your Claude API key in the assistant's Settings first."));
        return;
    }
    checkpoint_ = static_cast<int>(messages_.size());
    messages_.append(QJsonObject{{"role", "user"}, {"content", trimmed}});
    rounds_ = 0;
    emit userMessage(trimmed);
    setBusy(true);
    requestNext();
}

void Assistant::requestNext() {
    if (!transport_) return;
    transport_->send(requestBody());
}

void Assistant::onReplied(const QJsonObject& response) {
    if (!busy_) return;  // stopped meanwhile
    attempts_ = 0;

    const QJsonObject usage = response.value("usage").toObject();
    usage_.inputTokens += usage.value("input_tokens").toInteger();
    usage_.outputTokens += usage.value("output_tokens").toInteger();
    usage_.cacheReadTokens += usage.value("cache_read_input_tokens").toInteger();
    usage_.cacheWriteTokens += usage.value("cache_creation_input_tokens").toInteger();
    emit usageChanged();

    const QString stop = response.value("stop_reason").toString();
    const QJsonArray content = response.value("content").toArray();

    if (stop == QLatin1String("refusal")) {
        const QString category = response.value("stop_details").toObject().value("category").toString();
        rollBack();
        emit notice(category.isEmpty() ? tr("Claude declined this request. Try rephrasing it.")
                                       : tr("Claude declined this request (%1). Try rephrasing it.").arg(category));
        return;
    }

    // Echo the reply back unchanged, except: after a fallback, blocks before the last "fallback"
    // marker that belong to the declined attempt (thinking, tool calls) must be left out.
    int lastFallback = -1;
    for (int i = 0; i < content.size(); ++i) {
        if (content[i].toObject().value("type").toString() == QLatin1String("fallback")) lastFallback = i;
    }
    QJsonArray echoed;
    QList<ToolCall> calls;
    for (int i = 0; i < content.size(); ++i) {
        const QJsonObject block = content[i].toObject();
        const QString type = block.value("type").toString();
        const bool beforeFallback = i < lastFallback;
        if (beforeFallback && (type == "thinking" || type == "redacted_thinking" || type == "tool_use" ||
                               type == "server_tool_use")) {
            continue;
        }
        echoed.append(block);
        if (type == "text") {
            const QString text = block.value("text").toString();
            if (!text.trimmed().isEmpty()) emit assistantText(text);
        } else if (type == "thinking") {
            const QString text = block.value("thinking").toString();
            if (!text.trimmed().isEmpty()) emit thinkingText(text);
        } else if (type == "tool_use") {
            calls.append({block.value("id").toString(), block.value("name").toString(), block.value("input").toObject()});
        } else if (type == "fallback") {
            emit logMessage(tr("AI: %1 declined; %2 continued.")
                                .arg(block.value("from").toObject().value("model").toString(),
                                     block.value("to").toObject().value("model").toString()));
        }
    }
    if (!echoed.isEmpty()) messages_.append(QJsonObject{{"role", "assistant"}, {"content", echoed}});

    if (stop == QLatin1String("tool_use") && !calls.isEmpty()) {
        if (++rounds_ > kMaxToolRounds) {
            rollBack();
            emit notice(tr("Stopped after %1 rounds of tool use without an answer.").arg(kMaxToolRounds));
            return;
        }
        pendingCalls_.clear();
        for (const auto& call : calls) pendingCalls_.enqueue(call);
        toolResults_ = QJsonArray();
        runNextTool();
        return;
    }
    if (stop == QLatin1String("max_tokens")) {
        endTurn(tr("The reply was cut off because it got too long."));
        return;
    }
    endTurn();
}

void Assistant::onFailed(int status, const QString& message, bool retryable, int retryAfter) {
    if (!busy_) return;
    if (retryable && attempts_ < 3) {
        const int delay = retryAfter > 0 ? retryAfter : 2 << attempts_;  // 2, 4, 8 seconds
        ++attempts_;
        emit logMessage(tr("AI: request failed (%1), retrying in %2 s.").arg(message).arg(delay));
        retryTimer_->start(delay * 1000);
        return;
    }
    attempts_ = 0;
    rollBack();
    if (status == 401) {
        emit notice(tr("Your Claude API key was rejected. Check it in the assistant's Settings."));
    } else if (status == 0) {
        emit notice(tr("Couldn't reach the Claude API: %1").arg(message));
    } else {
        emit notice(tr("The Claude API returned an error (%1): %2").arg(status).arg(message));
    }
}

void Assistant::runNextTool() {
    if (!busy_) return;
    if (pendingCalls_.isEmpty()) {
        messages_.append(QJsonObject{{"role", "user"}, {"content", toolResults_}});
        toolResults_ = QJsonArray();
        requestNext();
        return;
    }
    const ToolCall call = pendingCalls_.dequeue();
    const QString input = QString::fromUtf8(QJsonDocument(call.input).toJson(QJsonDocument::Compact));
    emit toolStarted(call.name, input);
    emit logMessage(tr("AI tool: %1 %2").arg(call.name, input));

    if (Toolbox::needsApproval(call.name)) {
        auto prepared = toolbox_->prepare(call);
        if (auto* result = std::get_if<ToolResult>(&prepared)) {
            finishTool(call, *result);
            return;
        }
        pendingChange_ = std::get<Change>(prepared);
        approvalCall_ = call;
        emit approvalRequested(pendingChange_->summary(), pendingChange_->reason);
        return;
    }
    if (Toolbox::runsInBackground(call.name)) {
        backgroundCall_ = call;
        Toolbox* toolbox = toolbox_;
        toolWatcher_->setFuture(QtConcurrent::run([toolbox, call] { return toolbox->run(call); }));
        return;
    }
    finishTool(call, toolbox_->run(call));
}

void Assistant::finishTool(const ToolCall& call, const ToolResult& result) {
    emit toolFinished(call.name, result.content, result.isError);
    QJsonObject block{{"type", "tool_result"}, {"tool_use_id", call.id}, {"content", result.content}};
    if (result.isError) block["is_error"] = true;
    toolResults_.append(block);
    QTimer::singleShot(0, this, &Assistant::runNextTool);  // let the UI breathe between tools
}

void Assistant::approve() {
    if (!pendingChange_ || !approvalCall_) return;
    const ToolResult result = toolbox_->apply(*pendingChange_);
    const ToolCall call = *approvalCall_;
    emit logMessage(tr("AI change approved: %1").arg(pendingChange_->summary()));
    pendingChange_.reset();
    approvalCall_.reset();
    emit approvalFinished(true);
    emit undoAvailable(toolbox_->undoCount());
    finishTool(call, result);
}

void Assistant::deny() {
    if (!pendingChange_ || !approvalCall_) return;
    const ToolCall call = *approvalCall_;
    emit logMessage(tr("AI change declined: %1").arg(pendingChange_->summary()));
    pendingChange_.reset();
    approvalCall_.reset();
    emit approvalFinished(false);
    finishTool(call, {"The user declined this change. Don't retry it unless they ask."});
}

void Assistant::endTurn(const QString& noticeText) {
    pendingCalls_.clear();
    toolResults_ = QJsonArray();
    setBusy(false);
    if (!noticeText.isEmpty()) emit notice(noticeText);
}

void Assistant::rollBack() {
    // The API needs every tool call answered, so an unfinished turn is dropped as a whole.
    while (messages_.size() > checkpoint_) messages_.removeLast();
    pendingCalls_.clear();
    toolResults_ = QJsonArray();
    if (pendingChange_) {
        pendingChange_.reset();
        approvalCall_.reset();
        emit approvalFinished(false);
    }
    setBusy(false);
}

void Assistant::stop() {
    if (!busy_) return;
    retryTimer_->stop();
    if (transport_) transport_->abort();
    if (backgroundCall_) {
        toolbox_->cancelScan();
        backgroundCall_.reset();
        toolWatcher_->waitForFinished();
    }
    rollBack();
    emit notice(tr("Stopped. Changes that were already approved stay (use Undo to revert them)."));
}

void Assistant::newChat() {
    stop();
    messages_ = QJsonArray();
    checkpoint_ = 0;
    usage_ = {};
    emit usageChanged();
}

}  // namespace mmod::app::ai
