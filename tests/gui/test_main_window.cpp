// GUI test: drives a real MMOD main window the way a person would, against MMOD-TestTarget.exe.
// Set MMOD_SCREENSHOT_DIR to save screenshots of each step.

#include <QAbstractItemModel>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableView>
#include <QTableWidget>
#include <QtTest>

#include <cstdint>

#include <mmod/core/process.hpp>
#include <mmod/core/scanner.hpp>

#include "main_window.hpp"

class MainWindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void attachScanAndDetectExit();
    void cleanupTestCase();

private:
    void screenshot(QWidget* widget, const QString& name);

    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address healthAt_ = 0;
};

namespace {

// Row of `address` in the scan results table, or -1.
int resultRow(QTableWidget* table, mmod::Address address) {
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, 0)->data(Qt::UserRole + 1).toULongLong() == address) return r;
    }
    return -1;
}

void selectScanType(QComboBox* combo, mmod::ScanType type) {
    const int index = combo->findData(static_cast<int>(type));
    QVERIFY2(index >= 0, "scan type not offered");
    combo->setCurrentIndex(index);
}

}  // namespace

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

void MainWindowTest::attachScanAndDetectExit() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* hideSystem = window.findChild<QCheckBox*>(QStringLiteral("hideSystemCheck"));
    auto* modules = window.findChild<QTableView*>(QStringLiteral("moduleView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* detach = window.findChild<QAction*>(QStringLiteral("detachAction"));
    auto* name = window.findChild<QLabel*>(QStringLiteral("overviewName"));
    auto* memory = window.findChild<QLabel*>(QStringLiteral("overviewMemory"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("statusLabel"));
    auto* log = window.findChild<QPlainTextEdit*>(QStringLiteral("logView"));
    auto* hint = window.findChild<QLabel*>(QStringLiteral("attachHint"));
    auto* valueEdit = window.findChild<QLineEdit*>(QStringLiteral("scanValueEdit"));
    auto* scanType = window.findChild<QComboBox*>(QStringLiteral("scanTypeCombo"));
    auto* valueType = window.findChild<QComboBox*>(QStringLiteral("valueTypeCombo"));
    auto* firstScan = window.findChild<QPushButton*>(QStringLiteral("firstScanButton"));
    auto* nextScan = window.findChild<QPushButton*>(QStringLiteral("nextScanButton"));
    auto* results = window.findChild<QTableWidget*>(QStringLiteral("scanResultsTable"));
    auto* count = window.findChild<QLabel*>(QStringLiteral("scanCountLabel"));
    auto* stats = window.findChild<QLabel*>(QStringLiteral("scanStatsLabel"));
    QVERIFY(search && processes && hideSystem && modules && attach && detach && name && memory &&
            status && log && hint && valueEdit && scanType && valueType && firstScan && nextScan &&
            results && count && stats);

    // ---- Before attaching ----
    QVERIFY(hint->isVisible());
    QVERIFY(!attach->isEnabled());
    QVERIFY(!detach->isEnabled());
    QVERIFY(!firstScan->isEnabled());
    QCOMPARE(window.windowTitle(), QStringLiteral("MMOD"));

    // Hiding Windows components and services shortens the list, but keeps the test target.
    QVERIFY(hideSystem->isChecked());
    const int shown = processes->model()->rowCount();
    hideSystem->setChecked(false);
    const int all = processes->model()->rowCount();
    QVERIFY2(all > shown, qPrintable(QStringLiteral("%1 shown vs %2 total").arg(shown).arg(all)));
    hideSystem->setChecked(true);
    screenshot(&window, QStringLiteral("1-started"));

    // ---- Search and attach ----
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        QVERIFY(processes->model()->index(r, 0).data().toString().contains(
            QStringLiteral("MMOD-TestTarget"), Qt::CaseInsensitive));
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) row = r;
    }
    QVERIFY2(row >= 0, "The test target is missing from the filtered process list");
    processes->selectRow(row);
    QVERIFY(attach->isEnabled());
    attach->trigger();

    QVERIFY(window.windowTitle().contains(QStringLiteral("MMOD-TestTarget.exe")));
    QVERIFY(window.windowTitle().contains(QString::number(pid_)));
    QVERIFY(detach->isEnabled());
    QVERIFY(!hint->isVisible());
    QCOMPARE(name->text(), QStringLiteral("MMOD-TestTarget.exe"));
    QVERIFY(memory->text().contains(QStringLiteral("committed")));
    QVERIFY(status->text().contains(QStringLiteral("Attached")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("Attached to MMOD-TestTarget.exe")));

    // The search box also filters modules, which are sorted A to Z.
    search->clear();
    const int moduleCount = modules->model()->rowCount();
    QVERIFY(moduleCount > 2);
    for (int r = 1; r < moduleCount; ++r) {
        const QString previous = modules->model()->index(r - 1, 0).data().toString();
        const QString current = modules->model()->index(r, 0).data().toString();
        QVERIFY2(previous.compare(current, Qt::CaseInsensitive) <= 0,
                 qPrintable(previous + " should come before " + current));
    }
    search->setText(QStringLiteral("kernel32"));
    QCOMPARE(modules->model()->rowCount(), 1);
    search->clear();

    // ---- Scan for health = 100 ----
    QVERIFY(firstScan->isEnabled());
    QVERIFY(!nextScan->isEnabled());
    QCOMPARE(valueType->currentText(), QStringLiteral("4 Bytes"));
    valueEdit->setText(QStringLiteral("100"));
    selectScanType(scanType, mmod::ScanType::Exact);
    firstScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);  // enabled once the scan is done
    QVERIFY2(resultRow(results, healthAt_) >= 0, qPrintable(stats->text()));
    QVERIFY(count->text().startsWith(QStringLiteral("Found:")));
    QCOMPARE(firstScan->text(), QStringLiteral("New Scan"));
    QVERIFY(!valueType->isEnabled());  // fixed for the scan session
    const int firstCount = results->rowCount();
    screenshot(&window, QStringLiteral("2-first-scan"));

    // The game "takes damage": 100 -> 93. Decreased value keeps health.
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<std::int32_t>(healthAt_, 93));
    selectScanType(scanType, mmod::ScanType::Decreased);
    QVERIFY(!valueEdit->isEnabled());  // no value needed
    nextScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);
    QVERIFY(resultRow(results, healthAt_) >= 0);
    QVERIFY(results->rowCount() <= firstCount);

    // Exact 93 narrows it further.
    selectScanType(scanType, mmod::ScanType::Exact);
    valueEdit->setText(QStringLiteral("93"));
    nextScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);
    row = resultRow(results, healthAt_);
    QVERIFY(row >= 0);
    QCOMPARE(results->item(row, 1)->text(), QStringLiteral("93"));

    // Live values: change it in the game and the Value column follows; Previous stays.
    QVERIFY(process.write<std::int32_t>(healthAt_, 50));
    QTRY_COMPARE_WITH_TIMEOUT(results->item(row, 1)->text(), QStringLiteral("50"), 3000);
    QCOMPARE(results->item(row, 2)->text(), QStringLiteral("93"));
    screenshot(&window, QStringLiteral("3-narrowed"));

    // Bad input shows a message instead of scanning.
    valueEdit->setText(QStringLiteral("lots"));
    nextScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);
    QVERIFY(stats->text().contains(QStringLiteral("not a whole number")));
    QVERIFY(resultRow(results, healthAt_) >= 0);  // results kept

    // New Scan clears the results and unlocks the value type.
    firstScan->click();
    QCOMPARE(results->rowCount(), 0);
    QCOMPARE(firstScan->text(), QStringLiteral("First Scan"));
    QVERIFY(valueType->isEnabled());

    // ---- When the target exits, MMOD notices within about a second ----
    target_.kill();
    QVERIFY(target_.waitForFinished(5000));
    QTRY_COMPARE_WITH_TIMEOUT(window.windowTitle(), QStringLiteral("MMOD"), 5000);
    QCOMPARE(name->text(), QStringLiteral("—"));
    QCOMPARE(modules->model()->rowCount(), 0);
    QVERIFY(!detach->isEnabled());
    QVERIFY(!firstScan->isEnabled());
    QVERIFY(hint->isVisible());
    QVERIFY(log->toPlainText().contains(QStringLiteral("has exited")));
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
    QTest::qWait(150);  // let pending paints finish
    QVERIFY(widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

QTEST_MAIN(MainWindowTest)
#include "test_main_window.moc"
