// GUI test: the Memory tab (hex view + code) and the "what writes to this address" window, against
// MMOD-TestTarget.exe, whose hunger value is drained 50 times a second by one instruction.
// Set MMOD_SCREENSHOT_DIR to save screenshots.

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QtTest>

#include <cstdint>
#include <cstring>

#include <mmod/core/process.hpp>

#include "access_watch_dialog.hpp"
#include "hex_view.hpp"
#include "main_window.hpp"
#include "memory_panel.hpp"

class MemoryPanelTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void browseWatchAndDisable();
    void liveGame();
    void cleanupTestCase();

private:
    void screenshot(QWidget* widget, const QString& name);

    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address unrealHealthAt_ = 0;
    mmod::Address hungerAt_ = 0;
    mmod::Address hungerCode_ = 0;
};

namespace {

bool anyRowContains(QTableWidget* table, int column, const QString& text) {
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, column) && table->item(r, column)->text().contains(text)) return true;
    }
    return false;
}

}  // namespace

void MemoryPanelTest::initTestCase() {
    QCoreApplication::setOrganizationName(QStringLiteral("MMOD-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("MMOD-MemoryTests"));
    qputenv("MMOD_PIPE", QStringLiteral("mmod-memtest-%1").arg(QCoreApplication::applicationPid()).toUtf8());

    target_.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(target_.waitForStarted(5000));
    pid_ = static_cast<std::uint32_t>(target_.processId());
    const QRegularExpression hungerLine(
        QStringLiteral(R"(hunger\s+\(int32\)\s+-?\d+\s+at 0x([0-9A-Fa-f]+).*code at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !hungerLine.match(output).hasMatch(); ++i) {
        target_.waitForReadyRead(100);
        output += QString::fromLocal8Bit(target_.readAllStandardOutput());
    }
    const auto hunger = hungerLine.match(output);
    QVERIFY2(hunger.hasMatch(), qPrintable(output));
    hungerAt_ = static_cast<mmod::Address>(hunger.captured(1).toULongLong(nullptr, 16));
    hungerCode_ = static_cast<mmod::Address>(hunger.captured(2).toULongLong(nullptr, 16));
    const auto unreal =
        QRegularExpression(QStringLiteral(R"(unreal health \(float\)\s+[\d.]+\s+at 0x([0-9A-Fa-f]+))")).match(output);
    QVERIFY2(unreal.hasMatch(), qPrintable(output));
    unrealHealthAt_ = static_cast<mmod::Address>(unreal.captured(1).toULongLong(nullptr, 16));
}

void MemoryPanelTest::browseWatchAndDisable() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* memory = window.findChild<mmod::app::MemoryPanel*>(QStringLiteral("memoryPanel"));
    auto* hex = window.findChild<mmod::app::HexView*>(QStringLiteral("memoryHexView"));
    auto* addressEdit = window.findChild<QLineEdit*>(QStringLiteral("memoryAddressEdit"));
    auto* region = window.findChild<QLabel*>(QStringLiteral("memoryRegionLabel"));
    auto* code = window.findChild<QTableWidget*>(QStringLiteral("memoryCodeTable"));
    auto* go = window.findChild<QPushButton*>(QStringLiteral("memoryGoButton"));
    QVERIFY(tabs && search && processes && attach && memory && hex && addressEdit && region && code && go);
    QCOMPARE(tabs->tabText(3), QStringLiteral("Memory"));

    // ---- Attach ----
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) row = r;
    }
    QVERIFY(row >= 0);
    processes->selectRow(row);
    attach->trigger();
    QVERIFY(window.windowTitle().contains(QStringLiteral("MMOD-TestTarget.exe")));

    // The Memory tab starts at the game's own module.
    QVERIFY2(addressEdit->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+")), qPrintable(addressEdit->text()));
    QVERIFY(code->rowCount() > 50);

    // ---- Browse memory at the hunger value: the hex view shows its bytes ----
    auto process = mmod::Process::open(pid_);
    window.showMemory(hungerAt_);
    QCOMPARE(tabs->currentWidget(), memory);
    QCOMPARE(hex->selectedAddress(), hungerAt_);
    QVERIFY2(region->text().contains(QStringLiteral("read/write")), qPrintable(region->text()));
    {
        const QByteArray bytes = hex->visibleBytes();
        const qsizetype at = static_cast<qsizetype>(hungerAt_ - hex->topAddress());
        QVERIFY(at >= 0 && at + 4 <= bytes.size());
        std::int32_t shown = 0;
        std::memcpy(&shown, bytes.constData() + at, 4);
        const std::int32_t now = process.read<std::int32_t>(hungerAt_).value_or(0);
        QVERIFY2(shown >= now && shown - now < 1000, qPrintable(QStringLiteral("%1 vs %2").arg(shown).arg(now)));
    }
    screenshot(&window, QStringLiteral("memory-1-hex"));

    // ---- The address box takes Unreal paths (once the target is recognised as an Unreal game) ----
    QTRY_VERIFY_WITH_TIMEOUT(memory->goTo(QStringLiteral("player.Health")), 10000);
    QCOMPARE(hex->selectedAddress(), unrealHealthAt_);
    // ...and Module.exe+offset text, typed in.
    addressEdit->setText(QStringLiteral("MMOD-TestTarget.exe+0"));
    go->click();
    QVERIFY(hex->topAddress() <= hex->selectedAddress());
    QVERIFY(region->text().contains(QStringLiteral("part of MMOD-TestTarget.exe")));

    // ---- The code that drains hunger ----
    memory->showCode(hungerCode_);
    QVERIFY(code->item(0, 0)->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+0x")));
    QVERIFY2(anyRowContains(code, 2, QStringLiteral("dword ptr [rcx]")), "the drain instruction is missing");
    screenshot(&window, QStringLiteral("memory-2-code"));

    auto drains = [&] {
        const auto a = process.read<std::int32_t>(hungerAt_).value_or(0);
        QTest::qWait(250);
        return process.read<std::int32_t>(hungerAt_).value_or(0) < a;
    };

    // ---- What writes to hunger: exactly one instruction, with registers ----
    QVERIFY(drains());
    auto* dialog = window.startAccessWatch(hungerAt_, 4, mmod::WatchKind::Writes);
    QVERIFY(dialog);
    QVERIFY2(dialog->started(), qPrintable(dialog->startError()));
    auto* hits = dialog->findChild<QTableWidget*>(QStringLiteral("accessWatchTable"));
    auto* registers = dialog->findChild<QPlainTextEdit*>(QStringLiteral("accessWatchRegisters"));
    auto* stop = dialog->findChild<QPushButton*>(QStringLiteral("accessWatchStopButton"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("accessWatchStatus"));
    QVERIFY(hits && registers && stop && status);
    QTRY_VERIFY_WITH_TIMEOUT(hits->rowCount() == 1 && hits->item(0, 0)->text().toInt() >= 10, 5000);
    QVERIFY(hits->item(0, 1)->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+0x")));
    QVERIFY(hits->item(0, 2)->text().contains(QStringLiteral("dword ptr [rcx]")));
    QVERIFY(registers->toPlainText().contains(QStringLiteral("RCX = ")));
    screenshot(dialog, QStringLiteral("memory-3-what-writes"));
    const auto writer = dialog->hits().front().instruction;
    stop->click();
    QVERIFY(status->text().startsWith(QStringLiteral("Stopped")));
    QVERIFY(drains());  // the game kept running after the watch

    // ---- Disable the instruction: hunger stops draining; restore: it drains again ----
    QString error;
    QVERIFY2(memory->disableInstruction(writer, &error), qPrintable(error));
    QVERIFY(!drains());
    memory->showCode(writer);
    QVERIFY(code->item(0, 2)->text().contains(QStringLiteral("disabled by MMOD")));
    QVERIFY(code->item(0, 2)->text().contains(QStringLiteral("nop")));
    screenshot(&window, QStringLiteral("memory-4-disabled"));
    QVERIFY(memory->restoreInstruction(writer));
    QVERIFY(drains());
    QVERIFY(!code->item(0, 2)->text().contains(QStringLiteral("disabled by MMOD")));

    // Closing the window stops a watch cleanly too.
    dialog = window.startAccessWatch(hungerAt_, 4, mmod::WatchKind::Accesses);
    QVERIFY(dialog && dialog->started());
    QTest::qWait(300);
    dialog->close();
    QVERIFY(drains());
}

// Optional: the same flow on a real Unreal game. Set MMOD_LIVE_GAME to its process name (e.g.
// MISERY-Win64-Shipping) and MMOD_LIVE_VALUE to an Unreal path that the game keeps changing.
void MemoryPanelTest::liveGame() {
    const QString game = qEnvironmentVariable("MMOD_LIVE_GAME");
    if (game.isEmpty()) QSKIP("Set MMOD_LIVE_GAME to a running Unreal game's process name");
    const QString value = qEnvironmentVariable("MMOD_LIVE_VALUE", QStringLiteral("player.PlayerInventory.CurrentHunger"));

    mmod::app::MainWindow window;
    window.resize(1600, 950);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* memory = window.findChild<mmod::app::MemoryPanel*>(QStringLiteral("memoryPanel"));
    auto* hex = window.findChild<mmod::app::HexView*>(QStringLiteral("memoryHexView"));
    auto* region = window.findChild<QLabel*>(QStringLiteral("memoryRegionLabel"));
    auto* code = window.findChild<QTableWidget*>(QStringLiteral("memoryCodeTable"));
    search->setText(game);
    QVERIFY2(processes->model()->rowCount() >= 1, "game not running");
    processes->selectRow(0);
    attach->trigger();
    const auto pid = processes->model()->index(0, 1).data().toUInt();

    // The address box takes the Unreal path once the game is recognised.
    QTRY_VERIFY_WITH_TIMEOUT(memory->goTo(value), 60000);
    const mmod::Address at = hex->selectedAddress();
    qInfo().noquote() << value << "at" << QString::number(at, 16) << "|" << region->text();
    QVERIFY(region->text().contains(QStringLiteral("read/write")));
    QVERIFY(code->rowCount() > 0);
    window.showMemory(at);
    screenshot(&window, QStringLiteral("live-1-memory"));

    // What writes to it: wait for the game to change it.
    auto* dialog = window.startAccessWatch(at, 8, mmod::WatchKind::Writes);
    QVERIFY(dialog);
    QVERIFY2(dialog->started(), qPrintable(dialog->startError()));
    auto* hits = dialog->findChild<QTableWidget*>(QStringLiteral("accessWatchTable"));
    auto* registers = dialog->findChild<QPlainTextEdit*>(QStringLiteral("accessWatchRegisters"));
    QTRY_VERIFY_WITH_TIMEOUT(hits->rowCount() >= 1, 20000);
    QTest::qWait(500);
    for (const auto& hit : dialog->hits()) {
        qInfo().noquote() << "writer" << QString::number(hit.instruction, 16) << hit.count << QString::fromStdString(hit.text)
                          << "callers" << hit.callers.size();
    }
    qInfo().noquote() << registers->toPlainText();
    QVERIFY(registers->toPlainText().contains(QStringLiteral("Called from")));
    screenshot(dialog, QStringLiteral("live-2-what-writes"));
    const auto writer = dialog->hits().front().instruction;
    dialog->close();

    // A writer in shared runtime code can't be disabled (Blueprint games write through memcpy).
    // Game code is never patched by this test.
    auto process = mmod::Process::open(pid);
    const mmod::ModuleMap modules(process.modules());
    const auto* writerModule = modules.find(writer);
    if (writerModule && mmod::is_shared_system_module(*writerModule)) {
        QString error;
        QVERIFY(!memory->disableInstruction(writer, &error));
        qInfo().noquote() << "disable refused:" << error;
        QVERIFY(error.contains(QStringLiteral("shared code")));
    }
    memory->showCode(writer);
    screenshot(&window, QStringLiteral("live-3-writer-code"));

    // The game is still running.
    QVERIFY(process.is_running());
}

void MemoryPanelTest::cleanupTestCase() {
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

void MemoryPanelTest::screenshot(QWidget* widget, const QString& name) {
    const QString dir = qEnvironmentVariable("MMOD_SCREENSHOT_DIR");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    QTest::qWait(300);
    QVERIFY(widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

QTEST_MAIN(MemoryPanelTest)
#include "test_memory_panel.moc"
