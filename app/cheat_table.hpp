#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include "address_list.hpp"

namespace mmod::app {

// What came out of a Cheat Engine table (.CT file).
struct CheatTableImport {
    QList<AddressEntry> entries;  // values and pointers, in table order (groups as "Group / Name")
    struct Script {
        QString name;
        QString text;  // Auto Assembler, with its [ENABLE] / [DISABLE] parts
    };
    QList<Script> scripts;  // Auto Assembler scripts (never switched on by opening the table)
    QStringList skipped;    // what wasn't brought over, and why, for people
    QStringList notes;      // things that came over but may need attention
};

// Reads a .CT file's text (XML). Nothing in the table is run: Auto Assembler scripts come over
// switched off, and Cheat Engine's Lua (the table's script, custom types) isn't brought over.
// False with *error if it isn't a Cheat Engine table.
bool readCheatTable(const QByteArray& xml, CheatTableImport* out, QString* error);

// "[[Game.exe+10]+1D8]+38" or "Game.exe+10" with Cheat Engine's offset list (last offset first)
// as an MMOD address: module (or symbol) + offset and a pointer chain. False if it's an
// expression MMOD can't follow (calculations, symbols inside offsets).
bool parseCheatEngineAddress(const QString& address, const QStringList& offsetsLastFirst, QString* module,
                             quint64* offset, QList<qint64>* chain);

}  // namespace mmod::app
