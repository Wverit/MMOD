#pragma once

#include <QJsonObject>
#include <QString>

namespace mmod::app {

class AddressListModel;

// .mmod project files: {"format": "mmod-project", "version": 1, "process": ..., "entries": [...]},
// plus other sections such as "structs" (the dissector's saved layouts). Shared by the window and
// the CLI service so both read and write the same format. `extras` carries the other sections
// through, so whoever saves keeps what it doesn't use itself.
bool readProjectFile(const QString& path, AddressListModel* model, QString* processName, QString* error,
                     QJsonObject* extras = nullptr);
bool writeProjectFile(const QString& path, const AddressListModel& model, const QString& processName, QString* error,
                      const QJsonObject& extras = {});

}  // namespace mmod::app
