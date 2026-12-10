#include "save_fields.hpp"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QStringDecoder>

#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

namespace mmod::app {
namespace {

QString tr(const char* text) { return QCoreApplication::translate("SaveFields", text); }

using Kind = SaveField::Kind;

QString joinKey(const QString& path, const QString& key) { return path.isEmpty() ? key : path + QLatin1Char('.') + key; }
QString joinIndex(const QString& path, qint64 i) { return path + QStringLiteral("[%1]").arg(i); }

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// A JSON number as JSON writes it.
bool isJsonNumber(const QByteArray& s, bool* whole) {
    qsizetype i = 0;
    const qsizetype n = s.size();
    if (i < n && s[i] == '-') ++i;
    if (i >= n || s[i] < '0' || s[i] > '9') return false;
    if (s[i] == '0') {
        ++i;
    } else {
        while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
    }
    bool isWhole = true;
    if (i < n && s[i] == '.') {
        isWhole = false;
        ++i;
        if (i >= n || s[i] < '0' || s[i] > '9') return false;
        while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        isWhole = false;
        ++i;
        if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
        if (i >= n || s[i] < '0' || s[i] > '9') return false;
        while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
    }
    if (whole) *whole = isWhole;
    return i == n;
}

QString shortest(double v, bool single) {
    char text[64];
    const auto r = single ? std::to_chars(text, text + sizeof text, static_cast<float>(v))
                          : std::to_chars(text, text + sizeof text, v);
    return QString::fromLatin1(text, r.ptr - text);
}

// ---- JSON -------------------------------------------------------------------------------------

class JsonReader {
public:
    JsonReader(const QByteArray& data, qint64 begin, qint64 end, SaveFields& out, int maxFields)
        : d_(data), p_(begin), end_(end), out_(out), max_(maxFields) {}

    // The whole span is one JSON value (with spaces around it).
    bool readAll(const QString& path) {
        skip();
        if (!value(path, 0)) return false;
        skip();
        return p_ == end_;
    }

private:
    void skip() {
        while (p_ < end_ && isSpace(d_[p_])) ++p_;
    }
    void add(SaveField f) {
        if (out_.fields.size() >= max_) {
            out_.truncated = true;
            return;
        }
        out_.fields.push_back(std::move(f));
    }
    bool string(QString* text) {
        if (p_ >= end_ || d_[p_] != '"') return false;
        ++p_;
        QByteArray raw;
        QString result;
        auto flush = [&] {
            result += QString::fromUtf8(raw);
            raw.clear();
        };
        while (p_ < end_) {
            const char c = d_[p_++];
            if (c == '"') {
                flush();
                if (text) *text = result;
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                raw += c;
                continue;
            }
            if (p_ >= end_) return false;
            const char e = d_[p_++];
            switch (e) {
            case '"': raw += '"'; break;
            case '\\': raw += '\\'; break;
            case '/': raw += '/'; break;
            case 'b': raw += '\b'; break;
            case 'f': raw += '\f'; break;
            case 'n': raw += '\n'; break;
            case 'r': raw += '\r'; break;
            case 't': raw += '\t'; break;
            case 'u': {
                if (p_ + 4 > end_) return false;
                bool ok = false;
                const ushort u = QByteArray(d_.constData() + p_, 4).toUShort(&ok, 16);
                if (!ok) return false;
                p_ += 4;
                flush();
                result += QChar(u);
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool value(const QString& path, int depth) {
        if (depth > 200 || p_ >= end_) return false;
        const char c = d_[p_];
        if (c == '{') {
            ++p_;
            skip();
            if (p_ < end_ && d_[p_] == '}') {
                ++p_;
                return true;
            }
            for (;;) {
                skip();
                QString key;
                if (!string(&key)) return false;
                skip();
                if (p_ >= end_ || d_[p_] != ':') return false;
                ++p_;
                skip();
                if (!value(joinKey(path, key), depth + 1)) return false;
                skip();
                if (p_ < end_ && d_[p_] == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < end_ && d_[p_] == '}') {
                    ++p_;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            ++p_;
            skip();
            if (p_ < end_ && d_[p_] == ']') {
                ++p_;
                return true;
            }
            for (qint64 i = 0;; ++i) {
                skip();
                if (!value(joinIndex(path, i), depth + 1)) return false;
                skip();
                if (p_ < end_ && d_[p_] == ',') {
                    ++p_;
                    continue;
                }
                if (p_ < end_ && d_[p_] == ']') {
                    ++p_;
                    return true;
                }
                return false;
            }
        }
        SaveField f;
        f.path = path;
        f.offset = p_;
        if (c == '"') {
            QString text;
            if (!string(&text)) return false;
            f.kind = Kind::Text;
            f.value = text;
        } else {
            qint64 q = p_;
            while (q < end_ && !isSpace(d_[q]) && d_[q] != ',' && d_[q] != '}' && d_[q] != ']') ++q;
            const QByteArray word = d_.mid(p_, q - p_);
            bool whole = false;
            if (word == "true" || word == "false") {
                f.kind = Kind::TrueFalse;
            } else if (word == "null") {
                f.kind = Kind::Other;
                f.editable = false;  // nothing says what it would hold
            } else if (isJsonNumber(word, &whole)) {
                f.kind = whole ? Kind::Whole : Kind::Number;
            } else {
                return false;
            }
            f.value = QString::fromLatin1(word);
            p_ = q;
        }
        f.length = p_ - f.offset;
        add(std::move(f));
        return true;
    }

    const QByteArray& d_;
    qint64 p_;
    qint64 end_;
    SaveFields& out_;
    int max_;
};

// ---- key=value settings -------------------------------------------------------------------------

// Godot's and INI's quoted text: "..." with C escapes.
bool unquote(const QByteArray& v, QString* text) {
    if (v.size() < 2 || v.front() != '"' || v.back() != '"') return false;
    QByteArray raw;
    for (qsizetype i = 1; i + 1 < v.size(); ++i) {
        char c = v[i];
        if (c == '"') return false;  // more than one string ("a" + "b", or a resource call)
        if (c == '\\') {
            if (i + 2 >= v.size()) return false;
            const char e = v[++i];
            // Only Godot's escapes; anything else (a Windows path in an INI file, "C:\Games") is
            // left as it is: the value is shown and written exactly as in the file.
            if (e != 'n' && e != 't' && e != 'r' && e != '"' && e != '\\') return false;
            c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
        }
        raw += c;
    }
    *text = QString::fromUtf8(raw);
    return true;
}

bool readSettings(const QByteArray& d, qint64 begin, SaveFields& out, int maxFields) {
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString decoded = utf8(QByteArrayView(d).mid(begin));
    Q_UNUSED(decoded);
    if (utf8.hasError() || d.indexOf('\0', begin) >= 0) return false;
    QString section;
    int pairs = 0;
    qint64 p = begin;
    const qint64 end = d.size();
    while (p < end) {
        qint64 lineEnd = d.indexOf('\n', p);
        if (lineEnd < 0) lineEnd = end;
        qint64 s = p;
        while (s < lineEnd && (d[s] == ' ' || d[s] == '\t' || d[s] == '\r')) ++s;
        if (s == lineEnd || d[s] == ';' || d[s] == '#') {
            p = lineEnd + 1;
            continue;
        }
        if (d[s] == '[') {
            const qint64 close = d.lastIndexOf(']', lineEnd);
            if (close < s) return false;
            section = QString::fromUtf8(d.mid(s + 1, close - s - 1)).simplified();
            p = lineEnd + 1;
            continue;
        }
        const qint64 eq = d.indexOf('=', s);
        if (eq < 0 || eq >= lineEnd) return false;  // a line that isn't key=value: not a settings file
        const QString key = QString::fromUtf8(d.mid(s, eq - s)).trimmed();
        if (key.isEmpty()) return false;
        qint64 v = eq + 1;
        while (v < lineEnd && (d[v] == ' ' || d[v] == '\t')) ++v;
        // The value: to the end of the line, or past brackets and strings that go on over lines.
        int depth = 0;
        bool inString = false;
        qint64 q = v;
        for (; q < end; ++q) {
            const char c = d[q];
            if (inString) {
                if (c == '\\') ++q;
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '"') inString = true;
            else if (c == '(' || c == '[' || c == '{') ++depth;
            else if (c == ')' || c == ']' || c == '}') --depth;
            else if (c == '\n' && depth <= 0) break;
        }
        qint64 valueEnd = q;
        while (valueEnd > v && isSpace(d[valueEnd - 1])) --valueEnd;
        const QByteArray text = d.mid(v, valueEnd - v);
        const QString path = section.isEmpty() ? key : QStringLiteral("[%1] %2").arg(section, key);
        ++pairs;
        bool whole = false;
        QString unquoted;
        const bool multiLine = text.contains('\n');
        if ((text.startsWith('{') || text.startsWith('[')) && JsonReader(d, v, valueEnd, out, maxFields).readAll(path)) {
            // a list or dictionary written as JSON: its values one by one
        } else {
            SaveField f;
            f.path = path;
            f.offset = v;
            f.length = valueEnd - v;
            f.value = QString::fromUtf8(text);
            if (text == "true" || text == "false") {
                f.kind = Kind::TrueFalse;
            } else if (isJsonNumber(text, &whole)) {
                f.kind = whole ? Kind::Whole : Kind::Number;
            } else if (unquote(text, &unquoted)) {
                f.kind = Kind::Text;
                f.value = unquoted;
            } else {
                f.kind = Kind::Other;
                f.editable = !multiLine;
            }
            if (out.fields.size() >= maxFields) {
                out.truncated = true;
            } else {
                out.fields.push_back(std::move(f));
            }
        }
        p = q + 1;
    }
    return pairs > 0;
}

// ---- Godot's binary values (marshalls.cpp) ----------------------------------------------------

struct GodotTypes {
    int boolean, integer, real, string, stringName, nodePath, rid, object, dictionary, array;
    int packedByte, packedInt32, packedInt64, packedFloat32, packedFloat64, packedString, packedVector2,
        packedVector3, packedColor, packedVector4, callable;
};
constexpr GodotTypes kGodot4{1, 2, 3, 4, 21, 22, 23, 24, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 25};
constexpr GodotTypes kGodot3{1, 2, 3, 4, -1, 15, 16, 17, 18, 19, 20, 21, -1, 22, -1, 23, 24, 25, 26, -1, -1};

// Fixed groups of numbers: how many, and whether they're whole.
struct Group {
    int type, count;
    bool whole, alwaysSingle;
};
constexpr Group kGroups4[] = {{5, 2, false, false},  {6, 2, true, false},   {7, 4, false, false},  {8, 4, true, false},
                              {9, 3, false, false},  {10, 3, true, false},  {11, 6, false, false}, {12, 4, false, false},
                              {13, 4, true, false},  {14, 4, false, false}, {15, 4, false, false}, {16, 6, false, false},
                              {17, 9, false, false}, {18, 12, false, false}, {19, 16, false, false}, {20, 4, false, true}};
constexpr Group kGroups3[] = {{5, 2, false, false},  {6, 4, false, false}, {7, 3, false, false},  {8, 6, false, false},
                              {9, 4, false, false},  {10, 4, false, false}, {11, 6, false, false}, {12, 9, false, false},
                              {13, 12, false, false}, {14, 4, false, true}};

class GodotReader {
public:
    GodotReader(const QByteArray& data, int version, SaveFields& out, int maxFields)
        : d_(data), v_(version), t_(version == 4 ? kGodot4 : kGodot3), out_(out), max_(maxFields) {}

    bool record(qint64 at, const QString& path) {
        record_ = at;
        quint32 length = 0;
        if (!u32(at, &length)) return false;
        p_ = at + 4;
        end_ = p_ + length;
        if (end_ > d_.size()) return false;
        if (!value(path, 0)) return false;
        return p_ == end_;
    }
    qint64 position() const { return p_; }

private:
    bool u32(qint64 at, quint32* v) const {
        if (at < 0 || at + 4 > d_.size()) return false;
        std::memcpy(v, d_.constData() + at, 4);
        return true;
    }
    bool take(qint64 n) {
        if (n < 0 || p_ + n > end_) return false;
        p_ += n;
        return true;
    }
    bool next32(quint32* v) {
        if (p_ + 4 > end_) return false;
        std::memcpy(v, d_.constData() + p_, 4);
        p_ += 4;
        return true;
    }
    bool text(QString* s) {
        quint32 n = 0;
        if (!next32(&n) || n > static_cast<quint64>(end_ - p_)) return false;
        if (s) *s = QString::fromUtf8(d_.constData() + p_, n);
        return take((n + 3) & ~qint64{3});
    }
    void add(SaveField f) {
        if (out_.fields.size() >= max_) {
            out_.truncated = true;
            return;
        }
        f.record = record_;
        out_.fields.push_back(std::move(f));
    }
    const Group* group(int type) const {
        if (v_ == 4) {
            for (const auto& g : kGroups4) if (g.type == type) return &g;
        } else {
            for (const auto& g : kGroups3) if (g.type == type) return &g;
        }
        return nullptr;
    }
    QString numbersAt(qint64 at, int count, bool whole, bool wide) const {
        QStringList parts;
        for (int i = 0; i < count; ++i) {
            if (whole) {
                std::int32_t x;
                std::memcpy(&x, d_.constData() + at + i * 4, 4);
                parts << QString::number(x);
            } else if (wide) {
                double x;
                std::memcpy(&x, d_.constData() + at + i * 8, 8);
                parts << shortest(x, false);
            } else {
                float x;
                std::memcpy(&x, d_.constData() + at + i * 4, 4);
                parts << shortest(x, true);
            }
        }
        return parts.join(QStringLiteral(", "));
    }
    // Typed lists and dictionaries (Godot 4.4+) say their element type first.
    bool containerType(int kind) {
        if (kind == 0) return true;
        if (kind == 1) {
            quint32 t;
            return next32(&t);
        }
        return text(nullptr);
    }
    // A plain value as a field; false if this isn't one.
    bool scalar(int type, bool wide, const QString& path) {
        SaveField f;
        f.path = path;
        f.godotType = type;
        f.wide = wide;
        f.offset = p_;
        if (type == t_.boolean) {
            quint32 b;
            if (!next32(&b)) return false;
            f.kind = Kind::TrueFalse;
            f.value = b ? QStringLiteral("true") : QStringLiteral("false");
        } else if (type == t_.integer) {
            if (wide) {
                if (p_ + 8 > end_) return false;
                qint64 x;
                std::memcpy(&x, d_.constData() + p_, 8);
                p_ += 8;
                f.value = QString::number(x);
            } else {
                quint32 x;
                if (!next32(&x)) return false;
                f.value = QString::number(static_cast<qint32>(x));
            }
            f.kind = Kind::Whole;
        } else if (type == t_.real) {
            f.kind = Kind::Number;
            f.value = numbersAt(p_, 1, false, wide);
            if (!take(wide ? 8 : 4)) return false;
        } else if (type == t_.string || type == t_.stringName) {
            f.kind = Kind::Text;
            if (!text(&f.value)) return false;
        } else if (const Group* g = group(type)) {
            const bool w = wide && !g->whole && !g->alwaysSingle;
            const int size = g->count * (w ? 8 : 4);
            if (p_ + size > end_) return false;
            f.kind = Kind::Numbers;
            f.components = g->count;
            f.wholeComponents = g->whole;
            f.wide = w;
            f.value = numbersAt(p_, g->count, g->whole, w);
            p_ += size;
        } else {
            return false;
        }
        f.length = p_ - f.offset;
        add(std::move(f));
        return true;
    }
    bool value(const QString& path, int depth) {
        if (depth > 64) return false;
        quint32 header = 0;
        if (!next32(&header)) return false;
        const int type = static_cast<int>(header & 0xFF);
        const bool wide = (header & (1u << 16)) != 0;
        if (type == 0) return true;  // nothing (null)
        if (type == t_.dictionary) {
            if (v_ == 4 && (!containerType((header >> 16) & 3) || !containerType((header >> 18) & 3))) return false;
            quint32 count = 0;
            if (!next32(&count)) return false;
            count &= 0x7FFFFFFF;
            for (quint32 i = 0; i < count; ++i) {
                // The key: text (most saves), or a number or other value shown as text.
                const qint64 keyAt = p_;
                quint32 keyHeader = 0;
                if (!next32(&keyHeader)) return false;
                const int keyType = static_cast<int>(keyHeader & 0xFF);
                QString key;
                if (keyType == t_.string || keyType == t_.stringName) {
                    if (!text(&key)) return false;
                } else {
                    p_ = keyAt;
                    SaveFields scratch;
                    GodotReader inner(d_, v_, scratch, 1);
                    inner.p_ = p_;
                    inner.end_ = end_;
                    inner.record_ = record_;
                    if (!inner.value(QString(), depth + 1)) return false;
                    p_ = inner.p_;
                    key = scratch.fields.isEmpty() ? QStringLiteral("?") : QStringLiteral("[%1]").arg(scratch.fields[0].value);
                }
                const QString child = key.startsWith(QLatin1Char('[')) ? path + key : joinKey(path, key);
                if (!value(child, depth + 1)) return false;
            }
            return true;
        }
        if (type == t_.array) {
            if (v_ == 4 && !containerType((header >> 16) & 3)) return false;
            quint32 count = 0;
            if (!next32(&count)) return false;
            count &= 0x7FFFFFFF;
            for (quint32 i = 0; i < count; ++i) {
                if (!value(joinIndex(path, i), depth + 1)) return false;
            }
            return true;
        }
        if (type == t_.object) {
            if (wide) return take(8);  // an object's id only
            QString cls;
            if (!text(&cls)) return false;
            if (cls.isEmpty()) return true;
            quint32 count = 0;
            if (!next32(&count)) return false;
            for (quint32 i = 0; i < count; ++i) {
                QString name;
                if (!text(&name) || !value(joinKey(path, name), depth + 1)) return false;
            }
            return true;
        }
        if (type == t_.nodePath) {
            quint32 names = 0;
            if (!next32(&names) || !(names & 0x80000000u)) return false;
            names &= 0x7FFFFFFF;
            quint32 subnames = 0, flags = 0;
            if (!next32(&subnames) || !next32(&flags)) return false;
            if (v_ == 3 && (flags & 2)) ++subnames;
            QStringList parts;
            for (quint32 i = 0; i < names + subnames; ++i) {
                QString part;
                if (!text(&part)) return false;
                parts << part;
            }
            SaveField f;
            f.path = path;
            f.kind = Kind::Other;
            f.editable = false;
            f.value = parts.join(QLatin1Char('/'));
            add(std::move(f));
            return true;
        }
        if (type == t_.rid) return v_ == 4 ? take(8) : true;
        if (type == t_.callable) return true;
        // Packed lists: their values one by one.
        struct Packed {
            int type, size, kind;  // kind: 0 int32, 1 int64, 2 float, 3 double, 4 text, 5 group
            int count;
        };
        const Packed packed[] = {{t_.packedInt32, 4, 0, 1},   {t_.packedInt64, 8, 1, 1},  {t_.packedFloat32, 4, 2, 1},
                                 {t_.packedFloat64, 8, 3, 1}, {t_.packedString, 0, 4, 1}, {t_.packedVector2, wide ? 16 : 8, 5, 2},
                                 {t_.packedVector3, wide ? 24 : 12, 5, 3}, {t_.packedColor, 16, 5, 4}, {t_.packedVector4, wide ? 32 : 16, 5, 4}};
        if (type == t_.packedByte) {
            quint32 n = 0;
            if (!next32(&n) || !take((qint64{n} + 3) & ~qint64{3})) return false;
            SaveField f;
            f.path = path;
            f.kind = Kind::Other;
            f.editable = false;
            f.value = tr("(%1 bytes)").arg(n);
            add(std::move(f));
            return true;
        }
        for (const auto& k : packed) {
            if (k.type < 0 || type != k.type) continue;
            quint32 n = 0;
            if (!next32(&n)) return false;
            for (quint32 i = 0; i < n; ++i) {
                SaveField f;
                f.path = joinIndex(path, i);
                f.offset = p_;
                if (k.kind == 4) {
                    f.kind = Kind::Text;
                    f.godotType = t_.string;
                    if (!text(&f.value)) return false;
                } else {
                    if (!take(k.size)) return false;
                    f.godotType = k.kind <= 1 ? t_.integer : t_.real;
                    if (k.kind == 5) {
                        f.godotType = -1;
                        f.kind = Kind::Numbers;
                        f.components = k.count;
                        f.wide = k.size == k.count * 8 && k.type != t_.packedColor;
                        f.value = numbersAt(f.offset, k.count, false, f.wide);
                    } else if (k.kind <= 1) {
                        f.kind = Kind::Whole;
                        f.wide = k.kind == 1;
                        if (f.wide) {
                            qint64 x;
                            std::memcpy(&x, d_.constData() + f.offset, 8);
                            f.value = QString::number(x);
                        } else {
                            qint32 x;
                            std::memcpy(&x, d_.constData() + f.offset, 4);
                            f.value = QString::number(x);
                        }
                    } else {
                        f.kind = Kind::Number;
                        f.wide = k.kind == 3;
                        f.value = numbersAt(f.offset, 1, false, f.wide);
                    }
                }
                f.length = p_ - f.offset;
                add(std::move(f));
            }
            return true;
        }
        return scalar(type, wide, path);
    }

    const QByteArray& d_;
    int v_;
    GodotTypes t_;
    SaveFields& out_;
    int max_;
    qint64 p_ = 0;
    qint64 end_ = 0;
    qint64 record_ = -1;
};

// One or more store_var records filling the file exactly.
bool readGodot(const QByteArray& d, int version, SaveFields& out, int maxFields) {
    QVector<SaveFields> records;
    qint64 at = 0;
    while (at < d.size()) {
        SaveFields one;
        GodotReader reader(d, version, one, maxFields);
        if (!reader.record(at, QString())) return false;
        at = reader.position();
        records.push_back(std::move(one));
        if (records.size() > 10000) return false;
    }
    if (records.isEmpty()) return false;
    for (int i = 0; i < records.size(); ++i) {
        for (auto& f : records[i].fields) {
            if (records.size() > 1) f.path = f.path.isEmpty() ? QStringLiteral("#%1").arg(i + 1) : QStringLiteral("#%1 %2").arg(i + 1).arg(f.path);
            if (f.path.isEmpty()) f.path = tr("(the value)");
            if (out.fields.size() >= maxFields) {
                out.truncated = true;
                break;
            }
            out.fields.push_back(std::move(f));
        }
        out.truncated = out.truncated || records[i].truncated;
    }
    out.format = SaveFormat::GodotBinary;
    out.godotVersion = version;
    return true;
}

// ---- Unreal saves (GVAS: a USaveGame as UGameplayStatics::SaveGameToSlot writes it) -------------
//
// The header (engine versions, custom versions, the save's class), then the save's properties as
// tagged properties: name, type, size, then the value; "None" ends a list. Unreal 5.4 and later
// write the type as a tree of names (StructProperty(Vector(/Script/CoreUObject))) and a flags byte.

constexpr int kUe5LargeWorldCoordinates = 1004;   // vectors and rotators hold doubles
constexpr int kUe5SoftPathsWithoutFName = 1007;   // a soft object path is package, asset, sub-path
constexpr int kUe5PropertyTagExtensions = 1011;   // an object's properties start with a flags byte
constexpr int kUe5PropertyTagTypeTree = 1012;     // the type as a tree of names, sizes then flags

class GvasReader {
public:
    GvasReader(const QByteArray& data, SaveFields& out, int maxFields) : d_(data), out_(out), max_(maxFields) {}

    bool readAll() {
        try {
            if (!d_.startsWith("GVAS") || d_.size() < 32) return false;
            const qint64 end = d_.size();
            p_ = 4;
            const qint32 saveVersion = i32(end);
            i32(end);  // the Unreal 4 package version
            if (saveVersion >= 3) ue5_ = i32(end);
            skip(10, end);  // the engine's version: major, minor, patch, changelist
            fstring(end);   // its branch
            i32(end);       // how custom versions are written
            const qint32 customs = i32(end);
            if (customs < 0 || customs > 10000) return false;
            skip(qint64{customs} * 20, end);
            fstring(end);  // the save's class
            if (ue5_ >= kUe5PropertyTagExtensions && u8(end) != 0) return false;
            newTags_ = ue5_ >= kUe5PropertyTagTypeTree;
            wideVectors_ = ue5_ >= kUe5LargeWorldCoordinates;
            properties(QString(), end, 0);
            out_.format = SaveFormat::UnrealSave;
            return true;
        } catch (const Bad&) {
            return false;
        }
    }

private:
    struct Bad {};
    struct Type {
        QString name;
        QVector<Type> inner;
        QString param(int i) const { return i < inner.size() ? inner[i].name : QString(); }
    };

    // ---- reading, bounded by `end` (the value's own end where it's known)
    void need(qint64 n, qint64 end) const {
        if (n < 0 || p_ + n > end) throw Bad{};
    }
    void skip(qint64 n, qint64 end) {
        need(n, end);
        p_ += n;
    }
    template <typename T>
    T num(qint64 end) {
        need(sizeof(T), end);
        T v;
        std::memcpy(&v, d_.constData() + p_, sizeof(T));
        p_ += sizeof(T);
        return v;
    }
    qint32 i32(qint64 end) { return num<qint32>(end); }
    quint8 u8(qint64 end) { return num<quint8>(end); }
    // An FString: its length with the terminating zero (negative for UTF-16), then the characters.
    QString fstring(qint64 end) {
        const qint32 n = i32(end);
        if (n == 0) return {};
        if (n > 0) {
            if (n > (1 << 24)) throw Bad{};
            need(n, end);
            if (d_[p_ + n - 1] != '\0') throw Bad{};
            const QString s = QString::fromLatin1(d_.constData() + p_, n - 1);
            p_ += n;
            return s;
        }
        if (n < -(1 << 24)) throw Bad{};
        const qint64 chars = -qint64{n};
        need(chars * 2, end);
        const QString s = QString::fromUtf16(reinterpret_cast<const char16_t*>(d_.constData() + p_), chars - 1);
        p_ += chars * 2;
        return s;
    }
    Type typeTree(qint64 end, int depth = 0) {
        if (depth > 8) throw Bad{};
        Type t;
        t.name = fstring(end);
        const qint32 inner = i32(end);
        if (inner < 0 || inner > 16) throw Bad{};
        for (qint32 i = 0; i < inner; ++i) t.inner.push_back(typeTree(end, depth + 1));
        return t;
    }

    // ---- fields
    void add(SaveField f) {
        if (out_.fields.size() >= max_) {
            out_.truncated = true;
            return;
        }
        f.sizes = sizes_;
        out_.fields.push_back(std::move(f));
    }
    void addUnread(const QString& path, const QString& what, qint64 at, qint64 length) {
        SaveField f;
        f.path = path;
        f.kind = Kind::Other;
        f.value = what;
        f.editable = false;
        f.offset = at;
        f.length = length;
        add(std::move(f));
    }
    // Blueprint structs' members are saved as Name_12_<32 hex digits>: shown as Name.
    static QString shownName(const QString& name) {
        static const QRegularExpression suffix(QStringLiteral("_\\d+_[0-9A-Fa-f]{32}$"));
        QString shown = name;
        shown.remove(suffix);
        return shown.isEmpty() ? name : shown;
    }

    // A list of tagged properties up to "None".
    void properties(const QString& path, qint64 end, int depth) {
        if (depth > 64) throw Bad{};
        for (int guard = 0;; ++guard) {
            if (guard > 1'000'000) throw Bad{};
            const QString name = fstring(end);
            if (name == QLatin1String("None")) return;
            Type type;
            qint32 size = 0;
            qint64 sizeAt = 0;
            bool boolValue = false;
            qint64 boolAt = -1;
            quint8 boolBit = 0;
            bool native = false;
            if (newTags_) {
                type = typeTree(end);
                sizeAt = p_;
                size = i32(end);
                const qint64 flagsAt = p_;
                const quint8 flags = u8(end);
                if (flags & 0x01) i32(end);         // an index into a fixed array
                if (flags & 0x02) skip(16, end);    // the property's GUID
                if (flags & 0x04) {                 // extensions
                    const quint8 ext = u8(end);
                    if (ext & ~0x02) throw Bad{};
                    if (ext & 0x02) skip(2, end);   // overridable: operation, experimental flag
                }
                native = flags & 0x08;
                boolValue = flags & 0x10;
                boolAt = flagsAt;
                boolBit = 0x10;
            } else {
                type.name = fstring(end);
                sizeAt = p_;
                size = i32(end);
                i32(end);  // an index into a fixed array
                if (type.name == QLatin1String("BoolProperty")) {
                    boolAt = p_;
                    boolValue = u8(end) != 0;
                } else if (type.name == QLatin1String("StructProperty")) {
                    type.inner.push_back({fstring(end), {}});
                    skip(16, end);  // the struct's GUID
                } else if (type.name == QLatin1String("ArrayProperty") || type.name == QLatin1String("SetProperty") ||
                           type.name == QLatin1String("ByteProperty") || type.name == QLatin1String("EnumProperty")) {
                    type.inner.push_back({fstring(end), {}});
                } else if (type.name == QLatin1String("MapProperty")) {
                    type.inner.push_back({fstring(end), {}});
                    type.inner.push_back({fstring(end), {}});
                }
                if (u8(end) != 0) skip(16, end);  // the property's GUID
            }
            if (size < 0) throw Bad{};
            const qint64 valueAt = p_;
            const qint64 valueEnd = valueAt + size;
            if (valueEnd > end) throw Bad{};
            const QString here = joinKey(path, shownName(name));
            if (type.name == QLatin1String("BoolProperty")) {
                SaveField f;
                f.path = here;
                f.kind = Kind::TrueFalse;
                f.value = boolValue ? QStringLiteral("true") : QStringLiteral("false");
                f.offset = boolAt;
                f.length = 1;
                f.bit = boolBit;
                add(std::move(f));
                p_ = valueEnd;
                continue;
            }
            // Old saves don't say whether a byte in a list is a number or an enum's name, or what
            // a map's structs are: try each reading until one fills the value exactly. Values the
            // engine keeps in its own format (Unreal 5.4 on) are read only where they're structs
            // MMOD knows (vectors, colours, dates), which are written the same way.
            const int mark = static_cast<int>(out_.fields.size());
            const bool wasTruncated = out_.truncated;
            const qsizetype sizesMark = sizes_.size();
            const bool byteNames = byteNames_, keyGuid = keyGuid_, knownOnly = knownStructsOnly_, choiceUsed = choiceUsed_;
            bool read = false;
            const int tries = newTags_ ? 1 : 4;
            for (int mode = 0; mode < tries && !read; ++mode) {
                // Another reading only helps if this one had to guess (a byte in a list, a map's
                // struct key); otherwise it would fail the same way (and nested tries multiply).
                if (mode > 0 && !choiceUsed_) break;
                choiceUsed_ = false;
                byteNames_ = mode % 2 == 0;
                keyGuid_ = mode >= 2;
                knownStructsOnly_ = knownOnly || native;
                out_.fields.resize(mark);
                out_.truncated = wasTruncated;
                p_ = valueAt;
                sizes_.resize(sizesMark);
                sizes_.push_back(sizeAt);
                try {
                    value(type, here, valueEnd, size, false, depth + 1);
                    read = p_ == valueEnd;
                } catch (const Bad&) {
                }
            }
            sizes_.resize(sizesMark);
            byteNames_ = byteNames;
            keyGuid_ = keyGuid;
            knownStructsOnly_ = knownOnly;
            choiceUsed_ = choiceUsed;
            if (!read) {
                out_.fields.resize(mark);
                out_.truncated = wasTruncated;
                addUnread(here, native ? tr("(kept in the game's own format)")
                                       : tr("(%1: MMOD can't read this kind of value)").arg(type.name),
                          valueAt, size);
            }
            p_ = valueEnd;
        }
    }

    void whole(const QString& path, int width, bool isUnsigned, qint64 end) {
        need(width, end);
        SaveField f;
        f.path = path;
        f.kind = Kind::Whole;
        f.offset = p_;
        f.length = width;
        f.width = width;
        f.isUnsigned = isUnsigned;
        switch (width) {
        case 1: f.value = isUnsigned ? QString::number(num<quint8>(end)) : QString::number(num<qint8>(end)); break;
        case 2: f.value = isUnsigned ? QString::number(num<quint16>(end)) : QString::number(num<qint16>(end)); break;
        case 4: f.value = isUnsigned ? QString::number(num<quint32>(end)) : QString::number(num<qint32>(end)); break;
        default: f.value = isUnsigned ? QString::number(num<quint64>(end)) : QString::number(num<qint64>(end)); break;
        }
        add(std::move(f));
    }
    void number(const QString& path, bool wide, qint64 end) {
        SaveField f;
        f.path = path;
        f.kind = Kind::Number;
        f.offset = p_;
        f.length = wide ? 8 : 4;
        f.wide = wide;
        f.value = wide ? shortest(num<double>(end), false) : shortest(num<float>(end), true);
        add(std::move(f));
    }
    void text(const QString& path, qint64 end, bool editable) {
        SaveField f;
        f.path = path;
        f.kind = Kind::Text;
        f.offset = p_;
        f.value = fstring(end);
        f.length = p_ - f.offset;
        f.editable = editable;
        add(std::move(f));
    }
    void numbers(const QString& path, int count, bool wide, bool whole, qint64 end) {
        const int each = wide ? 8 : 4;
        need(qint64{count} * each, end);
        SaveField f;
        f.path = path;
        f.kind = Kind::Numbers;
        f.offset = p_;
        f.length = count * each;
        f.components = count;
        f.wide = wide;
        f.wholeComponents = whole;
        QStringList parts;
        for (int i = 0; i < count; ++i) {
            if (whole) parts << QString::number(num<qint32>(end));
            else if (wide) parts << shortest(num<double>(end), false);
            else parts << shortest(num<float>(end), true);
        }
        f.value = parts.join(QStringLiteral(", "));
        add(std::move(f));
    }

    // One value of `type`; `size` is its tag's size (-1 inside a list, a set or a map).
    void value(const Type& type, const QString& path, qint64 end, qint64 size, bool inList, int depth = 0) {
        if (depth > 64) throw Bad{};
        const QString& t = type.name;
        if (t == QLatin1String("IntProperty")) return whole(path, 4, false, end);
        if (t == QLatin1String("UInt32Property")) return whole(path, 4, true, end);
        if (t == QLatin1String("Int64Property")) return whole(path, 8, false, end);
        if (t == QLatin1String("UInt64Property")) return whole(path, 8, true, end);
        if (t == QLatin1String("Int16Property")) return whole(path, 2, false, end);
        if (t == QLatin1String("UInt16Property")) return whole(path, 2, true, end);
        if (t == QLatin1String("Int8Property")) return whole(path, 1, false, end);
        if (t == QLatin1String("FloatProperty")) return number(path, false, end);
        if (t == QLatin1String("DoubleProperty")) return number(path, true, end);
        if (t == QLatin1String("BoolProperty")) {  // in a list: a byte
            need(1, end);
            SaveField f;
            f.path = path;
            f.kind = Kind::TrueFalse;
            f.offset = p_;
            f.length = 1;
            f.value = u8(end) ? QStringLiteral("true") : QStringLiteral("false");
            return add(std::move(f));
        }
        if (t == QLatin1String("StrProperty") || t == QLatin1String("NameProperty") || t == QLatin1String("EnumProperty")) {
            return text(path, end, true);
        }
        if (t == QLatin1String("ObjectProperty") || t == QLatin1String("ClassProperty") ||
            t == QLatin1String("WeakObjectProperty") || t == QLatin1String("LazyObjectProperty")) {
            return text(path, end, false);
        }
        if (t == QLatin1String("SoftObjectProperty") || t == QLatin1String("SoftClassProperty")) {
            const qint64 at = p_;
            QString shown = fstring(end);
            if (ue5_ >= kUe5SoftPathsWithoutFName) {
                const QString asset = fstring(end);
                if (!asset.isEmpty()) shown += QLatin1Char('.') + asset;
            }
            const QString sub = fstring(end);
            if (!sub.isEmpty()) shown += QLatin1Char(':') + sub;
            SaveField f;
            f.path = path;
            f.kind = Kind::Text;
            f.value = shown;
            f.editable = false;
            f.offset = at;
            f.length = p_ - at;
            return add(std::move(f));
        }
        if (t == QLatin1String("ByteProperty")) {
            bool named;
            if (newTags_) named = !type.param(0).isEmpty() && type.param(0) != QLatin1String("None");
            else if (inList) {
                named = byteNames_;
                choiceUsed_ = true;
            }
            else named = size != 1;
            if (!named) return whole(path, 1, true, end);
            return text(path, end, true);
        }
        if (t == QLatin1String("TextProperty")) return ftext(path, end);
        if (t == QLatin1String("StructProperty")) return structValue(type.param(0), path, end, depth);
        if (t == QLatin1String("ArrayProperty") || t == QLatin1String("SetProperty")) {
            if (type.inner.isEmpty()) throw Bad{};
            const Type& inner = type.inner[0];
            const bool set = t == QLatin1String("SetProperty");
            if (set) {
                const qint32 removed = i32(end);
                if (removed < 0 || removed > (1 << 24)) throw Bad{};
                const int mark = static_cast<int>(out_.fields.size());
                for (qint32 i = 0; i < removed; ++i) element(inner, path, end, depth, true);
                out_.fields.resize(mark);  // taken out: not shown
            }
            const qint64 countAt = p_;
            const qint32 count = i32(end);
            if (count < 0 || count > end - p_) throw Bad{};
            if (inner.name == QLatin1String("ByteProperty") && !newTags_) choiceUsed_ = true;
            if (inner.name == QLatin1String("ByteProperty") && !set &&
                (newTags_ ? inner.param(0).isEmpty() || inner.param(0) == QLatin1String("None") : !byteNames_)) {
                skip(count, end);  // raw bytes (often a whole file or picture)
                addUnread(path, tr("(%1 bytes of data)").arg(count), countAt + 4, count);
                return;
            }
            if (inner.name == QLatin1String("StructProperty") && !set && !newTags_) {
                // Older saves put a tag for the structs in front of them.
                fstring(end);
                fstring(end);
                const qint64 innerSizeAt = p_;
                i32(end);
                i32(end);
                const QString structName = fstring(end);
                skip(16, end);
                if (u8(end) != 0) skip(16, end);
                sizes_.push_back(innerSizeAt);
                for (qint32 i = 0; i < count; ++i) structValue(structName, joinIndex(path, i), end, depth);
                sizes_.pop_back();
                return;
            }
            for (qint32 i = 0; i < count; ++i) element(inner, joinIndex(path, i), end, depth, set);
            return;
        }
        if (t == QLatin1String("MapProperty")) {
            if (type.inner.size() < 2) throw Bad{};
            const qint32 removed = i32(end);
            if (removed < 0 || removed > (1 << 24)) throw Bad{};
            const int mark = static_cast<int>(out_.fields.size());
            for (qint32 i = 0; i < removed; ++i) element(type.inner[0], path, end, depth, true);
            out_.fields.resize(mark);  // keys taken out: not shown
            const qint32 count = i32(end);
            if (count < 0 || count > end - p_) throw Bad{};
            for (qint32 i = 0; i < count; ++i) {
                // The key's text names the entry where it's short text or a number.
                const int keyAt = static_cast<int>(out_.fields.size());
                element(type.inner[0], path + QStringLiteral("{%1}.key").arg(i), end, depth, true);
                QString label = QString::number(i);
                if (out_.fields.size() == keyAt + 1 && out_.fields[keyAt].kind != Kind::Other &&
                    out_.fields[keyAt].value.size() <= 40) {
                    label = out_.fields[keyAt].value;
                }
                element(type.inner[1], path + QStringLiteral("{%1}").arg(label), end, depth, false);
            }
            return;
        }
        throw Bad{};
    }
    // An element of a list, a set or a map, whose structs have no tag of their own.
    void element(const Type& type, const QString& path, qint64 end, int depth, bool key) {
        if (type.name == QLatin1String("StructProperty")) {
            QString name = type.param(0);
            if (name.isEmpty() && !newTags_) {
                name = key && keyGuid_ ? QStringLiteral("Guid") : QString();
                if (key) choiceUsed_ = true;
            }
            return structValue(name, path, end, depth);
        }
        value(type, path, end, -1, true, depth + 1);
    }
    // FText: flags, how it was made, then that; shown, not changed.
    void ftext(const QString& path, qint64 end) {
        const qint64 at = p_;
        i32(end);
        const qint8 history = num<qint8>(end);
        QString shown;
        if (history == -1) {
            if (i32(end) != 0) shown = fstring(end);
        } else if (history == 0) {
            fstring(end);  // namespace
            fstring(end);  // key
            shown = fstring(end);
        } else if (history == 11) {
            fstring(end);  // string table
            shown = fstring(end);
        } else {
            throw Bad{};
        }
        SaveField f;
        f.path = path;
        f.kind = Kind::Text;
        f.value = shown;
        f.editable = false;
        f.offset = at;
        f.length = p_ - at;
        add(std::move(f));
    }
    void structValue(const QString& name, const QString& path, qint64 end, int depth) {
        if (depth > 64) throw Bad{};
        const bool wide = wideVectors_;
        if (name == QLatin1String("Vector") || name == QLatin1String("Rotator")) return numbers(path, 3, wide, false, end);
        if (name == QLatin1String("Vector2D")) return numbers(path, 2, wide, false, end);
        if (name == QLatin1String("Vector4") || name == QLatin1String("Quat")) return numbers(path, 4, wide, false, end);
        if (name == QLatin1String("LinearColor")) return numbers(path, 4, false, false, end);
        if (name == QLatin1String("IntPoint")) return numbers(path, 2, false, true, end);
        if (name == QLatin1String("IntVector")) return numbers(path, 3, false, true, end);
        if (name == QLatin1String("DateTime") || name == QLatin1String("Timespan")) return whole(path, 8, false, end);
        if (name == QLatin1String("Guid")) {
            const qint64 at = p_;
            skip(16, end);
            return addUnread(path, QString::fromLatin1(d_.mid(at, 16).toHex()), at, 16);
        }
        if (name == QLatin1String("Color")) {
            const qint64 at = p_;
            skip(4, end);
            const auto* c = reinterpret_cast<const quint8*>(d_.constData() + at);
            return addUnread(path, QStringLiteral("B %1, G %2, R %3, A %4").arg(c[0]).arg(c[1]).arg(c[2]).arg(c[3]), at, 4);
        }
        if ((name.isEmpty() && newTags_) || knownStructsOnly_) throw Bad{};
        properties(path, end, depth + 1);
    }

    const QByteArray& d_;
    SaveFields& out_;
    int max_;
    qint64 p_ = 0;
    int ue5_ = 0;
    bool newTags_ = false;
    bool wideVectors_ = false;
    bool byteNames_ = true;
    bool keyGuid_ = false;
    bool knownStructsOnly_ = false;  // inside a value the engine keeps in its own format
    bool choiceUsed_ = false;        // this tag's reading had to guess (so another may work)
    QVector<qint64> sizes_;  // where the sizes of the tags being read are
};

// An FString as Unreal writes it: plain bytes when every character is ASCII, otherwise UTF-16.
QByteArray fstringBytes(const QString& s) {
    QByteArray out(4, '\0');
    if (s.isEmpty()) return out;
    bool ascii = true;
    for (const QChar c : s) ascii = ascii && c.unicode() < 0x80;
    qint32 n;
    if (ascii) {
        n = static_cast<qint32>(s.size() + 1);
        out += s.toLatin1();
        out += '\0';
    } else {
        n = -static_cast<qint32>(s.size() + 1);
        out.append(reinterpret_cast<const char*>(s.utf16()), s.size() * 2);
        out += QByteArray(2, '\0');
    }
    std::memcpy(out.data(), &n, 4);
    return out;
}

QByteArray jsonQuote(const QString& s) {
    QByteArray out = "\"";
    for (const char c : s.toUtf8()) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                out += QByteArray("\\u") + QByteArray::number(static_cast<unsigned char>(c), 16).rightJustified(4, '0');
            } else {
                out += c;
            }
        }
    }
    return out + '"';
}

bool parseTrueFalse(const QString& text, bool* on) {
    const QString t = text.trimmed().toLower();
    if (t == QLatin1String("true") || t == QLatin1String("1") || t == QLatin1String("yes") || t == QLatin1String("on")) {
        *on = true;
        return true;
    }
    if (t == QLatin1String("false") || t == QLatin1String("0") || t == QLatin1String("no") || t == QLatin1String("off")) {
        *on = false;
        return true;
    }
    return false;
}

bool setUnrealField(QByteArray& data, const SaveField& f, const QString& typed, const QString& text, QString* error) {
    auto fail = [error](const QString& why) {
        if (error) *error = why;
        return false;
    };
    char* at = data.data() + f.offset;
    switch (f.kind) {
    case Kind::TrueFalse: {
        bool on = false;
        if (!parseTrueFalse(text, &on)) return fail(tr("Type true or false."));
        if (f.bit) {
            at[0] = static_cast<char>(on ? (static_cast<quint8>(at[0]) | f.bit) : (static_cast<quint8>(at[0]) & ~f.bit));
        } else {
            at[0] = on ? 1 : 0;
        }
        return true;
    }
    case Kind::Whole: {
        bool ok = false;
        if (f.isUnsigned) {
            const quint64 v = text.toULongLong(&ok);
            const quint64 most = f.width >= 8 ? std::numeric_limits<quint64>::max() : (quint64{1} << (8 * f.width)) - 1;
            if (!ok) return fail(tr("Type a whole number, 0 or more."));
            if (v > most) return fail(tr("This value holds whole numbers from 0 to %1.").arg(most));
            std::memcpy(at, &v, f.width);  // little-endian: the low bytes first
        } else {
            const qint64 v = text.toLongLong(&ok);
            if (!ok) return fail(tr("Type a whole number."));
            if (f.width < 8) {
                const qint64 most = (qint64{1} << (8 * f.width - 1)) - 1;
                if (v < -most - 1 || v > most) return fail(tr("This value holds whole numbers from %1 to %2.").arg(-most - 1).arg(most));
            }
            std::memcpy(at, &v, f.width);
        }
        return true;
    }
    case Kind::Number: {
        bool ok = false;
        const double v = text.toDouble(&ok);
        if (!ok || !std::isfinite(v)) return fail(tr("Type a number."));
        if (f.wide) {
            std::memcpy(at, &v, 8);
        } else {
            const float x = static_cast<float>(v);
            std::memcpy(at, &x, 4);
        }
        return true;
    }
    case Kind::Numbers: {
        QString list = text;
        list.remove(QLatin1Char('(')).remove(QLatin1Char(')'));
        const QStringList parts = list.split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (parts.size() != f.components) return fail(tr("Type %1 numbers separated by commas.").arg(f.components));
        QByteArray bytes;
        for (const QString& part : parts) {
            bool ok = false;
            if (f.wholeComponents) {
                const qint32 v = part.trimmed().toInt(&ok);
                if (!ok) return fail(tr("Type whole numbers here."));
                bytes.append(reinterpret_cast<const char*>(&v), 4);
            } else {
                const double v = part.trimmed().toDouble(&ok);
                if (!ok || !std::isfinite(v)) return fail(tr("Type numbers here."));
                if (f.wide) {
                    bytes.append(reinterpret_cast<const char*>(&v), 8);
                } else {
                    const float x = static_cast<float>(v);
                    bytes.append(reinterpret_cast<const char*>(&x), 4);
                }
            }
        }
        if (bytes.size() != f.length) return fail(tr("MMOD can't change this kind of value."));
        std::memcpy(at, bytes.constData(), bytes.size());
        return true;
    }
    case Kind::Text: {
        // The text with its length in front; every size in front of a value it's part of grows
        // or shrinks with it.
        const QByteArray written = fstringBytes(typed);
        const qint64 delta = written.size() - f.length;
        for (const qint64 sizeAt : f.sizes) {
            if (sizeAt < 0 || sizeAt + 4 > f.offset) return fail(tr("The file changed; open it again."));
            qint32 size = 0;
            std::memcpy(&size, data.constData() + sizeAt, 4);
            if (size + delta < 0 || size + delta > std::numeric_limits<qint32>::max()) return fail(tr("That text is too long."));
        }
        for (const qint64 sizeAt : f.sizes) {
            qint32 size = 0;
            std::memcpy(&size, data.constData() + sizeAt, 4);
            size = static_cast<qint32>(size + delta);
            std::memcpy(data.data() + sizeAt, &size, 4);
        }
        data.replace(f.offset, f.length, written);
        return true;
    }
    case Kind::Other: break;
    }
    return fail(tr("MMOD can't change this kind of value."));
}

}  // namespace

QString save_format_name(SaveFormat format) {
    switch (format) {
    case SaveFormat::Json: return tr("JSON");
    case SaveFormat::Settings: return tr("Settings (key = value)");
    case SaveFormat::GodotBinary: return tr("Godot values");
    case SaveFormat::UnrealSave: return tr("Unreal save");
    case SaveFormat::None: break;
    }
    return tr("No named values");
}

SaveFields read_save_fields(const QByteArray& data, int maxFields) {
    SaveFields out;
    if (data.isEmpty()) return out;
    if (data.startsWith("GVAS")) {
        SaveFields unreal;
        if (GvasReader(data, unreal, maxFields).readAll()) return unreal;
        return out;
    }
    // Godot's binary values: Godot 4 first, then 3 (their type numbers differ).
    for (const int version : {4, 3}) {
        SaveFields godot;
        if (readGodot(data, version, godot, maxFields) && !godot.fields.isEmpty()) return godot;
    }
    qint64 begin = data.startsWith("\xEF\xBB\xBF") ? 3 : 0;  // UTF-8's byte order mark
    qint64 first = begin;
    while (first < data.size() && isSpace(data[first])) ++first;
    if (first < data.size() && (data[first] == '{' || data[first] == '[')) {
        SaveFields json;
        if (JsonReader(data, begin, data.size(), json, maxFields).readAll(QString())) {
            json.format = SaveFormat::Json;
            return json;
        }
    }
    SaveFields settings;
    if (readSettings(data, begin, settings, maxFields)) {
        settings.format = SaveFormat::Settings;
        return settings;
    }
    return out;
}

bool set_save_field(QByteArray& data, const SaveFields& fields, int index, const QString& typed, QString* error) {
    auto fail = [error](const QString& why) {
        if (error) *error = why;
        return false;
    };
    if (index < 0 || index >= fields.fields.size()) return fail(tr("There's no such value."));
    const SaveField& f = fields.fields[index];
    if (!f.editable) return fail(tr("MMOD can't change this kind of value."));
    if (f.offset < 0 || f.offset + f.length > data.size()) return fail(tr("The file changed; open it again."));
    const QString text = f.kind == Kind::Text || f.kind == Kind::Other ? typed : typed.trimmed();

    if (fields.format == SaveFormat::GodotBinary) {
        char* at = data.data() + f.offset;
        switch (f.kind) {
        case Kind::TrueFalse: {
            bool on = false;
            if (!parseTrueFalse(text, &on)) return fail(tr("Type true or false."));
            const quint32 v = on ? 1 : 0;
            std::memcpy(at, &v, 4);
            return true;
        }
        case Kind::Whole: {
            bool ok = false;
            const qint64 v = text.toLongLong(&ok);
            if (!ok) return fail(tr("Type a whole number."));
            if (f.wide) {
                std::memcpy(at, &v, 8);
            } else {
                if (v < std::numeric_limits<qint32>::min() || v > std::numeric_limits<qint32>::max()) {
                    return fail(tr("This value holds whole numbers from -2147483648 to 2147483647."));
                }
                const qint32 x = static_cast<qint32>(v);
                std::memcpy(at, &x, 4);
            }
            return true;
        }
        case Kind::Number: {
            bool ok = false;
            const double v = text.toDouble(&ok);
            if (!ok || !std::isfinite(v)) return fail(tr("Type a number."));
            if (f.wide) {
                std::memcpy(at, &v, 8);
            } else {
                const float x = static_cast<float>(v);
                std::memcpy(at, &x, 4);
            }
            return true;
        }
        case Kind::Numbers: {
            QString list = text;
            list.remove(QLatin1Char('(')).remove(QLatin1Char(')'));
            const QStringList parts = list.split(QLatin1Char(','), Qt::SkipEmptyParts);
            if (parts.size() != f.components) return fail(tr("Type %1 numbers separated by commas.").arg(f.components));
            for (int i = 0; i < parts.size(); ++i) {
                bool ok = false;
                if (f.wholeComponents) {
                    const int v = parts[i].trimmed().toInt(&ok);
                    if (!ok) return fail(tr("Type whole numbers here."));
                    std::memcpy(at + i * 4, &v, 4);
                } else {
                    const double v = parts[i].trimmed().toDouble(&ok);
                    if (!ok || !std::isfinite(v)) return fail(tr("Type numbers here."));
                    if (f.wide) {
                        std::memcpy(at + i * 8, &v, 8);
                    } else {
                        const float x = static_cast<float>(v);
                        std::memcpy(at + i * 4, &x, 4);
                    }
                }
            }
            return true;
        }
        case Kind::Text: {
            // Its length, the text, then zeros to a multiple of 4; the record's length in front
            // of it changes by as much.
            const QByteArray utf8 = typed.toUtf8();
            QByteArray payload(4, '\0');
            const quint32 n = static_cast<quint32>(utf8.size());
            std::memcpy(payload.data(), &n, 4);
            payload += utf8;
            payload += QByteArray((4 - utf8.size() % 4) % 4, '\0');
            const qint64 delta = payload.size() - f.length;
            quint32 record = 0;
            if (f.record < 0 || f.record + 4 > data.size()) return fail(tr("The file changed; open it again."));
            std::memcpy(&record, data.constData() + f.record, 4);
            const qint64 now = static_cast<qint64>(record) + delta;
            if (now < 0 || now > std::numeric_limits<qint32>::max()) return fail(tr("That text is too long."));
            data.replace(f.offset, f.length, payload);
            const quint32 updated = static_cast<quint32>(now);
            std::memcpy(data.data() + f.record, &updated, 4);
            return true;
        }
        case Kind::Other: break;
        }
        return fail(tr("MMOD can't change this kind of value."));
    }

    if (fields.format == SaveFormat::UnrealSave) return setUnrealField(data, f, typed, text, error);

    // JSON and settings: the value's text in the file.
    QByteArray written;
    switch (f.kind) {
    case Kind::TrueFalse: {
        bool on = false;
        if (!parseTrueFalse(text, &on)) return fail(tr("Type true or false."));
        written = on ? "true" : "false";
        break;
    }
    case Kind::Whole: {
        bool whole = false;
        if (!isJsonNumber(text.toLatin1(), &whole) || !whole) {
            return fail(tr("This is a whole number in the save; type one without decimals (the game may not "
                           "read a decimal here)."));
        }
        written = text.toLatin1();
        break;
    }
    case Kind::Number: {
        bool ok = false;
        const double v = text.toDouble(&ok);
        if (!ok || !std::isfinite(v)) return fail(tr("Type a number."));
        written = isJsonNumber(text.toLatin1(), nullptr) ? text.toLatin1() : shortest(v, false).toLatin1();
        break;
    }
    case Kind::Text: {
        if (fields.format == SaveFormat::Json) {
            written = jsonQuote(typed);
        } else {
            written = "\"";
            for (const char c : typed.toUtf8()) {
                if (c == '"' || c == '\\') written += '\\';
                if (c == '\n') {
                    written += "\\n";
                    continue;
                }
                written += c;
            }
            written += '"';
        }
        break;
    }
    case Kind::Other:
        if (typed.contains(QLatin1Char('\n'))) return fail(tr("Type the value on one line."));
        written = typed.toUtf8();
        break;
    case Kind::Numbers: return fail(tr("MMOD can't change this kind of value."));
    }
    data.replace(f.offset, f.length, written);
    return true;
}

}  // namespace mmod::app
