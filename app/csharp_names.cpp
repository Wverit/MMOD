#include "csharp_names.hpp"

namespace mmod::app {

CSharpNames& CSharpNames::instance() {
    static CSharpNames* names = new CSharpNames;
    return *names;
}

std::optional<QString> CSharpNames::rename(mmod::mono::Client& client, const QString& target, const QString& name,
                                           QString* error) {
    std::string why;
    const auto t = client.rename_target(target.trimmed().toStdString(), &why);
    if (!t) {
        if (error) *error = QString::fromStdString(why);
        return std::nullopt;
    }
    const std::string wanted = name.trimmed().toStdString();
    if (!client.check_new_name(*t, wanted, &why)) {
        if (error) *error = QString::fromStdString(why);
        return std::nullopt;
    }
    {
        std::lock_guard guard(lock_);
        if (wanted.empty() || wanted == t->stand_in) {
            names_.erase(t->key);
        } else {
            names_[t->key] = wanted;
        }
    }
    client.set_renames(all());
    emit changed();  // MonoLink gives the names to its connections too
    const QString kind = t->kind == mmod::mono::NameKind::Class    ? QStringLiteral("class")
                         : t->kind == mmod::mono::NameKind::Field ? QStringLiteral("field")
                                                                  : QStringLiteral("method");
    if (wanted.empty() || wanted == t->stand_in) {
        return QStringLiteral("The %1 %2 is called %3 again (its stand-in).")
            .arg(kind, QString::fromStdString(t->current), QString::fromStdString(t->stand_in));
    }
    return QStringLiteral("Renamed the %1 %2 to %3. It's saved with the project; the stand-in %4 still works too.")
        .arg(kind, QString::fromStdString(t->current), name.trimmed(), QString::fromStdString(t->stand_in));
}

std::map<std::string, std::string> CSharpNames::all() const {
    std::lock_guard guard(lock_);
    return names_;
}

bool CSharpNames::otherAlphabets() const {
    std::lock_guard guard(lock_);
    return otherAlphabets_;
}

void CSharpNames::setOtherAlphabets(bool on) {
    {
        std::lock_guard guard(lock_);
        if (otherAlphabets_ == on) return;
        otherAlphabets_ = on;
    }
    emit changed();
}

int CSharpNames::count() const {
    std::lock_guard guard(lock_);
    return static_cast<int>(names_.size()) + (otherAlphabets_ ? 0 : 1);
}

// {"Ns_X.Class_Y": "Ghost", ...}, and "*otherAlphabets": false when switched off (no key or
// stand-in starts with '*').
QJsonObject CSharpNames::toJson() const {
    std::lock_guard guard(lock_);
    QJsonObject object;
    for (const auto& [key, name] : names_) object[QString::fromStdString(key)] = QString::fromStdString(name);
    if (!otherAlphabets_) object[QStringLiteral("*otherAlphabets")] = false;
    return object;
}

void CSharpNames::fromJson(const QJsonObject& object) {
    {
        std::lock_guard guard(lock_);
        names_.clear();
        otherAlphabets_ = object.value(QStringLiteral("*otherAlphabets")).toBool(true);
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (it.key().startsWith('*')) continue;
            const QString name = it.value().toString().trimmed();
            if (!name.isEmpty()) names_[it.key().toStdString()] = name.toStdString();
        }
    }
    emit changed();
}

void CSharpNames::clear() {
    {
        std::lock_guard guard(lock_);
        if (names_.empty() && otherAlphabets_) return;
        names_.clear();
        otherAlphabets_ = true;
    }
    emit changed();
}

}  // namespace mmod::app
