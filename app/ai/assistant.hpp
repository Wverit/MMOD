#pragma once

#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QString>

#include <optional>

#include "toolbox.hpp"
#include "transport.hpp"

class QTimer;

namespace mmod::app::ai {

struct Usage {
    qint64 inputTokens = 0;
    qint64 outputTokens = 0;
    qint64 cacheReadTokens = 0;
    qint64 cacheWriteTokens = 0;
    // Estimated cost in US dollars for known models; negative when unknown.
    double estimatedCost(const QString& model) const;
};

// The conversation with Claude and the tool loop: send the user's message, run the tools Claude
// asks for (asking the user before any change to the game), send the results back, repeat until
// Claude answers.
class Assistant final : public QObject {
    Q_OBJECT

public:
    explicit Assistant(Toolbox* toolbox, QObject* parent = nullptr);
    ~Assistant() override;

    static QString systemPrompt();
    static constexpr int kMaxToolRounds = 40;  // per user message

    void setTransport(Transport* transport);  // not owned
    void setModel(const QString& model) { model_ = model; }
    void setEffort(const QString& effort) { effort_ = effort; }
    QString model() const { return model_; }

    void send(const QString& text);
    void approve();
    void deny();
    // Abandons the current turn (changes already made stay; use undo).
    void stop();
    void newChat();

    bool isBusy() const { return busy_; }
    bool isWaitingForApproval() const { return pendingChange_.has_value(); }
    const Usage& usage() const { return usage_; }
    const QJsonArray& messages() const { return messages_; }

signals:
    void userMessage(const QString& text);
    void assistantText(const QString& markdown);
    void thinkingText(const QString& text);
    void toolStarted(const QString& name, const QString& input);
    void toolFinished(const QString& name, const QString& result, bool isError);
    void approvalRequested(const QString& summary, const QString& reason);
    void approvalFinished(bool approved);
    void busyChanged(bool busy);
    void usageChanged();
    void notice(const QString& text);  // stopped, refused, cut off, errors
    void logMessage(const QString& text);
    void undoAvailable(int count);

private:
    void requestNext();
    void onReplied(const QJsonObject& response);
    void onFailed(int status, const QString& message, bool retryable, int retryAfter);
    void runNextTool();
    void finishTool(const ToolCall& call, const ToolResult& result);
    void endTurn(const QString& noticeText = {});
    void rollBack();
    void setBusy(bool busy);
    QJsonObject requestBody() const;

    Toolbox* toolbox_;
    QPointer<Transport> transport_;
    QString model_ = QStringLiteral("claude-opus-5-5");
    QString effort_ = QStringLiteral("high");
    QJsonArray messages_;
    int checkpoint_ = 0;  // messages_ size before the current user message
    bool busy_ = false;
    int rounds_ = 0;
    int attempts_ = 0;
    QQueue<ToolCall> pendingCalls_;
    QJsonArray toolResults_;
    std::optional<ToolCall> approvalCall_;
    std::optional<Change> pendingChange_;
    QFutureWatcher<ToolResult>* toolWatcher_ = nullptr;
    std::optional<ToolCall> backgroundCall_;
    QTimer* retryTimer_ = nullptr;
    Usage usage_;
};

}  // namespace mmod::app::ai
