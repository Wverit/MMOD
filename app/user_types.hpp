#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <optional>

#include <mmod/core/process.hpp>

namespace mmod::decompiler {
class Decompiler;
}

namespace mmod::app {

// Your types, written in C (structs, unions, enums, typedefs), and the signatures you gave
// functions ("void TakeDamage(Player *this, float amount)"), saved with the project ("types"
// section). The decompiler uses them: in the game and in files from disk. Signatures are keyed
// like FunctionNotes ("Game.exe+1A2B0"). Shared by the window, agents and Lua. Thread-safe.
class UserTypes final : public QObject {
    Q_OBJECT
public:
    static UserTypes& instance();

    QString text() const;
    // Replaces all the definitions (not checked: check() first).
    void setText(const QString& c);
    // Adds definitions, replacing ones of the same name (in place). The names given.
    QStringList merge(const QString& c);
    // What text() would be after merge(c), without changing anything.
    QString merged(const QString& c, QStringList* names = nullptr) const;
    // The names defined ("struct Player", "enum State", ...).
    QStringList names() const;

    std::optional<QString> signature(const QString& key) const;
    // An empty prototype removes it.
    void setSignature(const QString& key, const QString& prototype);
    std::map<QString, QString> signatures() const;

    bool empty() const;
    // Goes up with every change.
    int version() const { return version_; }

    QJsonObject toJson() const;
    void fromJson(const QJsonObject& o);
    void clear();

    // Whether `c` (with the definitions it needs from `context`) reads as C the decompiler
    // understands: empty if so, else what's wrong. Takes a moment (it loads the decompiler).
    static QString check(const QString& c, const QString& context = {}, bool x86 = false);
    // Whether `prototype` reads as a C function declaration with these types. Empty if so.
    static QString checkSignature(const QString& prototype, const QString& types, bool x86 = false);
    // Gives a decompiler the types, then the signatures `resolve` finds the functions of (key ->
    // where the function starts, or nullopt if it isn't in that code). What went wrong, if anything.
    QStringList applyTo(mmod::decompiler::Decompiler& decompiler,
                        const std::function<std::optional<mmod::Address>(const QString& key)>& resolve) const;

signals:
    void changed();

private:
    mutable std::mutex lock_;
    QString text_;
    std::map<QString, QString> signatures_;
    std::atomic<int> version_{0};
    void bump();
};

// The C declarations in `c` (each up to its ';'), with the name each defines.
struct CDeclaration {
    QString name;  // "struct Player", "enum State", "typedef Health" ... (empty: none found)
    QString text;
};
std::vector<CDeclaration> splitDeclarations(const QString& c);

// "// Not all your types applied: ..." lines to put above decompiled code (empty if none).
QString typeProblemsComment(const QStringList& problems);

}  // namespace mmod::app
