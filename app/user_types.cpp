#include "user_types.hpp"

#include <QJsonArray>
#include <QRegularExpression>

#include <mmod/decompiler/decompiler.hpp>

namespace mmod::app {
namespace {

QString declarationName(const QString& text) {
    QString t = text;
    t.remove(QRegularExpression(QStringLiteral(R"(//[^\n]*)")));
    t.remove(QRegularExpression(QStringLiteral(R"(/\*[\s\S]*?\*/)")));
    static const QRegularExpression typedefName(QStringLiteral(R"(^\s*typedef\b[\s\S]*?\b([A-Za-z_]\w*)\s*(\[[^\]]*\]\s*)*;\s*$)"));
    if (const auto m = typedefName.match(t); m.hasMatch()) return QStringLiteral("typedef ") + m.captured(1);
    static const QRegularExpression tagged(QStringLiteral(R"(^\s*(struct|union|enum)\s+([A-Za-z_]\w*))"));
    if (const auto m = tagged.match(t); m.hasMatch()) return m.captured(1) + ' ' + m.captured(2);
    return {};
}

std::unique_ptr<mmod::decompiler::Decompiler> scratchDecompiler(bool x86, QString* error) {
    mmod::decompiler::CodeSource none;
    none.read = [](mmod::Address, void*, std::size_t) -> std::size_t { return 0; };
    none.name = [](mmod::Address) { return std::string(); };
    std::string why;
    auto d = mmod::decompiler::Decompiler::create(none, mmod::decompiler::default_language_dir(), &why, x86);
    if (!d && error) *error = QString::fromStdString(why);
    return d;
}

}  // namespace

std::vector<CDeclaration> splitDeclarations(const QString& c) {
    std::vector<CDeclaration> out;
    QString current;
    int depth = 0;
    bool lineComment = false;
    bool blockComment = false;
    auto finish = [&] {
        if (current.trimmed().isEmpty()) {
            current.clear();
            return;
        }
        out.push_back({declarationName(current), current.trimmed()});
        current.clear();
    };
    for (int i = 0; i < c.size(); ++i) {
        const QChar ch = c[i];
        current += ch;
        if (lineComment) {
            if (ch == '\n') lineComment = false;
            continue;
        }
        if (blockComment) {
            if (ch == '/' && i > 0 && c[i - 1] == '*') blockComment = false;
            continue;
        }
        if (ch == '/' && i + 1 < c.size() && c[i + 1] == '/') {
            lineComment = true;
            continue;
        }
        if (ch == '/' && i + 1 < c.size() && c[i + 1] == '*') {
            blockComment = true;
            continue;
        }
        if (ch == '{') ++depth;
        if (ch == '}') --depth;
        if (ch == ';' && depth <= 0) {
            // A comment after it on the same line belongs to it.
            int j = i + 1;
            while (j < c.size() && (c[j] == ' ' || c[j] == '\t')) ++j;
            if (j + 1 < c.size() && c[j] == '/' && c[j + 1] == '/') {
                while (j < c.size() && c[j] != '\n') ++j;
                current += c.mid(i + 1, j - i - 1);
                i = j - 1;
            }
            finish();
            depth = 0;
        }
    }
    finish();
    return out;
}

QString typeProblemsComment(const QStringList& problems) {
    QString out;
    for (const QString& p : problems) out += QStringLiteral("// Not applied (your types): ") + QString(p).replace(QChar(10), QChar(32)) + QChar(10);
    return out;
}

UserTypes& UserTypes::instance() {
    static UserTypes types;
    return types;
}

void UserTypes::bump() {
    ++version_;
    emit changed();
}

QString UserTypes::text() const {
    std::lock_guard guard(lock_);
    return text_;
}

void UserTypes::setText(const QString& c) {
    {
        std::lock_guard guard(lock_);
        if (text_ == c.trimmed()) return;
        text_ = c.trimmed();
    }
    bump();
}

QString UserTypes::merged(const QString& c, QStringList* names) const {
    auto existing = splitDeclarations(text());
    for (const auto& d : splitDeclarations(c)) {
        if (names) *names << (d.name.isEmpty() ? d.text.left(40) : d.name);
        auto same = std::find_if(existing.begin(), existing.end(),
                                 [&](const CDeclaration& e) { return !d.name.isEmpty() && e.name == d.name; });
        if (same != existing.end()) {
            same->text = d.text;
        } else {
            existing.push_back(d);
        }
    }
    QStringList parts;
    for (const auto& d : existing) parts << d.text;
    return parts.join(QStringLiteral("\n\n"));
}

QStringList UserTypes::merge(const QString& c) {
    QStringList given;
    setText(merged(c, &given));
    return given;
}

QStringList UserTypes::names() const {
    QStringList out;
    for (const auto& d : splitDeclarations(text())) {
        if (!d.name.isEmpty()) out << d.name;
    }
    return out;
}

std::optional<QString> UserTypes::signature(const QString& key) const {
    std::lock_guard guard(lock_);
    for (const auto& [k, v] : signatures_) {
        if (k.compare(key, Qt::CaseInsensitive) == 0) return v;
    }
    return std::nullopt;
}

void UserTypes::setSignature(const QString& key, const QString& prototype) {
    {
        std::lock_guard guard(lock_);
        for (auto it = signatures_.begin(); it != signatures_.end(); ++it) {
            if (it->first.compare(key, Qt::CaseInsensitive) == 0) {
                signatures_.erase(it);
                break;
            }
        }
        if (!prototype.trimmed().isEmpty()) signatures_[key] = prototype.trimmed();
    }
    bump();
}

std::map<QString, QString> UserTypes::signatures() const {
    std::lock_guard guard(lock_);
    return signatures_;
}

bool UserTypes::empty() const {
    std::lock_guard guard(lock_);
    return text_.isEmpty() && signatures_.empty();
}

QJsonObject UserTypes::toJson() const {
    std::lock_guard guard(lock_);
    QJsonObject o;
    if (!text_.isEmpty()) o[QStringLiteral("c")] = text_;
    QJsonArray sigs;
    for (const auto& [k, v] : signatures_) sigs.append(QJsonObject{{QStringLiteral("function"), k}, {QStringLiteral("signature"), v}});
    if (!sigs.isEmpty()) o[QStringLiteral("signatures")] = sigs;
    return o;
}

void UserTypes::fromJson(const QJsonObject& o) {
    {
        std::lock_guard guard(lock_);
        text_ = o.value(QStringLiteral("c")).toString();
        signatures_.clear();
        for (const auto& v : o.value(QStringLiteral("signatures")).toArray()) {
            const QJsonObject s = v.toObject();
            const QString key = s.value(QStringLiteral("function")).toString();
            if (!key.isEmpty()) signatures_[key] = s.value(QStringLiteral("signature")).toString();
        }
    }
    bump();
}

void UserTypes::clear() {
    {
        std::lock_guard guard(lock_);
        if (text_.isEmpty() && signatures_.empty()) return;
        text_.clear();
        signatures_.clear();
    }
    bump();
}

QString UserTypes::check(const QString& c, const QString& context, bool x86) {
    QString error;
    auto d = scratchDecompiler(x86, &error);
    if (!d) return error;
    std::string why;
    // The definitions it uses come first; the ones it replaces are left out of them.
    QStringList replaced;
    for (const auto& decl : splitDeclarations(c)) {
        if (!decl.name.isEmpty()) replaced << decl.name;
    }
    QStringList before;
    for (const auto& decl : splitDeclarations(context)) {
        if (decl.name.isEmpty() || !replaced.contains(decl.name)) before << decl.text;
    }
    if (!before.isEmpty() && !d->define_types(before.join('\n').toStdString(), &why)) {
        return QStringLiteral("(in the types already defined) ") + QString::fromStdString(why);
    }
    if (!d->define_types(c.toStdString(), &why)) return QString::fromStdString(why);
    return {};
}

QString UserTypes::checkSignature(const QString& prototype, const QString& types, bool x86) {
    QString error;
    auto d = scratchDecompiler(x86, &error);
    if (!d) return error;
    std::string why;
    if (!types.isEmpty() && !d->define_types(types.toStdString(), &why)) {
        return QStringLiteral("(in your types) ") + QString::fromStdString(why);
    }
    if (!d->set_prototype(0x10000, prototype.toStdString(), &why)) return QString::fromStdString(why);
    return {};
}

QStringList UserTypes::applyTo(mmod::decompiler::Decompiler& decompiler,
                               const std::function<std::optional<mmod::Address>(const QString&)>& resolve) const {
    QStringList problems;
    const QString c = text();
    std::string why;
    if (!c.isEmpty() && !decompiler.define_types(c.toStdString(), &why)) problems << QString::fromStdString(why);
    for (const auto& [key, prototype] : signatures()) {
        const auto at = resolve(key);
        if (!at) continue;
        if (!decompiler.set_prototype(*at, prototype.toStdString(), &why)) {
            problems << QStringLiteral("%1 (%2): %3").arg(prototype, key, QString::fromStdString(why));
        }
    }
    return problems;
}

}  // namespace mmod::app
