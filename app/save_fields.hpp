#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

namespace mmod::app {

// The named values in a save file that has structure, each with where its value is in the file,
// so a change rewrites only that value and leaves the rest of the file exactly as it was (key
// order, spacing, comments). Files only; nothing runs.
enum class SaveFormat {
    None,         // no structure MMOD knows: the hex view only
    Json,         // JSON (many Unity and Godot games)
    Settings,     // key=value text: Godot ConfigFile (.cfg) and text resources (.tres), INI files
    GodotBinary,  // Godot's own binary values (FileAccess.store_var), Godot 3 or 4
    UnrealSave,   // Unreal's own saves (.sav, "GVAS"): a SaveGame's properties
};

struct SaveField {
    enum class Kind {
        Whole,      // a whole number
        Number,     // a number with decimals
        Text,       // text
        TrueFalse,  // true/false
        Numbers,    // a fixed group of numbers (a Godot vector or colour): "1, 2, 3"
        Other,      // anything else, written as typed (settings files only)
    };
    QString path;   // e.g. player.gold, items[2].name, [Audio] master_volume
    Kind kind = Kind::Other;
    QString value;  // as shown
    bool editable = true;
    qint64 offset = 0;  // the value's bytes in the file
    qint64 length = 0;
    // Godot binary values: what the bytes are.
    int godotType = 0;      // Godot's own type number
    bool wide = false;      // 64-bit number
    int components = 0;     // Numbers: how many
    bool wholeComponents = false;
    qint64 record = -1;     // the length in front of the value this one is part of
    // Unreal saves: a whole number's bytes, a true/false kept as one bit of a byte (0: the whole
    // byte), and the sizes in front of the values this one is part of (each grows with its text).
    int width = 0;
    bool isUnsigned = false;
    quint8 bit = 0;
    QVector<qint64> sizes;
};

struct SaveFields {
    SaveFormat format = SaveFormat::None;
    QVector<SaveField> fields;
    bool truncated = false;  // stopped at the most MMOD shows
    int godotVersion = 0;    // GodotBinary: 3 or 4
};

// Reads the named values of a save (by what's in it, not its file name). Stops at maxFields.
SaveFields read_save_fields(const QByteArray& data, int maxFields = 20000);

// Changes one value: `text` as the user typed it (a number for a number, any text for text,
// true/false, "1, 2, 3" for a group of numbers). The file's other bytes stay as they were; the
// fields' offsets after it may move, so read the fields again afterwards.
bool set_save_field(QByteArray& data, const SaveFields& fields, int index, const QString& text, QString* error);

QString save_format_name(SaveFormat format);

}  // namespace mmod::app
