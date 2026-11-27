#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <mmod/core/mono.hpp>

namespace mmod::app {

// The names people gave obfuscated C# classes, fields and methods (Unity games), saved with the
// project ("names" section) and given to every connection to the game's C# code. Keys are
// MMOD's stand-ins, which never change (see mmod::mono::Client::set_renames):
//   "Ns_PJCZG692.Class_SDM0EEAA" -> "Ghost"
//   "Ns_PJCZG692.Class_SDM0EEAA.float_TV0A51PW" -> "speed"
// Shared by the window, agents and Lua.
class CSharpNames final : public QObject {
    Q_OBJECT
public:
    static CSharpNames& instance();

    // Renames `target` ("Class_X", "Class_X.float_Y", "Class_X:Method_Y", a path, or the name it
    // has now) in the game `client` is connected to. An empty name goes back to the stand-in.
    // Returns what happened, for people, or nullopt with *error.
    std::optional<QString> rename(mmod::mono::Client& client, const QString& target, const QString& name, QString* error);

    std::map<std::string, std::string> all() const;
    // Whether names in other alphabets count as obfuscated (mmod::mono::NameRules); off for a
    // game whose real names are in another language. Saved with the project.
    bool otherAlphabets() const;
    void setOtherAlphabets(bool on);
    int count() const;
    QJsonObject toJson() const;
    void fromJson(const QJsonObject& object);
    void clear();

signals:
    void changed();

private:
    mutable std::mutex lock_;
    std::map<std::string, std::string> names_;
    bool otherAlphabets_ = true;
};

}  // namespace mmod::app
