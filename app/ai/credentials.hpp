#pragma once

#include <QString>

// The Claude API key, kept in Windows Credential Manager (never in settings or project files).
namespace mmod::app::credentials {

QString loadApiKey();                    // empty if none is saved
bool saveApiKey(const QString& key);     // replaces any saved key
void deleteApiKey();

}  // namespace mmod::app::credentials
