// GUI test: drives a real MMOD main window the way a person would, against MMOD-TestTarget.exe.
// Set MMOD_SCREENSHOT_DIR to save screenshots of each step.

#include <QAbstractItemModel>
#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QRegularExpression>
#include <QTableView>
#include <QtTest>

#include <cstdint>

#include <mmod/core/process.hpp>

#include "main_window.hpp"

class MainWindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void attachSearchReadWriteAndDetectExit();
    void cleanupTestCase();

private:
    void screenshot(QWidget* widget, const QString& name);

    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address healthAt_ = 0;
};

void MainWindowTest::initTestCase() {
    // Keep the test's saved window layout separate from the real app's.
    QCoreApplication::setOrganizationName(QStringLiteral("MMOD-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("MMOD-GuiTests"));

    target_.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY2(target_.waitForStarted(5000), "MMOD-TestTarget.exe did not start");
    pid_ = static_cast<std::uint32_t>(target_.processId());

    // The target prints e.g. "health  (int32)   100   at 0x000001F2A3B4C5D0".
    const QRegularExpression healthLine(QStringLiteral(R"(health\s+\(int32\)\s+(\d+)\s+at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !healthLine.match(output).hasMatch(); ++i) {
        target_.waitForReadyRead(100);
        output += QString::fromLocal8Bit(target_.readAllStandardOutput());
    }
    const auto match = healthLine.match(output);
    QVERIFY2(match.hasMatch(), qPrintable("Target output was:\n" + output));
    QCOMPARE(match.captured(1), QStringLiteral("100"));
    healthAt_ = static_cast<mmod::Address>(match.captured(2).toULongLong(nullptr, 16));
}

void MainWindowTest::attachSearchReadWriteAndDetectExit() {
    mmod::app::MainWindow window;
    window.resize(1280, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* modules = window.findChild<QTableView*>(QStringLiteral("moduleView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* detach = window.findChild<QAction*>(QStringLiteral("detachAction"));
    auto* name = window.findChild<QLabel*>(QStringLiteral("overviewName"));
    auto* memory = window.findChild<QLabel*>(QStringLiteral("overviewMemory"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("statusLabel"));
    auto* log = window.findChild<QPlainTextEdit*>(QStringLiteral("logView"));
    auto* hint = window.findChild<QLabel*>(QStringLiteral("overviewHint"));
    QVERIFY(search && processes && modules && attach && detach && name && memory && status && log &&
            hint);
    QVERIFY(hint->isVisible());

    // Before attaching: nothing selected, nothing to detach.
    QVERIFY(!attach->isEnabled());
    QVERIFY(!detach->isEnabled());
    QCOMPARE(window.windowTitle(), QStringLiteral("MMOD"));
    QVERIFY(processes->model()->rowCount() > 10);
    screenshot(&window, QStringLiteral("1-started"));

    // Search narrows the process list to the test target.
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        QVERIFY(processes->model()->index(r, 0).data().toString().contains(
            QStringLiteral("MMOD-TestTarget"), Qt::CaseInsensitive));
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) row = r;
    }
    QVERIFY2(row >= 0, "The test target is missing from the filtered process list");

    // Select it and attach.
    processes->selectRow(row);
    QVERIFY(attach->isEnabled());
    screenshot(&window, QStringLiteral("2-searched"));
    attach->trigger();

    QVERIFY(window.windowTitle().contains(QStringLiteral("MMOD-TestTarget.exe")));
    QVERIFY(window.windowTitle().contains(QString::number(pid_)));
    QVERIFY(detach->isEnabled());
    QCOMPARE(name->text(), QStringLiteral("MMOD-TestTarget.exe"));
    QVERIFY(memory->text().contains(QStringLiteral("committed")));
    QVERIFY(status->text().contains(QStringLiteral("Attached")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("Attached to MMOD-TestTarget.exe")));
    QVERIFY(!hint->isVisible());

    // The search box also filters modules; with it cleared, all modules show.
    search->clear();
    const int moduleCount = modules->model()->rowCount();
    QVERIFY(moduleCount > 2);
    QCOMPARE(modules->model()->index(0, 0).data().toString().isEmpty(), false);
    search->setText(QStringLiteral("kernel32"));
    QCOMPARE(modules->model()->rowCount(), 1);
    search->clear();
    QCOMPARE(modules->model()->rowCount(), moduleCount);

    // Modules are sorted A to Z by name.
    for (int r = 1; r < moduleCount; ++r) {
        const QString previous = modules->model()->index(r - 1, 0).data().toString();
        const QString current = modules->model()->index(r, 0).data().toString();
        QVERIFY2(previous.compare(current, Qt::CaseInsensitive) <= 0,
                 qPrintable(previous + " should come before " + current));
    }
    screenshot(&window, QStringLiteral("3-attached"));

    // Read and write the target's health from outside, through the core library.
    {
        auto p = mmod::Process::open(pid_);
        QCOMPARE(p.read<std::int32_t>(healthAt_).value_or(-1), 100);
        QVERIFY(p.write<std::int32_t>(healthAt_, 555));
        QCOMPARE(p.read<std::int32_t>(healthAt_).value_or(-1), 555);
    }

    // When the target exits, MMOD notices within about a second and detaches.
    target_.kill();
    QVERIFY(target_.waitForFinished(5000));
    QTRY_COMPARE_WITH_TIMEOUT(window.windowTitle(), QStringLiteral("MMOD"), 5000);
    QCOMPARE(name->text(), QStringLiteral("—"));
    QCOMPARE(modules->model()->rowCount(), 0);
    QVERIFY(!detach->isEnabled());
    QVERIFY(log->toPlainText().contains(QStringLiteral("has exited")));
    QVERIFY(hint->isVisible());
    screenshot(&window, QStringLiteral("4-target-exited"));
}

void MainWindowTest::cleanupTestCase() {
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

void MainWindowTest::screenshot(QWidget* widget, const QString& name) {
    const QString dir = qEnvironmentVariable("MMOD_SCREENSHOT_DIR");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    QTest::qWait(100);  // let pending paints finish
    QVERIFY(widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

QTEST_MAIN(MainWindowTest)
#include "test_main_window.moc"
