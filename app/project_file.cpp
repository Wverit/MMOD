#include "project_file.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSaveFile>

#include "address_list.hpp"

namespace mmod::app {

bool readProjectFile(const QString& path, AddressListModel* model, QString* processName, QString* error,
                     QJsonObject* extras) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QObject::tr("Can't open %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    const QJsonObject root = doc.object();
    const QString name = QFileInfo(path).fileName();
    if (doc.isNull() || root.value(QStringLiteral("format")).toString() != QLatin1String("mmod-project")) {
        *error = QObject::tr("%1 isn't an MMOD project file.").arg(name);
        return false;
    }
    if (root.value(QStringLiteral("version")).toInt() > 1) {
        *error = QObject::tr("%1 was saved by a newer version of MMOD.").arg(name);
        return false;
    }
    QString problem;
    if (!model->fromJson(root.value(QStringLiteral("entries")).toArray(), &problem)) {
        *error = QObject::tr("%1: %2").arg(name, problem);
        return false;
    }
    if (processName) *processName = root.value(QStringLiteral("process")).toString();
    if (extras) {
        *extras = root;
        for (const char* known : {"format", "version", "process", "entries"}) extras->remove(QLatin1String(known));
    }
    return true;
}

bool writeProjectFile(const QString& path, const AddressListModel& model, const QString& processName, QString* error,
                      const QJsonObject& extras) {
    QJsonObject root = extras;
    root[QStringLiteral("format")] = QStringLiteral("mmod-project");
    root[QStringLiteral("version")] = 1;
    root[QStringLiteral("process")] = processName;
    root[QStringLiteral("entries")] = model.toJson();

    QSaveFile file(path);  // writes to a temporary file, then replaces: no half-written projects
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0 ||
        !file.commit()) {
        *error = QObject::tr("Can't save %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
        return false;
    }
    return true;
}

}  // namespace mmod::app
