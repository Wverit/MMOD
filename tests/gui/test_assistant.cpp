// Assistant tests with a scripted stand-in for the Claude API, against MMOD-TestTarget.exe and its
// fake Unreal player. No network, no API key, no cost.

#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDir>
#include <QTabWidget>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableView>
#include <QTextBrowser>
#include <QTimer>
#include <QtTest>

#include <functional>

#include <mmod/core/process.hpp>

#include "address_list.hpp"
#include "assistant_panel.hpp"
#include "main_window.hpp"

using namespace mmod::app;

namespace {

// Replies to each request with the next scripted step.
class ScriptedTransport final : public ai::Transport {
public:
    using Step = std::function<void(ScriptedTransport&, const QJsonObject& request)>;
    QList<QJsonObject> sent;
    QList<Step> script;
    int step = 0;

    void send(const QJsonObject& body) override {
        sent.append(body);
        QTimer::singleShot(10, this, [this, body] {
            if (step < script.size()) script[step++](*this, body);
        });
    }
    void reply(const QJsonObject& response) { emit replied(response); }
    void fail(int status, const QString& message, bool retryable) { emit failed(status, message, retryable, 1); }
};

QJsonObject usage() {
    return {{"input_tokens", 1200}, {"output_tokens", 150}, {"cache_read_input_tokens", 3000}, {"cache_creation_input_tokens", 0}};
}

QJsonObject toolUse(const QString& id, const QString& name, const QJsonObject& input, const QString& text = {}) {
    QJsonArray content;
    content.append(QJsonObject{{"type", "thinking"}, {"thinking", "Looking at the game."}, {"signature", "sig"}});
    if (!text.isEmpty()) content.append(QJsonObject{{"type", "text"}, {"text", text}});
    content.append(QJsonObject{{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", input}});
    return {{"id", "msg_" + id}, {"type", "message"}, {"role", "assistant"}, {"model", "claude-opus-5-5"},
            {"content", content}, {"stop_reason", "tool_use"}, {"usage", usage()}};
}

QJsonObject textReply(const QString& text) {
    return {{"id", "msg_text"}, {"type", "message"}, {"role", "assistant"}, {"model", "claude-opus-5-5"},
            {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}, {"stop_reason", "end_turn"},
            {"usage", usage()}};
}

// The tool_result for `id` in the last message of a request.
QString toolResult(const QJsonObject& request, const QString& id, bool* isError = nullptr) {
    const QJsonArray messages = request.value("messages").toArray();
    const QJsonArray content = messages.last().toObject().value("content").toArray();
    for (const auto& block : content) {
        const QJsonObject b = block.toObject();
        if (b.value("type").toString() == "tool_result" && b.value("tool_use_id").toString() == id) {
            if (isError) *isError = b.value("is_error").toBool();
            return b.value("content").toString();
        }
    }
    return QStringLiteral("<no tool_result %1>").arg(id);
}

}  // namespace

class AssistantTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void requestShapeAndFullToolLoop();
    void declineSwitchOffAndFreeze();
    void scanTools();
    void refusalErrorsRetryAndStop();
    void cleanupTestCase();

private:
    void send(const QString& text);
    void screenshot(const QString& name) {
        const QString dir = qEnvironmentVariable("MMOD_SCREENSHOT_DIR");
        if (dir.isEmpty()) return;
        window_->findChild<QTabWidget*>(QStringLiteral("mainTabs"))->setCurrentWidget(panel_);
        QTest::qWait(150);
        QDir().mkpath(dir);
        window_->grab().save(QDir(dir).filePath(name + ".png"));
    }

    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address unrealHealthAt_ = 0;
    std::unique_ptr<MainWindow> window_;
    AssistantPanel* panel_ = nullptr;
    ScriptedTransport* fake_ = nullptr;
};

void AssistantTest::initTestCase() {
    QCoreApplication::setOrganizationName(QStringLiteral("MMOD-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("MMOD-AiTests"));
    qputenv("MMOD_PIPE", QStringLiteral("mmod-aitest-%1").arg(QCoreApplication::applicationPid()).toUtf8());
    target_.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(target_.waitForStarted(5000));
    pid_ = static_cast<std::uint32_t>(target_.processId());
    const QRegularExpression line(QStringLiteral(R"(unreal health \(float\)\s+[\d.]+\s+at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !line.match(output).hasMatch(); ++i) {
        target_.waitForReadyRead(100);
        output += QString::fromLocal8Bit(target_.readAllStandardOutput());
    }
    const auto match = line.match(output);
    QVERIFY2(match.hasMatch(), qPrintable(output));
    unrealHealthAt_ = static_cast<mmod::Address>(match.captured(1).toULongLong(nullptr, 16));

    window_ = std::make_unique<MainWindow>();
    window_->show();
    QVERIFY(QTest::qWaitForWindowExposed(window_.get()));
    auto* search = window_->findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window_->findChild<QTableView*>(QStringLiteral("processView"));
    search->setText(QStringLiteral("MMOD-TestTarget"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) processes->selectRow(r);
    }
    window_->findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    auto* player = window_->findChild<QPushButton*>(QStringLiteral("unrealPlayerButton"));
    QTRY_VERIFY_WITH_TIMEOUT(player->isEnabled(), 20000);  // Unreal recognised; the AI gets the reader too

    panel_ = window_->findChild<AssistantPanel*>(QStringLiteral("assistantPanel"));
    QVERIFY(panel_);
}

void AssistantTest::init() {
    fake_ = new ScriptedTransport;
    panel_->setTransportOverride(fake_);
    panel_->findChild<QCheckBox*>(QStringLiteral("aiAllowWrites"))->setChecked(true);
    panel_->findChild<QPushButton*>(QStringLiteral("aiNewChatButton"))->click();
}

void AssistantTest::cleanup() {
    panel_->assistant()->stop();
    panel_->setTransportOverride(nullptr);
    delete fake_;
    fake_ = nullptr;
}

void AssistantTest::send(const QString& text) {
    auto* input = panel_->findChild<QPlainTextEdit*>(QStringLiteral("aiInput"));
    input->setPlainText(text);
    panel_->findChild<QPushButton*>(QStringLiteral("aiSendButton"))->click();
}

void AssistantTest::requestShapeAndFullToolLoop() {
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));
    auto* bar = panel_->findChild<QFrame*>(QStringLiteral("aiApprovalBar"));
    auto* barLabel = panel_->findChild<QLabel*>(QStringLiteral("aiApprovalLabel"));
    auto* approve = panel_->findChild<QPushButton*>(QStringLiteral("aiApproveButton"));
    auto* undo = panel_->findChild<QPushButton*>(QStringLiteral("aiUndoButton"));
    auto* transcript = panel_->findChild<QTextBrowser*>(QStringLiteral("aiTranscript"));
    auto* usageLabel = panel_->findChild<QLabel*>(QStringLiteral("aiUsageLabel"));

    QString contextResult, describeResult, writeResult;
    fake_->script = {
        [](ScriptedTransport& t, const QJsonObject&) { t.reply(toolUse("t1", "get_context", {}, "Let me look.")); },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            contextResult = toolResult(r, "t1");
            t.reply(toolUse("t2", "unreal_describe", {{"path", "player"}, {"filter", "health"}}));
        },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            describeResult = toolResult(r, "t2");
            t.reply(toolUse("t3", "write_value", {{"target", "player.Health"}, {"value", "999"}, {"reason", "You asked for more health."}}));
        },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            writeResult = toolResult(r, "t3");
            t.reply(textReply("Done! Your health is now **999**."));
        },
    };
    send(QStringLiteral("Set my health to 999"));

    // The change waits for approval.
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isHidden(), 5000);
    QVERIFY2(barLabel->text().contains("Change player.Health from 87.5 to 999"), qPrintable(barLabel->text()));
    QVERIFY(barLabel->text().contains("You asked for more health."));
    screenshot(QStringLiteral("ai-1-approval"));
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 87.5f);  // nothing changed yet
    approve->click();

    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 5000);
    QVERIFY(bar->isHidden());
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 999.0f);
    QVERIFY2(contextResult.contains("Unreal Engine 5 game") && contextResult.contains("BP_TestCharacter_C_0"),
             qPrintable(contextResult));
    QVERIFY2(describeResult.contains("Health: Float = 87.5"), qPrintable(describeResult));
    QVERIFY2(!describeResult.contains("Ammo"), "the filter should hide other fields");
    QVERIFY2(writeResult.contains("Approved and done"), qPrintable(writeResult));
    QVERIFY(transcript->toPlainText().contains("Done! Your health is now 999."));
    QVERIFY(transcript->toPlainText().contains("Set my health to 999"));
    QVERIFY(usageLabel->text().contains("$"));
    screenshot(QStringLiteral("ai-2-done"));

    // The first request: model, tools, thinking, caching, fallbacks, system prompt.
    QCOMPARE(fake_->sent.size(), 4);
    const QJsonObject first = fake_->sent[0];
    QCOMPARE(first.value("model").toString(), QStringLiteral("claude-opus-5-5"));
    QCOMPARE(first.value("tools").toArray().size(), ai::Toolbox::definitions().size());
    QCOMPARE(first.value("fallbacks").toString(), QStringLiteral("default"));
    QCOMPARE(first.value("thinking").toObject().value("type").toString(), QStringLiteral("adaptive"));
    QVERIFY(first.contains("cache_control"));
    QVERIFY(first.value("output_config").toObject().contains("effort"));
    QVERIFY(first.value("system").toArray()[0].toObject().value("text").toString().contains("MMOD"));
    QCOMPARE(first.value("messages").toArray().size(), 1);
    // Later requests echo the assistant turn (thinking included) and answer every tool call.
    const QJsonArray second = fake_->sent[1].value("messages").toArray();
    QCOMPARE(second.size(), 3);
    QCOMPARE(second[1].toObject().value("role").toString(), QStringLiteral("assistant"));
    QCOMPARE(second[1].toObject().value("content").toArray()[0].toObject().value("type").toString(), QStringLiteral("thinking"));
    QCOMPARE(second[2].toObject().value("role").toString(), QStringLiteral("user"));
    QCOMPARE(panel_->assistant()->messages().size(), 8);  // user, (assistant, results) x3, assistant

    // Undo puts the old value back.
    QVERIFY(undo->isEnabled());
    undo->click();
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 87.5f);
    QVERIFY(!undo->isEnabled());
}

void AssistantTest::declineSwitchOffAndFreeze() {
    auto process = mmod::Process::open(pid_);
    auto* bar = panel_->findChild<QFrame*>(QStringLiteral("aiApprovalBar"));
    auto* deny = panel_->findChild<QPushButton*>(QStringLiteral("aiDenyButton"));
    auto* approve = panel_->findChild<QPushButton*>(QStringLiteral("aiApproveButton"));
    auto* allow = panel_->findChild<QCheckBox*>(QStringLiteral("aiAllowWrites"));
    auto* undo = panel_->findChild<QPushButton*>(QStringLiteral("aiUndoButton"));
    auto* addresses = qobject_cast<AddressListModel*>(window_->findChild<QTableView*>(QStringLiteral("addressListView"))->model());
    const int rowsBefore = addresses->rowCount();
    const QJsonObject freezeAmmo{{"target", "player.Ammo"}, {"value", "99"}, {"description", "Ammo"}, {"reason", "Infinite ammo."}};

    // 1. Declined.
    QString declined;
    fake_->script = {
        [&](ScriptedTransport& t, const QJsonObject&) { t.reply(toolUse("f1", "freeze_value", freezeAmmo)); },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            declined = toolResult(r, "f1");
            t.reply(textReply("OK, I won't."));
        },
    };
    send(QStringLiteral("Give me infinite ammo"));
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isHidden(), 5000);
    deny->click();
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 5000);
    QVERIFY2(declined.contains("declined"), qPrintable(declined));
    QCOMPARE(addresses->rowCount(), rowsBefore);  // nothing added

    // 2. Changes switched off: refused without asking.
    allow->setChecked(false);
    QString refused;
    bool refusedIsError = false;
    fake_->step = 0;
    fake_->script = {
        [&](ScriptedTransport& t, const QJsonObject&) { t.reply(toolUse("f2", "write_value", {{"target", "player.Ammo"}, {"value", "5"}, {"reason", "x"}})); },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            refused = toolResult(r, "f2", &refusedIsError);
            t.reply(textReply("Changes are off."));
        },
    };
    send(QStringLiteral("Set ammo to 5"));
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 5000);
    QVERIFY(bar->isHidden());
    QVERIFY(refusedIsError);
    QVERIFY2(refused.contains("switched off"), qPrintable(refused));
    allow->setChecked(true);

    // 3. Approved freeze: added to the address list as a pointer, frozen at 99.
    fake_->step = 0;
    fake_->script = {
        [&](ScriptedTransport& t, const QJsonObject&) { t.reply(toolUse("f3", "freeze_value", freezeAmmo)); },
        [&](ScriptedTransport& t, const QJsonObject&) { t.reply(textReply("Ammo is frozen at 99.")); },
    };
    send(QStringLiteral("Give me infinite ammo"));
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isHidden(), 5000);
    approve->click();
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 5000);
    QCOMPARE(addresses->rowCount(), rowsBefore + 1);
    const auto& entry = addresses->entry(addresses->rowCount() - 1);
    QCOMPARE(entry.description, QStringLiteral("Ammo"));
    QVERIFY(entry.frozen);
    QVERIFY(entry.isPointer());
    const auto ammoAt = mmod::resolve(process, mmod::ModuleMap(process.modules()), entry.path());
    QVERIFY(ammoAt);
    QCOMPARE(process.read<std::int32_t>(*ammoAt).value_or(-1), 99);
    QVERIFY(process.write<std::int32_t>(*ammoAt, 1));  // "spend" ammo: the freeze restores it
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::int32_t>(*ammoAt).value_or(-1), 99, 2000);

    // Undo removes the frozen entry and restores the old value.
    undo->click();
    QCOMPARE(addresses->rowCount(), rowsBefore);
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::int32_t>(*ammoAt).value_or(-1), 30, 2000);
}

void AssistantTest::scanTools() {
    QString first, results, bad;
    fake_->script = {
        [&](ScriptedTransport& t, const QJsonObject&) {
            t.reply(toolUse("s1", "scan_first", {{"value_type", "int32"}, {"scan_type", "exact"}, {"value", "30"}}));
        },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            first = toolResult(r, "s1");
            t.reply(toolUse("s2", "scan_results", {{"max_results", 5}}));
        },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            results = toolResult(r, "s2");
            t.reply(toolUse("s3", "read_value", {{"target", "0x10"}}));  // address without a type
        },
        [&](ScriptedTransport& t, const QJsonObject& r) {
            bad = toolResult(r, "s3");
            t.reply(textReply("Found some."));
        },
    };
    send(QStringLiteral("Find 30 in memory"));
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 20000);
    QVERIFY2(QRegularExpression(R"(^\d+ matches)").match(first).hasMatch(), qPrintable(first));
    QVERIFY2(!first.startsWith("0 matches"), qPrintable(first));
    QVERIFY2(results.contains(" = 30"), qPrintable(results));
    QVERIFY2(bad.contains("Give a type"), qPrintable(bad));
}

void AssistantTest::refusalErrorsRetryAndStop() {
    auto* transcript = panel_->findChild<QTextBrowser*>(QStringLiteral("aiTranscript"));
    auto* bar = panel_->findChild<QFrame*>(QStringLiteral("aiApprovalBar"));
    auto* stop = panel_->findChild<QPushButton*>(QStringLiteral("aiStopButton"));

    // A refusal: the turn is dropped and the user is told.
    fake_->script = {[](ScriptedTransport& t, const QJsonObject&) {
        t.reply({{"content", QJsonArray()}, {"stop_reason", "refusal"}, {"stop_details", QJsonObject{{"category", "cyber"}}},
                 {"usage", usage()}});
    }};
    send(QStringLiteral("something"));
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 5000);
    QVERIFY(transcript->toPlainText().contains("declined this request (cyber)"));
    QCOMPARE(panel_->assistant()->messages().size(), 0);

    // A rejected key.
    fake_->step = 0;
    fake_->script = {[](ScriptedTransport& t, const QJsonObject&) { t.fail(401, "invalid x-api-key", false); }};
    send(QStringLiteral("hello"));
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 5000);
    QVERIFY(transcript->toPlainText().contains("API key was rejected"));
    QCOMPARE(panel_->assistant()->messages().size(), 0);

    // Overloaded once, then fine: retried automatically.
    fake_->step = 0;
    fake_->sent.clear();
    fake_->script = {
        [](ScriptedTransport& t, const QJsonObject&) { t.fail(529, "Overloaded", true); },
        [](ScriptedTransport& t, const QJsonObject&) { t.reply(textReply("Hi there.")); },
    };
    send(QStringLiteral("hello again"));
    QTRY_VERIFY_WITH_TIMEOUT(!panel_->assistant()->isBusy(), 10000);
    QCOMPARE(fake_->sent.size(), 2);
    QVERIFY(transcript->toPlainText().contains("Hi there."));
    QCOMPARE(panel_->assistant()->messages().size(), 2);

    // Stop while a change waits for approval: nothing is written, the turn is dropped.
    fake_->step = 0;
    fake_->script = {[](ScriptedTransport& t, const QJsonObject&) {
        t.reply(toolUse("x1", "write_value", {{"target", "player.Ammo"}, {"value", "1"}, {"reason", "test"}}));
    }};
    send(QStringLiteral("set ammo to 1"));
    QTRY_VERIFY_WITH_TIMEOUT(!bar->isHidden(), 5000);
    stop->click();
    QVERIFY(!panel_->assistant()->isBusy());
    QVERIFY(bar->isHidden());
    QCOMPARE(panel_->assistant()->messages().size(), 2);  // back to before "set ammo to 1"
    QVERIFY(transcript->toPlainText().contains("Stopped."));
}

void AssistantTest::cleanupTestCase() {
    window_.reset();
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

QTEST_MAIN(AssistantTest)
#include "test_assistant.moc"
