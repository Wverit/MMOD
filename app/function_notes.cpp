#include "function_notes.hpp"

#include <QJsonObject>

#include "mono_link.hpp"

namespace mmod::app {

FunctionNotes& FunctionNotes::instance() {
    static FunctionNotes* notes = new FunctionNotes;
    return *notes;
}

QString FunctionNotes::keyFor(const mmod::Process& process, const mmod::ModuleMap& modules, mmod::Address address) {
    if (const auto* m = modules.find(address)) {
        return keyForFile(QString::fromStdWString(m->name), static_cast<std::uint32_t>(address - m->base));
    }
    if (auto client = MonoLink::instance().client(process.pid())) {
        if (const auto m = client->method_at(address); m && m->code == address) {
            // The game's own name: it stays the same when an obfuscated method is renamed.
            return QStringLiteral("csharp:") + QString::fromStdString(m->raw_name);
        }
    }
    return QStringLiteral("0x") + QString::number(address, 16).toUpper();
}

QString FunctionNotes::keyForFile(const QString& fileName, std::uint32_t rva) {
    return QStringLiteral("%1+%2").arg(fileName, QString::number(rva, 16).toUpper());
}

int FunctionNotes::count() const {
    std::lock_guard guard(lock_);
    return static_cast<int>(notes_.size());
}

std::optional<FunctionNote> FunctionNotes::find(const QString& key) const {
    std::lock_guard guard(lock_);
    // Module names compare without regard to case (GAME.EXE and Game.exe are the same file).
    for (const auto& [k, v] : notes_) {
        if (k.compare(key, Qt::CaseInsensitive) == 0) return v;
    }
    return std::nullopt;
}

void FunctionNotes::set(const QString& key, const FunctionNote& note) {
    {
        std::lock_guard guard(lock_);
        for (auto it = notes_.begin(); it != notes_.end(); ++it) {
            if (it->first.compare(key, Qt::CaseInsensitive) == 0) {
                notes_.erase(it);
                break;
            }
        }
        if (!note.name.trimmed().isEmpty() || !note.note.trimmed().isEmpty()) {
            notes_[key] = {note.name.trimmed(), note.note.trimmed()};
        }
    }
    ++version_;
    emit changed();
}

QJsonArray FunctionNotes::toJson() const {
    std::lock_guard guard(lock_);
    QJsonArray array;
    for (const auto& [key, n] : notes_) {
        QJsonObject o{{QStringLiteral("function"), key}, {QStringLiteral("name"), n.name}};
        if (!n.note.isEmpty()) o[QStringLiteral("note")] = n.note;
        array.append(o);
    }
    return array;
}

void FunctionNotes::fromJson(const QJsonArray& array) {
    {
        std::lock_guard guard(lock_);
        notes_.clear();
        for (const auto& v : array) {
            const QJsonObject o = v.toObject();
            const QString key = o.value(QStringLiteral("function")).toString();
            if (key.isEmpty()) continue;
            notes_[key] = {o.value(QStringLiteral("name")).toString(), o.value(QStringLiteral("note")).toString()};
        }
    }
    ++version_;
    emit changed();
}

void FunctionNotes::clear() {
    {
        std::lock_guard guard(lock_);
        if (notes_.empty()) return;
        notes_.clear();
    }
    ++version_;
    emit changed();
}

}  // namespace mmod::app
