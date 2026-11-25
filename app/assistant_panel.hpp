#pragma once

#include <QWidget>

#include <memory>

#include "ai/assistant.hpp"
#include "ai/toolbox.hpp"

class QCheckBox;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;

namespace mmod::app {

// The Assistant tab: chat with Claude, which uses MMOD's tools on the attached game.
class AssistantPanel final : public QWidget {
    Q_OBJECT

public:
    explicit AssistantPanel(QWidget* parent = nullptr);
    ~AssistantPanel() override;

    ai::Assistant* assistant() const { return assistant_.get(); }
    ai::Toolbox* toolbox() { return &toolbox_; }

    // Uses `transport` instead of the real API (tests). Pass nullptr to go back to the API key.
    void setTransportOverride(ai::Transport* transport);
    void openSettings();

signals:
    void logMessage(const QString& message);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applySettings();
    void sendInput();
    void updateControls();
    void updateUsage();
    void appendHtml(const QString& html);
    void appendMarkdown(const QString& markdown);

    ai::Toolbox toolbox_;
    std::unique_ptr<ai::Assistant> assistant_;
    std::unique_ptr<ai::HttpTransport> http_;
    ai::Transport* override_ = nullptr;
    bool hasKey_ = false;

    QLabel* statusLabel_ = nullptr;
    QCheckBox* allowWrites_ = nullptr;
    QPushButton* undoButton_ = nullptr;
    QPushButton* newChatButton_ = nullptr;
    QTextBrowser* transcript_ = nullptr;
    QFrame* approvalBar_ = nullptr;
    QLabel* approvalLabel_ = nullptr;
    QPushButton* approveButton_ = nullptr;
    QPushButton* denyButton_ = nullptr;
    QPlainTextEdit* input_ = nullptr;
    QPushButton* sendButton_ = nullptr;
    QPushButton* stopButton_ = nullptr;
    QLabel* usageLabel_ = nullptr;
};

}  // namespace mmod::app
