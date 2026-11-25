#pragma once

#include <QColor>
#include <QList>
#include <QPalette>
#include <QString>

namespace mmod::app {

struct ThemeInfo {
    QString id;    // stored in settings, e.g. "midnight"
    QString name;  // shown in View > Theme
};

// All themes, in menu order. The first is the default.
QList<ThemeInfo> themes();
QString defaultThemeId();

// Applies a theme to the whole application. Unknown ids fall back to the default.
void applyTheme(const QString& id);

// Colours that must stay readable on any theme.
QColor changedValueColor(const QPalette& palette);  // a value that changed since the last scan
QColor staticAddressColor(const QPalette& palette); // an address inside a module (Module.exe+offset)

}  // namespace mmod::app
