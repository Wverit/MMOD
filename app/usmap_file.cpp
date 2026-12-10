#include "usmap_file.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QSaveFile>

namespace mmod::app {

namespace {
QString tr(const char* text) { return QCoreApplication::translate("UsmapFile", text); }
}  // namespace

bool save_usmap(const mmod::unreal::Reader& reader, const QString& path, mmod::unreal::UsmapSummary* summary,
                QString* error) {
    const auto bytes = mmod::unreal::make_usmap(reader, summary);
    if (bytes.empty()) {
        if (error) *error = tr("MMOD couldn't read the game's classes.");
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size())) != static_cast<qint64>(bytes.size()) ||
        !file.commit()) {
        if (error) *error = tr("Couldn't write %1.").arg(QDir::toNativeSeparators(path));
        return false;
    }
    return true;
}

QString usmap_saved_text(const QString& path, const mmod::unreal::UsmapSummary& summary) {
    return tr("Saved %1: %2 classes and structs, %3 enums. Asset tools such as FModel read it to open this game's "
              "files (FModel takes it as its local mapping file, in its settings).")
        .arg(QDir::toNativeSeparators(path))
        .arg(summary.structs)
        .arg(summary.enums);
}

}  // namespace mmod::app
