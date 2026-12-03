#include "address_list.hpp"
#include "value_graph.hpp"

#include <QApplication>
#include <QClipboard>
#include <QJsonDocument>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "format.hpp"
#include "theme.hpp"

namespace mmod::app {
namespace {

const mmod::ValueType kAllTypes[] = {
    mmod::ValueType::Int8,  mmod::ValueType::Int16, mmod::ValueType::Int32,
    mmod::ValueType::Int64, mmod::ValueType::Float, mmod::ValueType::Double,
    mmod::ValueType::Text,  mmod::ValueType::Text16, mmod::ValueType::Bytes, mmod::ValueType::Bool,
};

QByteArray toByteArray(const std::vector<std::byte>& bytes) {
    return QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
}

std::vector<std::byte> toBytes(const QByteArray& array) {
    const auto* p = reinterpret_cast<const std::byte*>(array.constData());
    return {p, p + array.size()};
}

// Default length when switching an entry to text or bytes.
int defaultLength(mmod::ValueType type, int previous) {
    if (const auto size = mmod::fixed_size(type)) return static_cast<int>(size);
    return previous > 8 ? previous : 16;
}

}  // namespace

// ---- Helpers ----------------------------------------------------------------------------

mmod::PointerPath AddressEntry::path() const {
    mmod::PointerPath p;
    p.module = module.toStdWString();
    p.base = static_cast<mmod::Address>(offset);
    p.offsets.assign(offsets.begin(), offsets.end());
    p.signature = signature.toStdString();
    return p;
}

void AddressEntry::setPath(const mmod::PointerPath& p) {
    module = QString::fromStdWString(p.module);
    offset = p.base;
    offsets = QList<qint64>(p.offsets.begin(), p.offsets.end());
    signature = QString::fromStdString(p.signature);
}

QString addressText(const AddressEntry& entry) {
    QString text = entry.module.isEmpty() ? formatAddress(entry.offset)
                                          : formatModuleOffset(entry.module, entry.offset);
    for (const qint64 o : entry.offsets) {
        text += QStringLiteral(" → ");
        text += o < 0 ? QStringLiteral("-") + QString::number(-o, 16).toUpper() : QString::number(o, 16).toUpper();
    }
    return text;
}

bool parseAddressText(const QString& text, QString* module, quint64* offset, QList<qint64>* offsets) {
    // Split off a pointer chain: "base → 1D8 → 38" (or "->").
    QString normalized = text;
    normalized.replace(QStringLiteral("->"), QStringLiteral("→"));
    QStringList parts = normalized.split(QChar(0x2192));
    QList<qint64> chain;
    for (int i = 1; i < parts.size(); ++i) {
        QString part = parts[i].trimmed();
        const bool negative = part.startsWith(QLatin1Char('-'));
        if (negative || part.startsWith(QLatin1Char('+'))) part = part.mid(1).trimmed();
        if (part.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) part = part.mid(2);
        bool ok = false;
        const qint64 value = part.toLongLong(&ok, 16);
        if (!ok || part.isEmpty()) return false;
        chain.append(negative ? -value : value);
    }
    if (!chain.isEmpty() && !offsets) return false;

    const QString trimmed = parts.first().trimmed();
    QString mod;
    QString number = trimmed;
    if (const int plus = trimmed.lastIndexOf(QLatin1Char('+')); plus >= 0) {
        mod = trimmed.left(plus).trimmed();
        number = trimmed.mid(plus + 1).trimmed();
        if (mod.isEmpty()) return false;
    }
    if (number.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) number = number.mid(2);
    bool ok = false;
    const quint64 value = number.toULongLong(&ok, 16);
    if (!ok || number.isEmpty()) return false;
    *module = mod;
    *offset = value;
    if (offsets) *offsets = chain;
    return true;
}

QString typeLabel(mmod::ValueType type, int length) {
    switch (type) {
        case mmod::ValueType::Int8: return QObject::tr("Byte");
        case mmod::ValueType::Int16: return QObject::tr("2 Bytes");
        case mmod::ValueType::Int32: return QObject::tr("4 Bytes");
        case mmod::ValueType::Int64: return QObject::tr("8 Bytes");
        case mmod::ValueType::Float: return QObject::tr("Float");
        case mmod::ValueType::Double: return QObject::tr("Double");
        case mmod::ValueType::Text: return QObject::tr("Text[%1]").arg(length);
        case mmod::ValueType::Text16: return QObject::tr("Text16[%1]").arg(length / 2);
        case mmod::ValueType::Bytes: return QObject::tr("Bytes[%1]").arg(length);
        case mmod::ValueType::Bool: return QObject::tr("True/false");
    }
    return {};
}

// ---- AddressListModel -------------------------------------------------------------------

AddressListModel::AddressListModel(QObject* parent) : QAbstractTableModel(parent) {}

void AddressListModel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    for (auto& value : current_) value.clear();
    refresh();
    if (!entries_.isEmpty()) {
        emit dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1));
    }
}

int AddressListModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(entries_.size());
}

int AddressListModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant AddressListModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    switch (section) {
        case FreezeColumn: return tr("Freeze");
        case DescriptionColumn: return tr("Description");
        case AddressColumn: return tr("Address");
        case TypeColumn: return tr("Type");
        case ValueColumn: return tr("Value");
        default: return {};
    }
}

QVariant AddressListModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= entries_.size()) return {};
    const AddressEntry& e = entries_.at(index.row());
    const QByteArray& current = current_.at(index.row());

    switch (index.column()) {
        case FreezeColumn:
            if (role == Qt::CheckStateRole) return e.frozen ? Qt::Checked : Qt::Unchecked;
            if (role == Qt::ToolTipRole) return tr("Freeze: keep writing this value back");
            break;
        case DescriptionColumn:
            if (role == Qt::DisplayRole || role == Qt::EditRole || role == Qt::ToolTipRole) return e.description;
            break;
        case AddressColumn:
            if (role == Qt::DisplayRole && (!e.backups.isEmpty() || !e.signature.isEmpty())) {
                QString text = addressText(e);
                if (!e.backups.isEmpty()) text = tr("%1 (+%n backup(s))", nullptr, static_cast<int>(e.backups.size())).arg(text);
                if (!e.signature.isEmpty()) text += tr(" (survives updates)");
                return text;
            }
            if (role == Qt::DisplayRole || role == Qt::EditRole) return addressText(e);
            if (role == Qt::ForegroundRole && !e.module.isEmpty()) {
                return staticAddressColor(QApplication::palette());
            }
            if (role == Qt::ToolTipRole) {
                const auto at = resolve(e);
                if (e.isPointer()) {
                    return at ? tr("%1\nPointer: currently points to %2").arg(addressText(e), formatAddress(*at))
                              : tr("Pointer: can't be followed right now (not attached, or a pointer on the way is null)");
                }
                if (!e.module.isEmpty()) {
                    return at ? tr("%1 is loaded here: %2").arg(e.module, formatAddress(*at))
                              : tr("%1 isn't loaded").arg(e.module);
                }
            }
            break;
        case TypeColumn:
            if (role == Qt::DisplayRole) return typeLabel(e.type, e.length);
            break;
        case ValueColumn:
            if (role == Qt::DisplayRole || role == Qt::EditRole) {
                if (!process_) return QStringLiteral("—");
                if (current.isEmpty()) return QStringLiteral("??");
                if (e.type == mmod::ValueType::Bool) {
                    return mmod::bool_in_byte(static_cast<std::uint8_t>(current.at(0)), e.bitMask) ? QStringLiteral("true")
                                                                                                 : QStringLiteral("false");
                }
                return QString::fromStdString(mmod::format_value(e.type, toBytes(current)));
            }
            // True/false: a tick box to switch it.
            if (role == Qt::CheckStateRole && e.type == mmod::ValueType::Bool && process_ && !current.isEmpty()) {
                return mmod::bool_in_byte(static_cast<std::uint8_t>(current.at(0)), e.bitMask) ? Qt::Checked : Qt::Unchecked;
            }
            if (role == Qt::ToolTipRole) {
                return e.type == mmod::ValueType::Bool ? tr("Tick or untick to switch it") : tr("Double-click to change the value");
            }
            break;
        default: break;
    }
    return {};
}

Qt::ItemFlags AddressListModel::flags(const QModelIndex& index) const {
    if (!index.isValid()) return Qt::NoItemFlags;
    Qt::ItemFlags f = Qt::ItemIsSelectable | Qt::ItemIsEnabled;
    switch (index.column()) {
        case FreezeColumn: return f | Qt::ItemIsUserCheckable;
        case DescriptionColumn:
        case AddressColumn: return f | Qt::ItemIsEditable;
        case ValueColumn:
            if (entries_.at(index.row()).type == mmod::ValueType::Bool) return f | Qt::ItemIsEditable | Qt::ItemIsUserCheckable;
            return f | Qt::ItemIsEditable;
        default: return f;
    }
}

bool AddressListModel::setData(const QModelIndex& index, const QVariant& value, int role) {
    if (!index.isValid() || index.row() >= entries_.size()) return false;
    const int row = index.row();
    AddressEntry& e = entries_[row];

    if (index.column() == FreezeColumn && role == Qt::CheckStateRole) {
        const bool freeze = value.toInt() == Qt::Checked;
        if (freeze) {
            if (current_.at(row).isEmpty()) {
                emit errorMessage(tr("Can't freeze %1: its value can't be read right now.")
                                      .arg(addressText(e)));
                return false;
            }
            e.frozenBytes = current_.at(row);
            if (e.type == mmod::ValueType::Bool) {  // kept as true or false (its bits only, see applyFreezes)
                e.frozenBytes = QByteArray(1, mmod::bool_in_byte(static_cast<std::uint8_t>(e.frozenBytes.at(0)), e.bitMask) ? 1 : 0);
            }
        }
        e.frozen = freeze;
        emit logMessage(freeze ? tr("Froze %1 at %2.").arg(addressText(e), data(this->index(row, ValueColumn), Qt::DisplayRole).toString())
                               : tr("Unfroze %1.").arg(addressText(e)));
        emit dataChanged(index, index, {Qt::CheckStateRole});
        changed();
        return true;
    }
    // A true/false value's tick box: written like typing true or false.
    if (index.column() == ValueColumn && role == Qt::CheckStateRole && e.type == mmod::ValueType::Bool) {
        return setData(index, value.toInt() == Qt::Checked ? QStringLiteral("true") : QStringLiteral("false"), Qt::EditRole);
    }
    if (role != Qt::EditRole) return false;

    switch (index.column()) {
        case DescriptionColumn:
            e.description = value.toString();
            break;
        case AddressColumn: {
            QString module;
            quint64 offset = 0;
            QList<qint64> offsets;
            if (!parseAddressText(value.toString(), &module, &offset, &offsets)) {
                emit errorMessage(tr("'%1' isn't an address. Use hex like 1F2A3B4C, Module.exe+1A2B, "
                                     "or a pointer like Module.exe+1A2B → 30 → 8.")
                                      .arg(value.toString()));
                return false;
            }
            // A different start: its code signature (if any) was for the old one.
            if (module != e.module || offset != e.offset) e.signature.clear();
            e.module = module;
            e.offset = offset;
            e.offsets = offsets;
            current_[row].clear();
            refresh();
            break;
        }
        case ValueColumn: {
            if (!process_) {
                emit errorMessage(tr("Attach to the game first."));
                return false;
            }
            const auto at = resolve(e);
            if (!at) {
                emit errorMessage(e.isPointer()
                                      ? tr("The pointer can't be followed right now, so there's nothing to write to.")
                                      : tr("%1 isn't loaded, so there's nothing to write to.").arg(e.module));
                return false;
            }
            mmod::ParsedValue parsed;
            try {
                parsed = mmod::parse_value(e.type, value.toString().toStdString());
            } catch (const std::invalid_argument& error) {
                emit errorMessage(QString::fromUtf8(error.what()));
                return false;
            }
            if (parsed.has_wildcards()) {
                emit errorMessage(tr("Wildcards (??) can't be written."));
                return false;
            }
            bool written = false;
            if (e.type == mmod::ValueType::Bool && e.bitMask) {
                // Only its bits: the rest of the byte is other values.
                const auto byte = process_->read<std::uint8_t>(*at);
                written = byte && process_->write(*at, mmod::set_bool_in_byte(*byte, e.bitMask, parsed.integer != 0));
            } else {
                written = process_->write(*at, parsed.bytes.data(), parsed.bytes.size());
            }
            if (!written) {
                emit errorMessage(tr("Could not write to %1.").arg(formatAddress(*at)));
                return false;
            }
            const int oldLength = e.length;
            e.length = static_cast<int>(parsed.bytes.size());
            if (e.frozen) e.frozenBytes = toByteArray(parsed.bytes);
            emit logMessage(tr("Wrote %1 to %2.").arg(value.toString(), addressText(e)));
            refresh();
            if (oldLength != e.length) {
                emit dataChanged(this->index(row, TypeColumn), this->index(row, TypeColumn));
                changed();
            }
            return true;  // writing a value doesn't change the project itself
        }
        default: return false;
    }
    emit dataChanged(index, index);
    changed();
    return true;
}

bool AddressListModel::removeRows(int row, int count, const QModelIndex& parent) {
    if (parent.isValid() || row < 0 || count <= 0 || row + count > entries_.size()) return false;
    beginRemoveRows(parent, row, row + count - 1);
    entries_.remove(row, count);
    current_.remove(row, count);
    endRemoveRows();
    changed();
    return true;
}

void AddressListModel::addEntry(const AddressEntry& entry) {
    const int row = static_cast<int>(entries_.size());
    beginInsertRows({}, row, row);
    entries_.append(entry);
    current_.append(QByteArray());
    endInsertRows();
    refresh();
    changed();
}

int AddressListModel::addPath(const mmod::PointerPath& path, mmod::ValueType type, int length,
                              const QString& description, const QString& source) {
    AddressEntry e;
    e.setPath(path);
    e.type = type;
    e.length = length;
    e.description = description;
    e.source = source;
    e.foundIn = process_ ? process_->pid() : 0;
    addEntry(e);
    return rowCount() - 1;
}

int AddressListModel::updateSources(const std::function<std::optional<mmod::PointerPath>(const QString&)>& find) {
    int updated = 0;
    for (int row = 0; row < entries_.size(); ++row) {
        AddressEntry& e = entries_[row];
        if (e.source.isEmpty()) continue;
        const auto path = find(e.source);
        if (!path) continue;
        e.foundIn = process_ ? process_->pid() : 0;
        if (*path != e.path()) e.setPath(*path);
        ++updated;
        emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    }
    if (updated) {
        refresh();
        changed();
    }
    return updated;
}

void AddressListModel::setEntries(const QList<AddressEntry>& entries) {
    beginResetModel();
    entries_ = entries;
    current_ = QList<QByteArray>(entries.size());
    endResetModel();
    refresh();
}

void AddressListModel::setType(int row, mmod::ValueType type, int length) {
    if (row < 0 || row >= entries_.size()) return;
    AddressEntry& e = entries_[row];
    e.type = type;
    e.length = length;
    if (type != mmod::ValueType::Bool) e.bitMask = 0;
    e.frozen = false;  // the frozen bytes were for the old type
    e.frozenBytes.clear();
    current_[row].clear();
    refresh();
    emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
    changed();
}

std::optional<mmod::Address> AddressListModel::resolve(const AddressEntry& entry) const {
    if (!process_) return std::nullopt;
    if (!entry.source.isEmpty() && entry.foundIn != process_->pid()) return std::nullopt;
    if (!entry.module.isEmpty() && symbols_ && !modules_.base_of(entry.module.toStdWString())) {
        // Not a module: a symbol a script registered (only while that script is on).
        const auto symbol = symbols_(entry.module);
        if (!symbol) return std::nullopt;
        mmod::PointerPath path = entry.path();
        path.module.clear();
        path.base = *symbol + entry.offset;
        path.signature.clear();
        return mmod::resolve(*process_, modules_, path);
    }
    if (!entry.backups.isEmpty()) {
        return mmod::resolve_agreed(*process_, modules_, entry.path(),
                                    std::vector<mmod::PointerPath>(entry.backups.begin(), entry.backups.end()));
    }
    return mmod::resolve(*process_, modules_, entry.path());
}

void AddressListModel::setBackups(int row, const QList<mmod::PointerPath>& backups) {
    if (row < 0 || row >= entries_.size()) return;
    entries_[row].backups = backups;
    setModified(true);
    emit dataChanged(index(row, 0), index(row, columnCount() - 1));
}

void AddressListModel::setBitMask(int row, quint8 mask) {
    if (row < 0 || row >= entries_.size()) return;
    entries_[row].bitMask = entries_[row].type == mmod::ValueType::Bool ? mask : 0;
    setModified(true);
    emit dataChanged(index(row, 0), index(row, columnCount() - 1));
}

int AddressListModel::addSignatures(int row, QString* error) {
    if (row < 0 || row >= entries_.size() || !process_) return 0;
    AddressEntry& e = entries_[row];
    int made = 0;
    std::string why;
    auto sign = [&](mmod::PointerPath& path) {
        if (path.module.empty() || !path.signature.empty()) return;
        const auto base = modules_.base_of(path.module);
        if (!base) return;
        if (const auto signature = mmod::make_signature(*process_, modules_, *base + path.base, &why)) {
            path.signature = *signature;
            ++made;
        }
    };
    mmod::PointerPath main = e.path();
    sign(main);
    e.setPath(main);
    for (auto& b : e.backups) sign(b);
    if (made == 0 && error) {
        *error = e.module.isEmpty() ? tr("Only chains that start in one of the game's modules (Game.exe+…) can be found by code.")
                                    : QString::fromStdString(why);
    }
    if (made) {
        setModified(true);
        emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    }
    return made;
}

void AddressListModel::refresh() {
    for (int row = 0; row < entries_.size(); ++row) {
        const AddressEntry& e = entries_.at(row);
        QByteArray value;
        if (const auto at = resolve(e); at && e.length > 0) {
            std::vector<std::byte> bytes(static_cast<std::size_t>(e.length));
            if (process_->read(*at, bytes.data(), bytes.size()) == bytes.size()) value = toByteArray(bytes);
        }
        if (value != current_.at(row)) {
            current_[row] = value;
            emit dataChanged(index(row, ValueColumn), index(row, ValueColumn), {Qt::DisplayRole, Qt::CheckStateRole});
        }
    }
}

void AddressListModel::applyFreezes() {
    if (!process_) return;
    for (const AddressEntry& e : entries_) {
        if (!e.frozen || e.frozenBytes.isEmpty()) continue;
        const auto at = resolve(e);
        if (!at) continue;
        if (e.type == mmod::ValueType::Bool && e.bitMask) {
            // Only its bits, and only when they're wrong (the game may change the others meanwhile).
            const auto byte = process_->read<std::uint8_t>(*at);
            const bool want = e.frozenBytes.at(0) != 0;
            if (byte && mmod::bool_in_byte(*byte, e.bitMask) != want) {
                process_->write(*at, mmod::set_bool_in_byte(*byte, e.bitMask, want));
            }
            continue;
        }
        process_->write(*at, e.frozenBytes.constData(), e.frozenBytes.size());
    }
}

void AddressListModel::setModified(bool modified) {
    if (modified_ == modified) return;
    modified_ = modified;
    emit modifiedChanged(modified_);
}

void AddressListModel::changed() {
    setModified(true);
}

QJsonArray AddressListModel::toJson() const {
    QJsonArray array;
    for (const AddressEntry& e : entries_) {
        QJsonObject o;
        o[QStringLiteral("description")] = e.description;
        o[QStringLiteral("address")] = addressText(e);
        o[QStringLiteral("type")] = QString::fromUtf8(mmod::to_string(e.type).data());
        o[QStringLiteral("length")] = e.length;
        if (e.bitMask) o[QStringLiteral("bitMask")] = e.bitMask;
        o[QStringLiteral("frozen")] = e.frozen;
        if (e.frozen) o[QStringLiteral("frozenValue")] = QString::fromLatin1(e.frozenBytes.toHex(' '));
        if (!e.source.isEmpty()) o[QStringLiteral("source")] = e.source;
        if (!e.signature.isEmpty()) o[QStringLiteral("signature")] = e.signature;
        if (!e.backups.isEmpty()) {
            QJsonArray backups;
            for (const auto& p : e.backups) {
                AddressEntry b;
                b.setPath(p);
                if (b.signature.isEmpty()) {
                    backups.append(addressText(b));
                } else {  // with its signature: {"address", "signature"}
                    backups.append(QJsonObject{{QStringLiteral("address"), addressText(b)}, {QStringLiteral("signature"), b.signature}});
                }
            }
            o[QStringLiteral("backups")] = backups;
        }
        array.append(o);
    }
    return array;
}

bool AddressListModel::fromJson(const QJsonArray& array, QString* error) {
    QList<AddressEntry> entries;
    if (!entriesFromJson(array, &entries, error)) return false;
    setEntries(entries);
    return true;
}

namespace {
constexpr auto kShareMarker = "mmod:v1:";
}

QString AddressListModel::shareText(const QList<int>& rows) const {
    const QJsonArray all = toJson();
    QJsonArray chosen;
    QStringList lines;
    lines << tr("# MMOD address list entries. In MMOD: right-click the address list > Paste entries.");
    for (const int row : rows) {
        if (row < 0 || row >= all.size()) continue;
        QJsonObject o = all.at(row).toObject();
        // Shared entries never come in frozen: pasting doesn't change the game.
        o.remove(QStringLiteral("frozen"));
        o.remove(QStringLiteral("frozenValue"));
        chosen.append(o);
        const AddressEntry& e = entries_.at(row);
        lines << QStringLiteral("# %1: %2 (%3)").arg(e.description.isEmpty() ? tr("(no description)") : e.description,
                                                     addressText(e), typeLabel(e.type, e.length));
    }
    const QByteArray json = QJsonDocument(chosen).toJson(QJsonDocument::Compact);
    lines << QString::fromLatin1(kShareMarker) +
                 QString::fromLatin1(json.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    return lines.join(QLatin1Char('\n'));
}

int AddressListModel::pasteShared(const QString& text, QString* error) {
    const QString marker = QString::fromLatin1(kShareMarker);
    for (QString line : text.split(QLatin1Char('\n'))) {
        line = line.trimmed();
        const int at = line.indexOf(marker);
        if (at < 0) continue;
        const QByteArray json = QByteArray::fromBase64(line.mid(at + marker.size()).toLatin1(),
                                                       QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        const QJsonDocument doc = QJsonDocument::fromJson(json);
        if (!doc.isArray()) {
            if (error) *error = tr("The shared entries are damaged (copy the whole mmod:v1: line).");
            return -1;
        }
        QList<AddressEntry> entries;
        QString problem;
        if (!entriesFromJson(doc.array(), &entries, &problem)) {
            if (error) *error = problem;
            return -1;
        }
        for (auto& e : entries) {
            e.frozen = false;
            e.frozenBytes.clear();
            addEntry(e);
        }
        return static_cast<int>(entries.size());
    }
    if (error) *error = tr("There are no MMOD entries in the clipboard (they start with mmod:v1:).");
    return -1;
}

bool AddressListModel::entriesFromJson(const QJsonArray& array, QList<AddressEntry>* out, QString* error) {
    QList<AddressEntry>& entries = *out;
    for (int i = 0; i < array.size(); ++i) {
        const QJsonObject o = array.at(i).toObject();
        AddressEntry e;
        e.description = o.value(QStringLiteral("description")).toString();
        if (!parseAddressText(o.value(QStringLiteral("address")).toString(), &e.module, &e.offset, &e.offsets)) {
            *error = tr("Entry %1 has an unreadable address.").arg(i + 1);
            return false;
        }
        const auto type = mmod::value_type_from_string(
            o.value(QStringLiteral("type")).toString().toStdString());
        if (!type) {
            *error = tr("Entry %1 has an unknown type.").arg(i + 1);
            return false;
        }
        e.type = *type;
        e.length = o.value(QStringLiteral("length")).toInt(defaultLength(e.type, 16));
        if (const auto size = mmod::fixed_size(e.type)) e.length = static_cast<int>(size);
        if (e.length <= 0 || e.length > 4096) {
            *error = tr("Entry %1 has an unusable length.").arg(i + 1);
            return false;
        }
        if (e.type == mmod::ValueType::Bool) e.bitMask = static_cast<quint8>(o.value(QStringLiteral("bitMask")).toInt(0) & 0xFF);
        e.frozenBytes = QByteArray::fromHex(o.value(QStringLiteral("frozenValue")).toString().toLatin1());
        e.frozen = o.value(QStringLiteral("frozen")).toBool() && e.frozenBytes.size() == e.length;
        e.source = o.value(QStringLiteral("source")).toString();
        e.signature = o.value(QStringLiteral("signature")).toString();
        for (const auto& b : o.value(QStringLiteral("backups")).toArray()) {
            AddressEntry backup;
            const QString text = b.isObject() ? b.toObject().value(QStringLiteral("address")).toString() : b.toString();
            if (b.isObject()) backup.signature = b.toObject().value(QStringLiteral("signature")).toString();
            if (parseAddressText(text, &backup.module, &backup.offset, &backup.offsets)) e.backups.append(backup.path());
        }
        entries.append(e);
    }
    return true;
}

// ---- Manual add dialog ------------------------------------------------------------------

namespace {

class AddAddressDialog final : public QDialog {
public:
    explicit AddAddressDialog(QWidget* parent) : QDialog(parent) {
        setWindowTitle(tr("Add address"));
        auto* form = new QFormLayout(this);
        address_ = new QLineEdit;
        address_->setPlaceholderText(tr("e.g. 1F2A3B4C5D0, Game.exe+1A2B0, or Game.exe+1A2B0 -> 30 -> 8"));
        address_->setMinimumWidth(360);
        description_ = new QLineEdit;
        description_->setPlaceholderText(tr("e.g. Health"));
        type_ = new QComboBox;
        for (const auto t : kAllTypes) type_->addItem(typeLabel(t, 0).section('[', 0, 0), static_cast<int>(t));
        type_->setCurrentIndex(type_->findData(static_cast<int>(mmod::ValueType::Int32)));
        length_ = new QSpinBox;
        length_->setRange(1, 4096);
        length_->setValue(16);
        form->addRow(tr("Address:"), address_);
        form->addRow(tr("Description:"), description_);
        form->addRow(tr("Type:"), type_);
        form->addRow(tr("Length (bytes):"), length_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, this, &AddAddressDialog::tryAccept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(type_, &QComboBox::currentIndexChanged, this, [this] {
            length_->setEnabled(mmod::fixed_size(selectedType()) == 0);
        });
        length_->setEnabled(false);
    }

    AddressEntry entry() const { return entry_; }

private:
    mmod::ValueType selectedType() const {
        return static_cast<mmod::ValueType>(type_->currentData().toInt());
    }

    void tryAccept() {
        if (!parseAddressText(address_->text(), &entry_.module, &entry_.offset, &entry_.offsets)) {
            QMessageBox::warning(this, windowTitle(),
                                 tr("Enter an address in hex, like 1F2A3B4C5D0 or Game.exe+1A2B0, "
                                    "or a pointer like Game.exe+1A2B0 -> 30 -> 8."));
            return;
        }
        entry_.description = description_->text().trimmed();
        entry_.type = selectedType();
        const auto size = mmod::fixed_size(entry_.type);
        entry_.length = size ? static_cast<int>(size) : length_->value();
        accept();
    }

    QLineEdit* address_;
    QLineEdit* description_;
    QComboBox* type_;
    QSpinBox* length_;
    AddressEntry entry_;
};

}  // namespace

// ---- AddressListPanel -------------------------------------------------------------------

AddressListPanel::AddressListPanel(QWidget* parent) : QWidget(parent) {
    model_ = new AddressListModel(this);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* buttons = new QHBoxLayout;
    auto* addButton = new QPushButton(tr("Add address…"));
    addButton->setObjectName(QStringLiteral("addAddressButton"));
    auto* deleteButton = new QPushButton(tr("Delete"));
    deleteButton->setObjectName(QStringLiteral("deleteAddressButton"));
    auto* hint = new QLabel(tr("Double-click a cell to edit it. Tick Freeze to hold a value."));
    hint->setForegroundRole(QPalette::PlaceholderText);
    buttons->addWidget(addButton);
    buttons->addWidget(deleteButton);
    buttons->addSpacing(12);
    buttons->addWidget(hint, 1);
    layout->addLayout(buttons);

    view_ = new QTableView(this);
    view_->setObjectName(QStringLiteral("addressListView"));
    view_->setModel(model_);
    view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    view_->setAlternatingRowColors(true);
    view_->setWordWrap(false);
    view_->setContextMenuPolicy(Qt::CustomContextMenu);
    view_->verticalHeader()->hide();
    view_->verticalHeader()->setDefaultSectionSize(22);
    view_->horizontalHeader()->setStretchLastSection(true);
    view_->setColumnWidth(AddressListModel::FreezeColumn, 60);
    view_->setColumnWidth(AddressListModel::DescriptionColumn, 240);
    view_->setColumnWidth(AddressListModel::AddressColumn, 440);
    view_->setColumnWidth(AddressListModel::TypeColumn, 100);
    layout->addWidget(view_, 1);

    // Fit Description and Address to their contents when entries arrive (within limits).
    auto fitColumns = [this] {
        for (const int column : {int(AddressListModel::DescriptionColumn), int(AddressListModel::AddressColumn)}) {
            view_->resizeColumnToContents(column);
            view_->setColumnWidth(column, std::clamp(view_->columnWidth(column), 180, 640));
        }
    };
    connect(model_, &QAbstractItemModel::rowsInserted, this, fitColumns);
    connect(model_, &QAbstractItemModel::modelReset, this, fitColumns);

    auto* deleteAction = new QAction(tr("Delete"), view_);
    deleteAction->setShortcut(QKeySequence::Delete);
    deleteAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    view_->addAction(deleteAction);

    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(250);
    freezeTimer_ = new QTimer(this);
    freezeTimer_->setInterval(100);

    connect(addButton, &QPushButton::clicked, this, &AddressListPanel::addManually);
    connect(deleteButton, &QPushButton::clicked, this, &AddressListPanel::deleteSelected);
    connect(deleteAction, &QAction::triggered, this, &AddressListPanel::deleteSelected);
    connect(view_, &QTableView::customContextMenuRequested, this, &AddressListPanel::showContextMenu);
    connect(refreshTimer_, &QTimer::timeout, model_, &AddressListModel::refresh);
    connect(freezeTimer_, &QTimer::timeout, model_, &AddressListModel::applyFreezes);
    connect(model_, &AddressListModel::logMessage, this, &AddressListPanel::logMessage);
    connect(model_, &AddressListModel::errorMessage, this, [this](const QString& message) {
        emit logMessage(message);
        QMessageBox::warning(this, tr("Address list"), message);
    });
}

void AddressListPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    modules_ = modules;
    model_->setProcess(process, modules);
    if (process) {
        refreshTimer_->start();
        freezeTimer_->start();
    } else {
        refreshTimer_->stop();
        freezeTimer_->stop();
    }
}

void AddressListPanel::addFromScan(const QList<quint64>& addresses, mmod::ValueType type, int length) {
    for (const quint64 address : addresses) {
        AddressEntry e;
        e.type = type;
        e.length = length;
        if (const auto* module = modules_.find(static_cast<mmod::Address>(address))) {
            e.module = QString::fromStdWString(module->name);
            e.offset = address - module->base;
        } else {
            e.offset = address;
        }
        model_->addEntry(e);
    }
    emit logMessage(tr("Added %n address(es) to the address list.", nullptr, static_cast<int>(addresses.size())));
    view_->selectRow(model_->rowCount() - 1);
}

void AddressListPanel::addSourcedPath(const mmod::PointerPath& path, mmod::ValueType type, int length,
                                      const QString& description, const QString& source) {
    const int row = model_->addPath(path, type, length, description, source);
    emit logMessage(tr("Added %1 to the address list.").arg(addressText(model_->entry(row))));
    view_->selectRow(row);
}

void AddressListPanel::addMaskedPath(const mmod::PointerPath& path, mmod::ValueType type, int length,
                                     const QString& description, quint8 bitMask) {
    const int row = model_->addPath(path, type, length, description);
    if (type == mmod::ValueType::Bool) model_->setBitMask(row, bitMask);
    emit logMessage(tr("Added %1 to the address list.").arg(addressText(model_->entry(row))));
    view_->selectRow(row);
}

void AddressListPanel::addWithBackups(const QList<mmod::PointerPath>& paths, mmod::ValueType type, int length,
                                      const QString& description) {
    if (paths.isEmpty()) return;
    const int row = model_->addPath(paths.front(), type, length, description);
    model_->setBackups(row, paths.mid(1));
    emit logMessage(tr("Added %1 to the address list, with %n backup chain(s).", nullptr, static_cast<int>(paths.size() - 1))
                        .arg(addressText(model_->entry(row))));
    view_->selectRow(row);
}

QList<int> AddressListPanel::selectedRows() const {
    QList<int> rows;
    for (const auto& index : view_->selectionModel()->selectedRows()) rows.append(index.row());
    std::sort(rows.begin(), rows.end());
    return rows;
}

void AddressListPanel::addManually() {
    AddAddressDialog dialog(this);
    if (dialog.exec() != QDialog::Accepted) return;
    model_->addEntry(dialog.entry());
    emit logMessage(tr("Added %1 to the address list.").arg(addressText(dialog.entry())));
}

void AddressListPanel::deleteSelected() {
    const auto rows = selectedRows();
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) model_->removeRows(*it, 1);
}

void AddressListPanel::changeValue(int row) {
    view_->edit(model_->index(row, AddressListModel::ValueColumn));
}

void AddressListPanel::showContextMenu(const QPoint& position) {
    const QModelIndex clicked = view_->indexAt(position);
    const auto rows = selectedRows();
    QMenu menu(this);
    if (clicked.isValid() && !rows.isEmpty()) {
        const int row = clicked.row();
        const AddressEntry& e = model_->entry(row);
        menu.addAction(e.frozen ? tr("Unfreeze") : tr("Freeze"), this, [this, row, frozen = e.frozen] {
            model_->setData(model_->index(row, AddressListModel::FreezeColumn),
                            frozen ? Qt::Unchecked : Qt::Checked, Qt::CheckStateRole);
        });
        menu.addAction(tr("Change value…"), this, [this, row] { changeValue(row); });
        if (mmod::is_numeric(e.type)) {
            auto* graph = menu.addAction(tr("Graph this value over time"), this, [this, row] {
                auto* dialog = new ValueGraphDialog(model_, model_->entry(row), this);
                dialog->show();
            });
            graph->setObjectName(QStringLiteral("graphValueAction"));
        }
        menu.addAction(tr("Edit description"), this, [this, row] {
            view_->edit(model_->index(row, AddressListModel::DescriptionColumn));
        });
        auto* typeMenu = menu.addMenu(tr("Change type"));
        for (const auto t : kAllTypes) {
            auto* action = typeMenu->addAction(typeLabel(t, 0).section('[', 0, 0));
            action->setCheckable(true);
            action->setChecked(t == e.type);
            connect(action, &QAction::triggered, this, [this, rows, t] {
                for (const int r : rows) model_->setType(r, t, defaultLength(t, model_->entry(r).length));
            });
        }
        menu.addAction(tr("Copy address"), this, [this, row] {
            const auto& entry = model_->entry(row);
            const auto at = model_->resolve(entry);
            QApplication::clipboard()->setText(at ? formatAddress(*at) : addressText(entry));
        });
        auto* pointerScan = menu.addAction(tr("Pointer scan for this address…"), this, [this, row] {
            const auto& entry = model_->entry(row);
            if (const auto at = model_->resolve(entry)) emit pointerScanRequested(*at, entry.type, entry.length);
        });
        pointerScan->setEnabled(model_->resolve(e).has_value());
        auto* survive = menu.addAction(tr("Find it by code too (survives game updates)"), this, [this, row] {
            QString why;
            const int made = model_->addSignatures(row, &why);
            emit logMessage(made ? tr("%1: found by the game's code from now on too (%n chain(s)), so it still works after "
                                      "an update moves things around.", nullptr, made)
                                       .arg(model_->entry(row).description)
                                 : tr("Couldn't make it survive updates: %1").arg(why));
        });
        survive->setEnabled(!e.module.isEmpty() && e.signature.isEmpty() && model_->resolve(e).has_value());
        const auto at = model_->resolve(e);
        const int size = std::clamp(e.length, 1, 8);
        auto* browse = menu.addAction(tr("Browse memory here"), this, [this, at] { emit browseMemoryRequested(*at); });
        auto* dissectHere = menu.addAction(tr("Dissect data here"), this, [this, at] { emit dissectRequested(*at); });
        dissectHere->setEnabled(at.has_value());
        auto* writes = menu.addAction(tr("Find out what writes to this address"), this,
                                      [this, at, size] { emit watchRequested(*at, size, mmod::WatchKind::Writes); });
        auto* accesses = menu.addAction(tr("Find out what accesses this address"), this,
                                        [this, at, size] { emit watchRequested(*at, size, mmod::WatchKind::Accesses); });
        for (auto* a : {browse, writes, accesses}) a->setEnabled(at.has_value());
        menu.addSeparator();
        menu.addAction(tr("Delete"), this, &AddressListPanel::deleteSelected);
        menu.addSeparator();
        auto* share = menu.addAction(tr("Copy to share (text for a forum or chat)"), this, [this, rows] {
            QApplication::clipboard()->setText(model_->shareText(rows));
            emit logMessage(tr("Copied %n entry(s) as text to share. Others paste them with Paste entries.", nullptr,
                               static_cast<int>(rows.size())));
        });
        share->setObjectName(QStringLiteral("shareEntriesAction"));
    }
    auto* paste = menu.addAction(tr("Paste entries"), this, [this] {
        QString error;
        const int n = model_->pasteShared(QApplication::clipboard()->text(), &error);
        if (n < 0) {
            QMessageBox::information(this, tr("Paste entries"), error);
        } else {
            emit logMessage(tr("Pasted %n entry(s).", nullptr, n));
        }
    });
    paste->setObjectName(QStringLiteral("pasteEntriesAction"));
    menu.addAction(tr("Add address…"), this, &AddressListPanel::addManually);
    menu.exec(view_->viewport()->mapToGlobal(position));
}

}  // namespace mmod::app
