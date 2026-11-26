#include <QApplication>
#include <QIcon>
#include <QSettings>

#include <mmod/core/process.hpp>

#include "getting_started.hpp"
#include "main_window.hpp"
#include "theme.hpp"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("MMOD"));
    QApplication::setApplicationName(QStringLiteral("MMOD"));
    QApplication::setApplicationVersion(QStringLiteral(MMOD_VERSION));
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/mmod-icon.png")));
    mmod::app::applyTheme(QSettings().value("ui/theme", mmod::app::defaultThemeId()).toString());

    const bool debug_privilege = mmod::enable_debug_privilege();

    mmod::app::MainWindow window;
    window.log(debug_privilege
                   ? QObject::tr("Running as administrator: can attach to most processes.")
                   : QObject::tr("Not running as administrator: some processes can't be opened."));
    window.show();
    if (mmod::app::GettingStartedDialog::showAtStartup()) window.showGettingStarted();

    // A project passed on the command line (e.g. double-clicking a .mmod file).
    const QStringList args = QApplication::arguments();
    if (args.size() > 1) window.openProject(args.at(1));

    return QApplication::exec();
}
