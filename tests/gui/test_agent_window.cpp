// Agents driving MMOD's window: real mmod-cli commands against a real MainWindow, checking that
// what they do shows up in the window (title, address list, Agent Activity panel).

#include <QAction>
#include <QCoreApplication>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProcess>
#include <QRegularExpression>
#include <QStatusBar>
#include <QTableView>
#include <QTableWidget>
#include <QPushButton>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QListWidget>
#include <QtTest>

#include <memory>

#include <mmod/core/process.hpp>

#include "address_list.hpp"
#include "hex_view.hpp"
#include "lua_runtime.hpp"
#include "main_window.hpp"
#include "scripts_panel.hpp"
#include "memory_panel.hpp"
#include "service/server.hpp"

using namespace mmod::app;

namespace {

struct Run {
    int exit = -1;
    QString out;
    QString err;
};

}  // namespace

class AgentWindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void windowTakesOverFromHiddenService();
    void agentCommandsShowInTheWindow();
    void tabsFollowAgents();
    void godotTabFollowsAgents();
    void accessCanBeSwitchedOff();
    void cleanupTestCase();

private:
    // Runs mmod-cli without blocking the window (it has to answer the command).
    Run cli(const QStringList& args) {
        QProcess p;
        p.start(QStringLiteral(MMOD_CLI_PATH), args);
        if (!p.waitForStarted(5000)) return {};
        QElapsedTimer waited;
        waited.start();
        while (p.state() != QProcess::NotRunning && waited.elapsed() < 60000) QTest::qWait(20);  // keeps the window serving
        return {p.exitCode(), QString::fromUtf8(p.readAllStandardOutput()).trimmed(),
                QString::fromUtf8(p.readAllStandardError()).trimmed()};
    }
    QTableWidget* activity() { return window_->findChild<QTableWidget*>(QStringLiteral("agentActivityTable")); }
    QString cell(int row, int column) { return activity()->item(row, column)->text(); }

    QString pipe_;
    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address unrealHealthAt_ = 0;
    std::unique_ptr<MainWindow> window_;
};

void AgentWindowTest::initTestCase() {
    QCoreApplication::setOrganizationName(QStringLiteral("MMOD-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("MMOD-AgentWindowTests"));
    pipe_ = QStringLiteral("mmod-agentwin-%1").arg(QCoreApplication::applicationPid());
    qputenv("MMOD_PIPE", pipe_.toUtf8());
    qputenv("MMOD_HEADLESS", "1");  // if anything starts a service here, keep it hidden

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
}

void AgentWindowTest::windowTakesOverFromHiddenService() {
    // A hidden service is running (an agent used mmod-cli before the window was open)...
    QVERIFY(QProcess::startDetached(QStringLiteral(MMOD_CLI_PATH), {"daemon"}));
    QTRY_COMPARE_WITH_TIMEOUT(cli({"ping"}).out, QStringLiteral("service"), 10000);

    // ...then the user opens MMOD: the window takes over, so agents' work becomes visible.
    window_ = std::make_unique<MainWindow>();
    window_->resize(1600, 950);
    window_->show();
    QVERIFY(QTest::qWaitForWindowExposed(window_.get()));
    QVERIFY(window_->agentAccess());
    // (Asked from another process: this one is the window, busy answering.)
    QCOMPARE(cli({"ping"}).out, QStringLiteral("window"));
    auto* status = window_->findChild<QLabel*>(QStringLiteral("agentStatusLabel"));
    QVERIFY2(status->text().contains("Took over"), qPrintable(status->text()));

    // `stop` doesn't close the window's service.
    const Run stop = cli({"stop"});
    QVERIFY(stop.out.contains("window is serving agents"));
    QCOMPARE(cli({"ping"}).out, QStringLiteral("window"));
}

void AgentWindowTest::agentCommandsShowInTheWindow() {
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));
    auto* addresses = qobject_cast<AddressListModel*>(window_->findChild<QTableView*>(QStringLiteral("addressListView"))->model());
    auto* dock = window_->findChild<QDockWidget*>(QStringLiteral("agentActivityDock"));
    QVERIFY(addresses && dock && activity());
    const int rowsBefore = activity()->rowCount();

    // attach: the window attaches (title, tabs) and waits for the Unreal check.
    Run r = cli({"attach", QString::number(pid_)});
    QVERIFY2(r.exit == 0 && r.out.contains("in MMOD's window") && r.out.contains("Unreal Engine 5"), qPrintable(r.out + r.err));
    QVERIFY(window_->windowTitle().contains("MMOD-TestTarget.exe"));
    QCOMPARE(activity()->rowCount(), rowsBefore + 1);
    QCOMPARE(cell(rowsBefore, 1), QStringLiteral("cli"));
    QCOMPARE(cell(rowsBefore, 2), QStringLiteral("attach"));
    QVERIFY(cell(rowsBefore, 4).contains("Attached to MMOD-TestTarget.exe"));
    QVERIFY(!dock->visibleRegion().isEmpty());  // brought forward
    QVERIFY(window_->findChild<QPlainTextEdit*>(QStringLiteral("logView"))->toPlainText().contains("Agent (cli): attach"));

    // describe: listed with its input.
    r = cli({"describe", "player", "filter=health"});
    QVERIFY2(r.exit == 0 && r.out.contains("Health: Float = 87.5"), qPrintable(r.out));
    QCOMPARE(cell(rowsBefore + 1, 2), QStringLiteral("unreal_describe"));
    QCOMPARE(cell(rowsBefore + 1, 3), QStringLiteral("player filter=health"));

    // freeze: appears in the window's address list, frozen, and stands out in the panel.
    r = cli({"freeze", "player.Ammo", "Ammo", "Infinite ammo", "value=77"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(addresses->rowCount(), 1);
    QCOMPARE(addresses->entry(0).description, QStringLiteral("Ammo"));
    QVERIFY(addresses->entry(0).frozen);
    QVERIFY(addresses->entry(0).isPointer());
    const int freezeRow = rowsBefore + 2;
    QCOMPARE(cell(freezeRow, 2), QStringLiteral("freeze_value"));
    QVERIFY(activity()->item(freezeRow, 2)->font().bold());
    const mmod::Address ammoAt = unrealHealthAt_ + 0x10;
    QVERIFY(process.write<std::int32_t>(ammoAt, 1));  // the window's address list holds the freeze
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::int32_t>(ammoAt).value_or(-1), 77, 2000);

    // write + undo, both visible.
    r = cli({"write", "player.Health", "250", "Testing"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 250.0f);
    QVERIFY(activity()->item(rowsBefore + 3, 2)->font().bold());
    QCOMPARE(cli({"undo"}).exit, 0);
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 87.5f);

    // Errors are listed too, in the warning colour (not bold).
    r = cli({"read", "player.Nope"});
    QCOMPARE(r.exit, 1);
    const int errorRow = activity()->rowCount() - 1;
    QVERIFY(cell(errorRow, 4).contains("No field 'Nope'"));
    QVERIFY(!activity()->item(errorRow, 2)->font().bold());

    // MCP commands are labelled as such.
    QProcess mcp;
    mcp.start(QStringLiteral(MMOD_CLI_PATH), {"mcp"});
    QVERIFY(mcp.waitForStarted(5000));
    mcp.write(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_context","arguments":{}}})" "\n");
    QTRY_VERIFY_WITH_TIMEOUT(mcp.canReadLine(), 30000);
    const QJsonObject reply = QJsonDocument::fromJson(mcp.readLine()).object();
    QVERIFY(reply.value("result").toObject().value("content").toArray()[0].toObject().value("text").toString().contains("Ammo"));
    QCOMPARE(cell(activity()->rowCount() - 1, 1), QStringLiteral("mcp"));
    mcp.closeWriteChannel();
    QTRY_VERIFY_WITH_TIMEOUT(mcp.state() == QProcess::NotRunning, 5000);

    if (const QString dir = qEnvironmentVariable("MMOD_SCREENSHOT_DIR"); !dir.isEmpty()) {
        QDir().mkpath(dir);
        QTest::qWait(300);
        window_->grab().save(QDir(dir).filePath("agent-activity.png"));
    }

    // The window's unsaved changes are protected from an agent's open_project.
    QTemporaryDir dir;
    r = cli({"open_project", dir.filePath("none.mmod")});
    QVERIFY2(r.exit == 1 && r.err.contains("unsaved changes"), qPrintable(r.err));
    r = cli({"save_project", dir.filePath("agent.mmod")});
    QVERIFY2(r.exit == 0 && QFile::exists(dir.filePath("agent.mmod")), qPrintable(r.out + r.err));
    QVERIFY(window_->windowTitle().contains("agent.mmod"));

    // detach: the window detaches.
    QCOMPARE(cli({"detach"}).exit, 0);
    QVERIFY(!window_->windowTitle().contains("MMOD-TestTarget.exe"));
}

// The Scanner, Unreal and Memory tabs show what an agent does; the Scanner tab shares its scanner.
void AgentWindowTest::tabsFollowAgents() {
    auto* tabs = window_->findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto* follow = window_->findChild<QAction*>(QStringLiteral("followAgentsAction"));
    auto* results = window_->findChild<QTableWidget*>(QStringLiteral("scanResultsTable"));
    auto* nextScan = window_->findChild<QPushButton*>(QStringLiteral("nextScanButton"));
    auto* tree = window_->findChild<QTreeWidget*>(QStringLiteral("unrealTree"));
    auto* hex = window_->findChild<HexView*>(QStringLiteral("memoryHexView"));
    QVERIFY(tabs && follow && results && nextScan && tree && hex);
    follow->setChecked(true);
    QVERIFY(cli({"attach", QString::number(pid_)}).exit == 0);
    tabs->setCurrentIndex(0);

    // An agent's scan lands in the Scanner tab, and the user can carry on from it.
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));
    Run r = cli({"scan_first", "float", "exact", "value=87.5"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("scanPanel"));
    bool found = false;
    for (int row = 0; row < results->rowCount(); ++row) {
        found = found || results->item(row, 0)->data(Qt::UserRole + 1).toULongLong() == unrealHealthAt_;
    }
    QVERIFY2(found, "the agent's scan results aren't in the Scanner tab");
    QVERIFY(nextScan->isEnabled());

    // unreal_describe shows the object in the Unreal tab.
    tabs->setCurrentIndex(0);
    r = cli({"describe", "player", "filter=health"});
    QVERIFY(r.exit == 0);
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("unrealPanel"));
    QCOMPARE(tree->topLevelItemCount(), 1);
    QVERIFY2(tree->topLevelItem(0)->text(0).contains(QStringLiteral("player")), qPrintable(tree->topLevelItem(0)->text(0)));

    // read_memory shows the memory in the Memory tab.
    r = cli({"read_memory", "player.Health", "length=16"});
    QVERIFY(r.exit == 0);
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("memoryPanel"));
    QCOMPARE(hex->selectedAddress(), unrealHealthAt_);

    // run_lua: the script shows in the Scripts tab, ticked while it runs; undo stops it.
    r = cli({"run_lua", "createTimer(50, function() end)\nprint('hi')", "Agent Lua", "Testing Lua from an agent"});
    QVERIFY2(r.exit == 0 && r.out.contains("hi"), qPrintable(r.out + r.err));
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("scriptsPanel"));
    auto* scriptsList = window_->findChild<QListWidget*>(QStringLiteral("scriptsList"));
    QVERIFY(scriptsList);
    auto agentScript = [&]() -> QListWidgetItem* {
        for (int i = 0; i < scriptsList->count(); ++i) {
            if (scriptsList->item(i)->text().startsWith(QStringLiteral("Agent Lua"))) return scriptsList->item(i);
        }
        return nullptr;
    };
    QVERIFY(agentScript() && agentScript()->text().contains(QStringLiteral("[Lua]")));
    QCOMPARE(agentScript()->checkState(), Qt::Checked);
    QCOMPARE(cli({"undo"}).exit, 0);
    QTRY_COMPARE(agentScript()->checkState(), Qt::Unchecked);

    // Listed even when tabs don't follow agents, and a name clash never replaces the user's script.
    follow->setChecked(false);
    auto* panel = window_->scriptsPanel();
    const QString mine = QStringLiteral("[ENABLE]\n[DISABLE]\n");
    panel->addScript(QStringLiteral("Clash"), mine);
    r = cli({"run_lua", "createTimer(50, function() end)", " clash ", "Testing a name clash"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    auto agents = [&]() -> std::optional<mmod::app::ScriptsPanel::Script> {
        for (const auto& s : panel->scripts()) {
            if (s.lua && s.runsAs() == QLatin1String("clash")) return s;
        }
        return std::nullopt;
    };
    QVERIFY(agents().has_value());
    QVERIFY(agents()->enabled);
    QVERIFY(agents()->name != QLatin1String("Clash"));
    for (const auto& s : panel->scripts()) {
        if (s.name == QLatin1String("Clash")) QVERIFY(!s.lua && s.text == mine);
    }
    // Unticking it in the tab stops the agent's script.
    QVERIFY(panel->setEnabled(agents()->name, false));
    QVERIFY(!panel->luaRuntime()->isRunning(QStringLiteral("clash")));
    follow->setChecked(true);

    // With following off, the tab stays put (scan results still arrive).
    follow->setChecked(false);
    tabs->setCurrentIndex(0);
    QVERIFY(cli({"describe", "world"}).exit == 0);
    QCOMPARE(tabs->currentIndex(), 0);
    follow->setChecked(true);
    QCOMPARE(cli({"detach"}).exit, 0);
}

// godot_describe and godot: reads show the node in the Godot tab.
void AgentWindowTest::godotTabFollowsAgents() {
    auto* tabs = window_->findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto* tree = window_->findChild<QTreeWidget*>(QStringLiteral("godotTree"));
    QVERIFY(tabs && tree);
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--godot")});
    QVERIFY(game.waitForStarted(5000));
    QTest::qWait(500);
    Run r = cli({"attach", QString::number(game.processId())});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    tabs->setCurrentIndex(0);
    r = cli({"godot_describe", "main/Player"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("godotPanel"));
    QCOMPARE(tree->topLevelItemCount(), 1);
    QVERIFY2(tree->topLevelItem(0)->text(0).contains(QStringLiteral("Player")), qPrintable(tree->topLevelItem(0)->text(0)));

    tabs->setCurrentIndex(0);
    r = cli({"read_value", "godot:main/Player.health"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("godotPanel"));
    QVERIFY(tree->currentItem());
    QCOMPARE(tree->currentItem()->text(0), QStringLiteral("health"));
    QCOMPARE(cli({"detach"}).exit, 0);
    game.kill();
    game.waitForFinished(5000);
}

void AgentWindowTest::accessCanBeSwitchedOff() {
    auto* toggle = window_->findChild<QAction*>(QStringLiteral("agentAccessAction"));
    QVERIFY(toggle && toggle->isChecked());
    toggle->setChecked(false);
    QVERIFY(!window_->agentAccess());
    QCOMPARE(cli({"ping"}).out, QStringLiteral("none"));
    QVERIFY(window_->findChild<QLabel*>(QStringLiteral("agentStatusLabel"))->text().contains("off"));
    toggle->setChecked(true);
    QVERIFY(window_->agentAccess());
    QCOMPARE(cli({"ping"}).out, QStringLiteral("window"));
}

void AgentWindowTest::cleanupTestCase() {
    window_.reset();
    QProcess::execute(QStringLiteral(MMOD_CLI_PATH), {"stop"});
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

QTEST_MAIN(AgentWindowTest)
#include "test_agent_window.moc"
