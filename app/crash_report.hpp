#pragma once

#include <QString>
#include <QStringList>

// When MMOD crashes, a crash report is written to %LOCALAPPDATA%\MMOD\Crashes: a small minidump
// (where each thread was, no game memory) and a text file (MMOD's version, what went wrong and
// where), for attaching to a bug report. Nothing is sent anywhere.
namespace mmod::app::crash_report {

// Catches crashes from now on (call once, early in main()).
void install();
// The folder the reports go to.
QString folder();
// Reports written since the last call (by an earlier run that crashed); remembers they were seen.
QStringList newReports();

}  // namespace mmod::app::crash_report
