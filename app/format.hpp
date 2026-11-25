#pragma once

#include <QLatin1Char>
#include <QString>

namespace mmod::app {

// "0x00007FF6528A0000"
inline QString formatAddress(quint64 value) {
    return QStringLiteral("0x") +
           QStringLiteral("%1").arg(value, 16, 16, QLatin1Char('0')).toUpper();
}

// "Game.exe+0x1A2B0"
inline QString formatModuleOffset(const QString& module, quint64 offset) {
    return module + QStringLiteral("+0x") + QString::number(offset, 16).toUpper();
}

// "812 KB", "4.0 MB", "1.25 GB"
inline QString formatSize(quint64 bytes) {
    constexpr double kib = 1024.0;
    if (bytes >= (1ull << 30)) return QString::number(bytes / (kib * kib * kib), 'f', 2) + " GB";
    if (bytes >= (1ull << 20)) return QString::number(bytes / (kib * kib), 'f', 1) + " MB";
    if (bytes >= (1ull << 10)) return QString::number(bytes / kib, 'f', 0) + " KB";
    return QString::number(bytes) + " B";
}

}  // namespace mmod::app
