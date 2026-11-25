#pragma once

#include <QString>

namespace mmod::app {

class AddressListModel;

// .mmod project files: {"format": "mmod-project", "version": 1, "process": ..., "entries": [...]}.
// Shared by the window and the CLI service so both read and write the same format.
bool readProjectFile(const QString& path, AddressListModel* model, QString* processName, QString* error);
bool writeProjectFile(const QString& path, const AddressListModel& model, const QString& processName, QString* error);

}  // namespace mmod::app
