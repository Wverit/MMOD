#include <QApplication>

#include <mmod/core/process.hpp>

#include "main_window.hpp"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("MMOD"));
    QApplication::setApplicationName(QStringLiteral("MMOD"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    const bool debug_privilege = mmod::enable_debug_privilege();

    mmod::app::MainWindow window;
    window.log(debug_privilege
                   ? QObject::tr("Running as administrator: can attach to most processes.")
                   : QObject::tr("Not running as administrator: some processes can't be opened."));
    window.show();
    return QApplication::exec();
}
