#include "cheat_table.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QXmlStreamReader>

#include <optional>

namespace mmod::app {
namespace {

std::optional<qint64> hexNumber(QString text) {
    text = text.trimmed();
    bool negative = false;
    if (text.startsWith(QLatin1Char('-'))) {
        negative = true;
        text = text.mid(1).trimmed();
    } else if (text.startsWith(QLatin1Char('+'))) {
        text = text.mid(1).trimmed();
    }
    if (text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) text = text.mid(2);
    if (text.isEmpty()) return std::nullopt;
    bool ok = false;
    const qint64 value = static_cast<qint64>(text.toULongLong(&ok, 16));
    if (!ok) return std::nullopt;
    return negative ? -value : value;
}

// "Game.exe+10+8", "1F2A3B4C", "pPlayer", "pPlayer+10": a name (module or symbol) or nothing, plus
// a sum of hex numbers.
bool parseBase(const QString& text, QString* name, quint64* offset) {
    static const QRegularExpression terms(QStringLiteral(R"(([+-])\s*([^+-]+))"));
    QString t = text.trimmed();
    if (t.isEmpty() || t.contains(QLatin1Char('[')) || t.contains(QLatin1Char(']')) || t.contains(QLatin1Char('*'))) {
        return false;
    }
    // The first term: a number or a name.
    int end = 0;
    while (end < t.size() && t[end] != QLatin1Char('+') && t[end] != QLatin1Char('-')) ++end;
    // Module names may contain '-' ("Game-Win64-Shipping.exe"): take everything up to the last
    // '.exe' / '.dll' if there is one.
    for (const auto* extension : {".exe", ".dll"}) {
        const int at = t.lastIndexOf(QLatin1String(extension), -1, Qt::CaseInsensitive);
        if (at >= 0 && at + 4 > end) end = at + 4;
    }
    const QString first = t.left(end).trimmed();
    if (first.isEmpty()) return false;
    qint64 sum = 0;
    if (const auto number = hexNumber(first); number && !first.contains(QLatin1Char('.'))) {
        name->clear();
        sum = *number;
    } else {
        static const QRegularExpression nameChars(QStringLiteral(R"(^[A-Za-z0-9_.\- ]+$)"));
        if (!nameChars.match(first).hasMatch()) return false;
        *name = first;
    }
    const QString rest = t.mid(end);
    int consumed = 0;
    auto it = terms.globalMatch(rest);
    while (it.hasNext()) {
        const auto m = it.next();
        if (m.capturedStart() != consumed) return false;
        const auto number = hexNumber(m.captured(2));
        if (!number) return false;
        sum += m.captured(1) == QLatin1String("-") ? -*number : *number;
        consumed = m.capturedEnd();
    }
    if (consumed != rest.size()) return false;
    *offset = static_cast<quint64>(sum);
    return true;
}

// "[[X]+a]+b" -> base X, chain a, b.
bool parseExpression(QString text, QString* name, quint64* offset, QList<qint64>* chain) {
    text = text.trimmed();
    if (!text.startsWith(QLatin1Char('['))) return parseBase(text, name, offset);
    int depth = 0;
    int close = -1;
    for (int i = 0; i < text.size(); ++i) {
        if (text[i] == QLatin1Char('[')) ++depth;
        if (text[i] == QLatin1Char(']') && --depth == 0) {
            close = i;
            break;
        }
    }
    if (close < 0) return false;
    if (!parseExpression(text.mid(1, close - 1), name, offset, chain)) return false;
    const QString rest = text.mid(close + 1).trimmed();
    qint64 add = 0;
    if (!rest.isEmpty()) {
        if (!rest.startsWith(QLatin1Char('+')) && !rest.startsWith(QLatin1Char('-'))) return false;
        const auto number = hexNumber(rest);
        if (!number) return false;
        add = *number;
    }
    chain->append(add);
    return true;
}

QString unquote(QString text) {
    text = text.trimmed();
    if (text.size() >= 2 && text.startsWith(QLatin1Char('"')) && text.endsWith(QLatin1Char('"'))) {
        text = text.mid(1, text.size() - 2);
    }
    return text;
}

// One <CheatEntry>, as read.
struct Entry {
    QHash<QString, QString> fields;  // simple child elements: Description, VariableType, Address, ...
    QStringList offsets;             // <Offsets><Offset>, as listed (last applied first)
    QString script;                  // <AssemblerScript>
    bool hotkeys = false;
    QList<Entry> children;
};

void readEntries(QXmlStreamReader& xml, QList<Entry>* out);

void readEntry(QXmlStreamReader& xml, Entry* entry) {
    while (xml.readNextStartElement()) {
        const QString name = xml.name().toString();
        if (name == QLatin1String("CheatEntries")) {
            readEntries(xml, &entry->children);
        } else if (name == QLatin1String("Offsets")) {
            while (xml.readNextStartElement()) {
                if (xml.name() == QLatin1String("Offset")) {
                    entry->offsets.append(xml.readElementText().trimmed());
                } else {
                    xml.skipCurrentElement();
                }
            }
        } else if (name == QLatin1String("AssemblerScript")) {
            entry->script = xml.readElementText();
        } else if (name == QLatin1String("Hotkeys")) {
            entry->hotkeys = true;
            xml.skipCurrentElement();
        } else if (name == QLatin1String("LastState") || name == QLatin1String("Options")) {
            xml.skipCurrentElement();
        } else {
            entry->fields.insert(name, xml.readElementText(QXmlStreamReader::IncludeChildElements));
        }
    }
}

void readEntries(QXmlStreamReader& xml, QList<Entry>* out) {
    while (xml.readNextStartElement()) {
        if (xml.name() == QLatin1String("CheatEntry")) {
            Entry entry;
            readEntry(xml, &entry);
            out->append(entry);
        } else {
            xml.skipCurrentElement();
        }
    }
}

struct TypeInfo {
    bool ok = false;
    mmod::ValueType type = mmod::ValueType::Int32;
    int length = 4;
    QString note;
};

TypeInfo valueType(const Entry& e) {
    const QString t = e.fields.value(QStringLiteral("VariableType")).trimmed();
    const auto number = [&](const char* field, int fallback) {
        bool ok = false;
        const int v = e.fields.value(QLatin1String(field)).trimmed().toInt(&ok);
        return ok && v > 0 ? v : fallback;
    };
    TypeInfo info;
    info.ok = true;
    if (t == QLatin1String("Byte")) {
        info.type = mmod::ValueType::Int8, info.length = 1;
    } else if (t == QLatin1String("2 Bytes")) {
        info.type = mmod::ValueType::Int16, info.length = 2;
    } else if (t == QLatin1String("4 Bytes")) {
        info.type = mmod::ValueType::Int32, info.length = 4;
    } else if (t == QLatin1String("8 Bytes")) {
        info.type = mmod::ValueType::Int64, info.length = 8;
    } else if (t == QLatin1String("Float")) {
        info.type = mmod::ValueType::Float, info.length = 4;
    } else if (t == QLatin1String("Double")) {
        info.type = mmod::ValueType::Double, info.length = 8;
    } else if (t == QLatin1String("String")) {
        const bool unicode = e.fields.value(QStringLiteral("Unicode")).trimmed() == QLatin1String("1");
        info.type = unicode ? mmod::ValueType::Text16 : mmod::ValueType::Text;
        info.length = number("Length", 16) * (unicode ? 2 : 1);
    } else if (t == QLatin1String("Array of byte")) {
        info.type = mmod::ValueType::Bytes, info.length = number("ByteLength", 8);
    } else if (t == QLatin1String("Binary")) {
        info.type = mmod::ValueType::Int8, info.length = 1;
        info.note = QObject::tr("shown as a whole byte (Cheat Engine showed some of its bits)");
    } else if (t == QLatin1String("Pointer")) {
        info.type = mmod::ValueType::Int64, info.length = 8;
        info.note = QObject::tr("a pointer, shown as an 8-byte number");
    } else {
        info.ok = false;  // Custom types and anything unknown
    }
    return info;
}

void convert(const QList<Entry>& entries, const QString& group, CheatTableImport* out) {
    for (const Entry& e : entries) {
        QString description = unquote(e.fields.value(QStringLiteral("Description")));
        if (description.isEmpty()) description = QObject::tr("(no description)");
        const QString full = group.isEmpty() ? description : group + QStringLiteral(" / ") + description;
        const QString type = e.fields.value(QStringLiteral("VariableType")).trimmed();
        const bool header = e.fields.value(QStringLiteral("GroupHeader")).trimmed() == QLatin1String("1");
        if (e.hotkeys) out->notes.append(QObject::tr("%1: its hotkeys weren't brought over.").arg(full));

        if (type == QLatin1String("Auto Assembler Script")) {
            // Script names must be unique (tables often repeat "Enable"): number the repeats.
            QString name = full;
            for (int n = 2;; ++n) {
                bool taken = false;
                for (const auto& s : out->scripts) taken = taken || s.name.compare(name, Qt::CaseInsensitive) == 0;
                if (!taken) break;
                name = QStringLiteral("%1 (%2)").arg(full).arg(n);
            }
            out->scripts.append({name, e.script});
            if (e.script.contains(QLatin1String("{$lua}"), Qt::CaseInsensitive)) {
                out->notes.append(QObject::tr("%1: this script has Cheat Engine Lua in it ({$lua}), which MMOD doesn't "
                                              "run, so switching it on will stop with an error.").arg(full));
            }
        } else if (!header && !e.fields.value(QStringLiteral("Address")).trimmed().isEmpty()) {
            const TypeInfo info = valueType(e);
            AddressEntry entry;
            if (!info.ok) {
                out->skipped.append(QObject::tr("%1: its type (%2) is Cheat Engine code, which MMOD doesn't run.")
                                        .arg(full, type.isEmpty() ? QObject::tr("unknown") : type));
            } else if (!parseCheatEngineAddress(e.fields.value(QStringLiteral("Address")), e.offsets, &entry.module,
                                                &entry.offset, &entry.offsets)) {
                out->skipped.append(QObject::tr("%1: its address (%2) is a calculation MMOD can't follow.")
                                        .arg(full, e.fields.value(QStringLiteral("Address")).trimmed()));
            } else {
                entry.description = full;
                entry.type = info.type;
                entry.length = info.length;
                out->entries.append(entry);
                if (!info.note.isEmpty()) out->notes.append(full + QStringLiteral(": ") + info.note + QLatin1Char('.'));
            }
        }
        convert(e.children, full, out);
    }
}

}  // namespace

bool parseCheatEngineAddress(const QString& address, const QStringList& offsetsLastFirst, QString* module,
                             quint64* offset, QList<qint64>* chain) {
    QString name;
    quint64 base = 0;
    QList<qint64> steps;
    QString text = address;
    text.remove(QLatin1Char('"'));
    if (!parseExpression(text, &name, &base, &steps)) return false;
    for (auto it = offsetsLastFirst.crbegin(); it != offsetsLastFirst.crend(); ++it) {
        const auto number = hexNumber(*it);
        if (!number) return false;
        steps.append(*number);
    }
    *module = name;
    *offset = base;
    *chain = steps;
    return true;
}

bool readCheatTable(const QByteArray& xml, CheatTableImport* out, QString* error) {
    QXmlStreamReader reader(xml);
    if (!reader.readNextStartElement() || reader.name() != QLatin1String("CheatTable")) {
        *error = QObject::tr("This isn't a Cheat Engine table.");
        return false;
    }
    QList<Entry> entries;
    while (reader.readNextStartElement()) {
        const QString name = reader.name().toString();
        if (name == QLatin1String("CheatEntries")) {
            readEntries(reader, &entries);
        } else {
            if (name == QLatin1String("LuaScript")) {
                if (!reader.readElementText().trimmed().isEmpty()) {
                    out->skipped.append(QObject::tr("The table's Lua script: it's written for Cheat Engine and isn't run."));
                }
                continue;
            }
            if (name == QLatin1String("Structures")) {
                out->skipped.append(QObject::tr("The table's structures (rebuild them in the Dissect tab)."));
            }
            reader.skipCurrentElement();
        }
    }
    if (reader.hasError()) {
        *error = QObject::tr("The table's XML is damaged (line %1: %2).")
                     .arg(reader.lineNumber())
                     .arg(reader.errorString());
        return false;
    }
    convert(entries, QString(), out);
    return true;
}

}  // namespace mmod::app
