#include "assistant_panel.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QTextBrowser>
#include <QTextDocumentFragment>
#include <QVBoxLayout>

#include "ai/credentials.hpp"

namespace mmod::app {
namespace {

QString escape(const QString& text) {
    return text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
}

const QStringList kModels{"claude-opus-5-5", "claude-sonnet-5-5", "claude-haiku-5-5"};
const QStringList kEfforts{"low", "medium", "high", "xhigh", "max"};

class SettingsDialog final : public QDialog {
public:
    explicit SettingsDialog(QWidget* parent) : QDialog(parent) {
        setWindowTitle(tr("Assistant settings"));
        auto* form = new QFormLayout(this);
        auto* intro = new QLabel(tr("The assistant uses Claude through your own Anthropic API key. Create one at "
                                    "platform.claude.com (Settings > API keys). It's stored in Windows Credential "
                                    "Manager on this PC, never in project files. Each message costs a little; the "
                                    "Assistant tab shows a running estimate."));
        intro->setWordWrap(true);
        form->addRow(intro);

        key_ = new QLineEdit;
        key_->setObjectName(QStringLiteral("aiKeyEdit"));
        key_->setEchoMode(QLineEdit::Password);
        const bool saved = !credentials::loadApiKey().isEmpty();
        key_->setPlaceholderText(saved ? tr("A key is saved (leave empty to keep it)") : tr("sk-ant-…"));
        auto* show = new QCheckBox(tr("Show"));
        connect(show, &QCheckBox::toggled, this, [this](bool on) {
            key_->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
        });
        auto* forget = new QPushButton(tr("Forget saved key"));
        forget->setEnabled(saved);
        connect(forget, &QPushButton::clicked, this, [this, forget] {
            credentials::deleteApiKey();
            forget->setEnabled(false);
            key_->setPlaceholderText(tr("sk-ant-…"));
        });
        auto* keyRow = new QHBoxLayout;
        keyRow->addWidget(key_, 1);
        keyRow->addWidget(show);
        keyRow->addWidget(forget);
        form->addRow(tr("API key:"), keyRow);

        QSettings settings;
        model_ = new QComboBox;
        model_->setEditable(true);
        model_->addItems(kModels);
        model_->setCurrentText(settings.value("ai/model", kModels.first()).toString());
        model_->setToolTip(tr("Opus is the most capable; Sonnet and Haiku are cheaper and faster."));
        form->addRow(tr("Model:"), model_);

        effort_ = new QComboBox;
        effort_->addItems(kEfforts);
        effort_->setCurrentText(settings.value("ai/effort", "high").toString());
        effort_->setToolTip(tr("How hard Claude thinks. Higher is more thorough but slower and costs more."));
        form->addRow(tr("Effort:"), effort_);

        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        form->addRow(buttons);
        resize(560, sizeHint().height());
    }

    void save() const {
        if (!key_->text().trimmed().isEmpty()) credentials::saveApiKey(key_->text());
        QSettings settings;
        settings.setValue("ai/model", model_->currentText().trimmed());
        settings.setValue("ai/effort", effort_->currentText());
    }

private:
    QLineEdit* key_;
    QComboBox* model_;
    QComboBox* effort_;
};

}  // namespace

AssistantPanel::AssistantPanel(QWidget* parent) : QWidget(parent) {
    assistant_ = std::make_unique<ai::Assistant>(&toolbox_);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);

    // ---- Top bar ----
    auto* top = new QHBoxLayout;
    statusLabel_ = new QLabel;
    statusLabel_->setObjectName(QStringLiteral("aiStatusLabel"));
    allowWrites_ = new QCheckBox(tr("Let the AI change values (asks you first)"));
    allowWrites_->setObjectName(QStringLiteral("aiAllowWrites"));
    allowWrites_->setChecked(QSettings().value("ai/allowWrites", true).toBool());
    undoButton_ = new QPushButton(tr("Undo AI change"));
    undoButton_->setObjectName(QStringLiteral("aiUndoButton"));
    undoButton_->setEnabled(false);
    newChatButton_ = new QPushButton(tr("New chat"));
    newChatButton_->setObjectName(QStringLiteral("aiNewChatButton"));
    auto* settingsButton = new QPushButton(tr("Settings…"));
    top->addWidget(statusLabel_, 1);
    top->addWidget(allowWrites_);
    top->addWidget(undoButton_);
    top->addWidget(newChatButton_);
    top->addWidget(settingsButton);
    layout->addLayout(top);

    // ---- Transcript ----
    transcript_ = new QTextBrowser(this);
    transcript_->setObjectName(QStringLiteral("aiTranscript"));
    transcript_->setOpenExternalLinks(false);
    transcript_->setPlaceholderText(
        tr("Ask about the game you're attached to, for example:\n\n"
           "  • Find my health and freeze it at max\n"
           "  • What survival stats does this game have?\n"
           "  • I have 250 gold. Find it so I can change it.\n\n"
           "The assistant reads the game through MMOD's tools. Anything that changes the game asks you first."));
    layout->addWidget(transcript_, 1);

    // ---- Approval bar ----
    approvalBar_ = new QFrame(this);
    approvalBar_->setObjectName(QStringLiteral("aiApprovalBar"));
    approvalBar_->setFrameShape(QFrame::StyledPanel);
    auto* approvalLayout = new QHBoxLayout(approvalBar_);
    approvalLabel_ = new QLabel;
    approvalLabel_->setObjectName(QStringLiteral("aiApprovalLabel"));
    approvalLabel_->setWordWrap(true);
    approveButton_ = new QPushButton(tr("Approve"));
    approveButton_->setObjectName(QStringLiteral("aiApproveButton"));
    denyButton_ = new QPushButton(tr("Decline"));
    denyButton_->setObjectName(QStringLiteral("aiDenyButton"));
    approvalLayout->addWidget(approvalLabel_, 1);
    approvalLayout->addWidget(approveButton_);
    approvalLayout->addWidget(denyButton_);
    approvalBar_->hide();
    layout->addWidget(approvalBar_);

    // ---- Input ----
    auto* inputRow = new QHBoxLayout;
    input_ = new QPlainTextEdit(this);
    input_->setObjectName(QStringLiteral("aiInput"));
    input_->setPlaceholderText(tr("Message the assistant (Enter to send, Shift+Enter for a new line)"));
    input_->setFixedHeight(72);
    input_->installEventFilter(this);
    auto* buttons = new QVBoxLayout;
    sendButton_ = new QPushButton(tr("Send"));
    sendButton_->setObjectName(QStringLiteral("aiSendButton"));
    stopButton_ = new QPushButton(tr("Stop"));
    stopButton_->setObjectName(QStringLiteral("aiStopButton"));
    buttons->addWidget(sendButton_);
    buttons->addWidget(stopButton_);
    inputRow->addWidget(input_, 1);
    inputRow->addLayout(buttons);
    layout->addLayout(inputRow);

    usageLabel_ = new QLabel;
    usageLabel_->setObjectName(QStringLiteral("aiUsageLabel"));
    usageLabel_->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(usageLabel_);

    // ---- Behaviour ----
    auto* a = assistant_.get();
    connect(sendButton_, &QPushButton::clicked, this, &AssistantPanel::sendInput);
    connect(stopButton_, &QPushButton::clicked, a, &ai::Assistant::stop);
    connect(newChatButton_, &QPushButton::clicked, this, [this] {
        assistant_->newChat();
        transcript_->clear();
    });
    connect(settingsButton, &QPushButton::clicked, this, &AssistantPanel::openSettings);
    connect(approveButton_, &QPushButton::clicked, a, &ai::Assistant::approve);
    connect(denyButton_, &QPushButton::clicked, a, &ai::Assistant::deny);
    connect(allowWrites_, &QCheckBox::toggled, this, [this](bool on) {
        toolbox_.setWritesAllowed(on);
        QSettings().setValue("ai/allowWrites", on);
        emit logMessage(on ? tr("AI may change values (with your approval).") : tr("AI changes to the game switched off."));
    });
    connect(undoButton_, &QPushButton::clicked, this, [this] {
        const QString what = toolbox_.undoLast();
        if (!what.isEmpty()) {
            appendHtml(QStringLiteral("<p style='color:gray'>%1</p>").arg(escape(tr("Undid the AI's change to %1.").arg(what))));
            emit logMessage(tr("Undid AI change to %1.").arg(what));
        }
        undoButton_->setEnabled(toolbox_.undoCount() > 0);
    });

    connect(a, &ai::Assistant::userMessage, this, [this](const QString& text) {
        appendHtml(QStringLiteral("<p><b>%1</b><br>%2</p>").arg(tr("You"), escape(text)));
    });
    connect(a, &ai::Assistant::assistantText, this, [this](const QString& text) {
        appendHtml(QStringLiteral("<p><b>%1</b></p>").arg(tr("Assistant")));
        appendMarkdown(text);
    });
    connect(a, &ai::Assistant::thinkingText, this, [this](const QString& text) {
        QString shortText = text.simplified();
        if (shortText.size() > 300) shortText = shortText.left(300) + QStringLiteral("…");
        appendHtml(QStringLiteral("<p style='color:gray'><i>%1</i></p>").arg(escape(shortText)));
    });
    connect(a, &ai::Assistant::toolStarted, this, [this](const QString& name, const QString& input) {
        QString shortInput = input;
        if (shortInput.size() > 160) shortInput = shortInput.left(160) + QStringLiteral("…");
        appendHtml(QStringLiteral("<p style='color:gray'>&#8250; %1 %2</p>").arg(escape(name), escape(shortInput)));
    });
    connect(a, &ai::Assistant::toolFinished, this, [this](const QString&, const QString& result, bool isError) {
        if (!isError) return;  // results go to Claude; only problems are worth showing
        appendHtml(QStringLiteral("<p style='color:gray'>&nbsp;&nbsp;%1</p>").arg(escape(result.left(300))));
    });
    connect(a, &ai::Assistant::approvalRequested, this, [this](const QString& summary, const QString& reason) {
        approvalLabel_->setText(QStringLiteral("<b>%1</b><br>%2").arg(escape(summary),
                                                                      escape(reason.isEmpty() ? QString() : tr("Why: %1").arg(reason))));
        approvalLabel_->setProperty("summary", summary);
        approvalBar_->show();
        approveButton_->setFocus();
    });
    connect(a, &ai::Assistant::approvalFinished, this, [this](bool approved) {
        appendHtml(QStringLiteral("<p style='color:gray'>&nbsp;&nbsp;%1</p>")
                       .arg(escape(approved ? tr("Approved: %1").arg(approvalLabel_->property("summary").toString())
                                            : tr("Declined: %1").arg(approvalLabel_->property("summary").toString()))));
        approvalBar_->hide();
    });
    connect(a, &ai::Assistant::notice, this, [this](const QString& text) {
        appendHtml(QStringLiteral("<p style='color:#d29922'>%1</p>").arg(escape(text)));
    });
    connect(a, &ai::Assistant::busyChanged, this, &AssistantPanel::updateControls);
    connect(a, &ai::Assistant::usageChanged, this, &AssistantPanel::updateUsage);
    connect(a, &ai::Assistant::undoAvailable, this, [this](int count) { undoButton_->setEnabled(count > 0); });
    connect(a, &ai::Assistant::logMessage, this, &AssistantPanel::logMessage);

    toolbox_.setWritesAllowed(allowWrites_->isChecked());
    applySettings();
    updateUsage();
}

AssistantPanel::~AssistantPanel() {
    assistant_->stop();
}

void AssistantPanel::setTransportOverride(ai::Transport* transport) {
    override_ = transport;
    applySettings();
}

void AssistantPanel::applySettings() {
    QSettings settings;
    assistant_->setModel(settings.value("ai/model", kModels.first()).toString());
    assistant_->setEffort(settings.value("ai/effort", "high").toString());
    if (override_) {
        assistant_->setTransport(override_);
        hasKey_ = true;
    } else {
        const QString key = credentials::loadApiKey();
        hasKey_ = !key.isEmpty();
        http_ = hasKey_ ? std::make_unique<ai::HttpTransport>(key) : nullptr;
        assistant_->setTransport(http_.get());
    }
    updateControls();
}

void AssistantPanel::openSettings() {
    SettingsDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted) return;
    dialog.save();
    applySettings();
    emit logMessage(tr("Assistant settings saved (model %1).").arg(assistant_->model()));
}

void AssistantPanel::sendInput() {
    const QString text = input_->toPlainText().trimmed();
    if (text.isEmpty() || assistant_->isBusy()) return;
    if (!hasKey_) {
        openSettings();
        if (!hasKey_) return;
    }
    input_->clear();
    assistant_->send(text);
}

bool AssistantPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == input_ && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !(key->modifiers() & Qt::ShiftModifier)) {
            sendInput();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AssistantPanel::updateControls() {
    const bool busy = assistant_->isBusy();
    sendButton_->setEnabled(!busy);
    stopButton_->setEnabled(busy);
    if (!hasKey_) {
        statusLabel_->setText(tr("No API key yet: open Settings to add one."));
    } else {
        statusLabel_->setText(busy ? tr("Working… (%1)").arg(assistant_->model())
                                   : tr("Ready (%1)").arg(assistant_->model()));
    }
}

void AssistantPanel::updateUsage() {
    const auto& u = assistant_->usage();
    const qint64 input = u.inputTokens + u.cacheReadTokens + u.cacheWriteTokens;
    if (input == 0 && u.outputTokens == 0) {
        usageLabel_->setText(tr("This chat: nothing sent yet."));
        return;
    }
    const auto k = [](qint64 n) { return n >= 1000 ? QString::number(n / 1000.0, 'f', 1) + "k" : QString::number(n); };
    QString text = tr("This chat: %1 tokens in (%2 from cache), %3 out").arg(k(input), k(u.cacheReadTokens), k(u.outputTokens));
    const double cost = u.estimatedCost(assistant_->model());
    if (cost >= 0) text += tr(", about $%1").arg(cost, 0, 'f', cost < 1 ? 3 : 2);
    usageLabel_->setText(text);
}

void AssistantPanel::appendHtml(const QString& html) {
    transcript_->append(html);
    transcript_->verticalScrollBar()->setValue(transcript_->verticalScrollBar()->maximum());
}

void AssistantPanel::appendMarkdown(const QString& markdown) {
    QTextCursor cursor(transcript_->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertBlock();
    cursor.insertFragment(QTextDocumentFragment::fromMarkdown(markdown));
    transcript_->verticalScrollBar()->setValue(transcript_->verticalScrollBar()->maximum());
}

}  // namespace mmod::app
