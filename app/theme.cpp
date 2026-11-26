#include "theme.hpp"

#include <QApplication>
#include <QGuiApplication>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>

namespace mmod::app {
namespace {

struct Colors {
    QColor window, base, alternate, text, dim, button, accent, onAccent, disabled;
};

QPalette makePalette(const Colors& c) {
    QPalette p;
    p.setColor(QPalette::Window, c.window);
    p.setColor(QPalette::WindowText, c.text);
    p.setColor(QPalette::Base, c.base);
    p.setColor(QPalette::AlternateBase, c.alternate);
    p.setColor(QPalette::Text, c.text);
    p.setColor(QPalette::Button, c.button);
    p.setColor(QPalette::ButtonText, c.text);
    p.setColor(QPalette::ToolTipBase, c.base);
    p.setColor(QPalette::ToolTipText, c.text);
    p.setColor(QPalette::PlaceholderText, c.dim);
    p.setColor(QPalette::Highlight, c.accent);
    p.setColor(QPalette::HighlightedText, c.onAccent);
    p.setColor(QPalette::Link, c.accent);
    p.setColor(QPalette::BrightText, QColor(0xe5, 0x53, 0x4b));
    const bool dark = c.window.lightness() < 128;
    p.setColor(QPalette::Light, dark ? c.button.lighter(140) : QColor(Qt::white));
    p.setColor(QPalette::Midlight, dark ? c.button.lighter(120) : c.button.lighter(105));
    p.setColor(QPalette::Mid, dark ? c.button.darker(120) : c.button.darker(115));
    p.setColor(QPalette::Dark, dark ? c.window.darker(150) : c.button.darker(140));
    p.setColor(QPalette::Shadow, dark ? QColor(0, 0, 0) : c.button.darker(200));
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
        p.setColor(QPalette::Disabled, role, c.disabled);
    }
    p.setColor(QPalette::Disabled, QPalette::Highlight, c.button.darker(dark ? 100 : 110));
    return p;
}

const Colors kFusionDark{QColor("#2b2b2b"), QColor("#1e1e1e"), QColor("#262626"), QColor("#e6e6e6"),
                         QColor("#8a8a8a"), QColor("#353535"), QColor("#3d8ee6"), QColor("#ffffff"),
                         QColor("#6e6e6e")};
const Colors kFusionLight{QColor("#f3f3f3"), QColor("#ffffff"), QColor("#f7f7f7"), QColor("#1f1f1f"),
                          QColor("#8a8a8a"), QColor("#e9e9e9"), QColor("#2f6fde"), QColor("#ffffff"),
                          QColor("#a0a0a0")};
const Colors kMidnight{QColor("#0f1420"), QColor("#141a29"), QColor("#18203a"), QColor("#d7dce8"),
                       QColor("#6b7590"), QColor("#1b2336"), QColor("#2dd4bf"), QColor("#0b1020"),
                       QColor("#4f5870")};
const Colors kEmber{QColor("#16120f"), QColor("#1d1814"), QColor("#231d18"), QColor("#ece3da"),
                    QColor("#857767"), QColor("#2a221c"), QColor("#f59e0b"), QColor("#1a1206"),
                    QColor("#5e554b")};

// The rounded, flat look used by Midnight and Ember. %1 = accent, %2 = window, %3 = base,
// %4 = border, %5 = muted text, %6 = selection background, %7 = text on accent.
// %6 is the accent, faded over the background, so text on it stays the normal text colour (the
// "text on accent" colour is dark in these themes and would vanish there).
QString modernStyleSheet(const Colors& c) {
    const QColor border = c.button.lighter(135);
    QColor selection = c.accent;
    selection.setAlpha(70);
    return QStringLiteral(R"(
        QMainWindow::separator { background: %2; width: 5px; height: 5px; }
        QDockWidget::title { background: %2; padding: 6px 8px; color: %5; }
        QToolBar { background: %2; border: none; spacing: 6px; padding: 4px 6px; }
        QToolBar QToolButton { padding: 5px 10px; border-radius: 6px; }
        QToolBar QToolButton:hover { background: %3; }
        QMenuBar { background: %2; }
        QMenuBar::item { padding: 5px 10px; border-radius: 4px; }
        QMenuBar::item:selected { background: %3; }
        QMenu { background: %3; border: 1px solid %4; padding: 4px; }
        QMenu::item { padding: 5px 24px 5px 14px; border-radius: 4px; }
        QMenu::item:selected { background: %6; color: palette(text); }
        QPushButton { background: %3; border: 1px solid %4; border-radius: 6px; padding: 6px 14px; }
        QPushButton:hover { border-color: %1; }
        QPushButton:pressed { background: %1; color: %7; }
        QPushButton:disabled { color: %5; border-color: %3; }
        QLineEdit, QComboBox, QPlainTextEdit { background: %3; border: 1px solid %4; border-radius: 6px; padding: 4px 8px; }
        QLineEdit:focus, QComboBox:focus { border-color: %1; }
        QLineEdit:disabled, QComboBox:disabled { color: %5; }
        QComboBox::drop-down { border: none; width: 22px; }
        QComboBox QAbstractItemView { background: %3; border: 1px solid %4; selection-background-color: %6;
                                      selection-color: palette(text); }
        QComboBox QAbstractItemView::item:hover, QComboBox QAbstractItemView::item:selected { background: %6; color: palette(text); }
        QTableView { background: %3; border: 1px solid %4; border-radius: 6px; gridline-color: %2;
                     selection-background-color: %6; selection-color: palette(text); }
        QHeaderView::section { background: %2; color: %5; border: none; border-bottom: 1px solid %4; padding: 6px; }
        QTabBar::tab { background: transparent; color: %5; padding: 6px 14px; border: none; border-bottom: 2px solid transparent; }
        QTabBar::tab:selected { color: palette(text); border-bottom: 2px solid %1; }
        QTabBar::tab:hover { color: palette(text); }
        QGroupBox { border: 1px solid %4; border-radius: 6px; margin-top: 14px; padding: 10px 6px 6px 6px; }
        QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; color: %5; }
        QProgressBar { background: %3; border: 1px solid %4; border-radius: 4px; max-height: 10px; }
        QProgressBar::chunk { background: %1; border-radius: 4px; }
        QStatusBar { background: %2; color: %5; }
        QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
        QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
        QScrollBar::handle { background: %4; border-radius: 4px; min-height: 24px; min-width: 24px; }
        QScrollBar::handle:hover { background: %5; }
        QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
        QScrollBar::add-page, QScrollBar::sub-page { background: none; }
        QToolTip { background: %3; color: palette(text); border: 1px solid %4; padding: 4px; }
        QCheckBox { spacing: 8px; }
        QCheckBox::indicator, QTableView::indicator { width: 14px; height: 14px; border: 1px solid %5;
                                                      border-radius: 4px; background: %3; }
        QCheckBox::indicator:hover, QTableView::indicator:hover { border-color: %1; }
        QCheckBox::indicator:checked, QTableView::indicator:checked { background: %1; border-color: %1; }
        QCheckBox::indicator:disabled { border-color: %4; }
        QCheckBox::indicator:checked:disabled { background: %4; border-color: %4; }
    )")
        .arg(c.accent.name(), c.window.name(), c.base.name(), border.name(), c.dim.name(),
             selection.name(QColor::HexArgb), c.onAccent.name());
}

const QPalette& originalPalette() {
    static const QPalette palette = QApplication::palette();  // captured before any theme
    return palette;
}

}  // namespace

QList<ThemeInfo> themes() {
    return {
        {QStringLiteral("windows11"), QObject::tr("Windows 11 (follows system)")},
        {QStringLiteral("fusion-dark"), QObject::tr("Fusion Dark")},
        {QStringLiteral("fusion-light"), QObject::tr("Fusion Light")},
        {QStringLiteral("midnight"), QObject::tr("Midnight")},
        {QStringLiteral("ember"), QObject::tr("Ember")},
    };
}

QString defaultThemeId() {
    return QStringLiteral("windows11");
}

void applyTheme(const QString& id) {
    originalPalette();  // make sure the system palette is captured first
    auto* app = qApp;
    auto* hints = QGuiApplication::styleHints();
    app->setStyleSheet(QString());

    const Colors* colors = nullptr;
    bool modern = false;
    if (id == QLatin1String("fusion-dark")) {
        colors = &kFusionDark;
    } else if (id == QLatin1String("fusion-light")) {
        colors = &kFusionLight;
    } else if (id == QLatin1String("midnight")) {
        colors = &kMidnight;
        modern = true;
    } else if (id == QLatin1String("ember")) {
        colors = &kEmber;
        modern = true;
    }

    if (!colors) {  // Windows 11, following the system's light/dark setting
        hints->unsetColorScheme();
        app->setStyle(QStyleFactory::create(QStringLiteral("windows11")));
        app->setPalette(originalPalette());
        return;
    }

    // The colour scheme hint also makes the window title bar dark or light to match.
    hints->setColorScheme(colors->window.lightness() < 128 ? Qt::ColorScheme::Dark
                                                           : Qt::ColorScheme::Light);
    app->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    app->setPalette(makePalette(*colors));
    if (modern) app->setStyleSheet(modernStyleSheet(*colors));
}

QColor changedValueColor(const QPalette& palette) {
    return palette.base().color().lightness() < 128 ? QColor("#f06a63") : QColor("#c62828");
}

QColor staticAddressColor(const QPalette& palette) {
    return palette.base().color().lightness() < 128 ? QColor("#4cc95e") : QColor("#1a7f37");
}

}  // namespace mmod::app
