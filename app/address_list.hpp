#pragma once

#include <QAbstractTableModel>
#include <QByteArray>
#include <QJsonArray>
#include <QList>
#include <QString>
#include <QWidget>

#include <functional>
#include <optional>

#include <mmod/core/debugger.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/value.hpp>

class QTableView;
class QTimer;

namespace mmod::app {

// One saved address. Addresses inside a module are stored as module + offset, so they keep
// working after the game restarts; others are stored as absolute addresses. With `offsets`,
// it is a pointer: read the pointer at the address, add the first offset, and so on
// (see mmod::PointerPath).
struct AddressEntry {
    QString description;
    QString module;      // empty: `offset` is an absolute address
    quint64 offset = 0;  // from the module's base, or the absolute address
    QList<qint64> offsets;  // pointer chain; empty for a plain address
    mmod::ValueType type = mmod::ValueType::Int32;
    int length = 4;      // bytes to read and write
    // True/false only: the bits of the byte that hold it (Unreal keeps several bools in one byte);
    // only those are read and changed. 0: the whole byte.
    quint8 bitMask = 0;
    bool frozen = false;
    QByteArray frozenBytes;  // written back every 100 ms while frozen
    // Where the address came from, if it can be found again by name: a Mono path
    // (mono:Game.GameManager.instance.player.health). Re-resolved when MMOD connects to the
    // game's C# code, so the entry survives game restarts.
    QString source;
    // The game (PID) the source was last found in; until it's found in the attached game the
    // entry isn't read or written (its address belongs to an earlier run). Not saved.
    std::uint32_t foundIn = 0;
    // More pointer chains to the same value (from a pointer scan): the address most of the chains
    // agree on is used, so one that breaks (or leads elsewhere after an update) is outvoted.
    QList<mmod::PointerPath> backups;
    // A code signature that finds the chain's start again after a game update (see
    // mmod::make_signature); empty: none. Backups carry their own.
    QString signature;
    bool isPointer() const { return !offsets.isEmpty(); }
    mmod::PointerPath path() const;
    void setPath(const mmod::PointerPath& path);
};

// "Module.exe+0x1A2B0", "0x000001F2A3B4C5D0", or for a pointer
// "Module.exe+0x7F3E2A0 → 1D8 → 38 → 0".
QString addressText(const AddressEntry& entry);

// Parses "Module.exe+1A2B0", "Module.exe+0x1A2B0", "0x1F2A3B4C5D0" or "1F2A3B4C5D0", optionally
// followed by a pointer chain: " → 1D8 → 38" (or "->"). Offsets are hex and may be negative.
// Returns false if the text isn't an address, or has a chain and `offsets` is null.
bool parseAddressText(const QString& text, QString* module, quint64* offset, QList<qint64>* offsets = nullptr);

// Display name of a value type, e.g. "4 Bytes", "Text[12]".
QString typeLabel(mmod::ValueType type, int length);

class AddressListModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column { FreezeColumn, DescriptionColumn, AddressColumn, TypeColumn, ValueColumn, ColumnCount };

    explicit AddressListModel(QObject* parent = nullptr);

    // The attached process and its modules, or nullptr when detached.
    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    // Names that aren't modules ("pPlayer" in "pPlayer+10", from a Cheat Engine table) are looked
    // up here: the symbols Auto Assembler scripts register. Unset: none.
    using SymbolLookup = std::function<std::optional<mmod::Address>(const QString& name)>;
    void setSymbolLookup(SymbolLookup lookup) { symbols_ = std::move(lookup); }

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role) override;
    bool removeRows(int row, int count, const QModelIndex& parent = {}) override;

    void addEntry(const AddressEntry& entry);
    // Adds a pointer path (or plain address); returns its row.
    int addPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description,
                const QString& source = {});
    // Finds every entry with a source again (`find` gives its pointer chain now, or nullopt to
    // leave the entry as it is). Returns how many were updated.
    int updateSources(const std::function<std::optional<mmod::PointerPath>(const QString& source)>& find);
    const AddressEntry& entry(int row) const { return entries_.at(row); }
    mmod::Process* process() const { return process_; }
    void setBackups(int row, const QList<mmod::PointerPath>& backups);
    // A true/false entry's bits in its byte (see AddressEntry::bitMask).
    void setBitMask(int row, quint8 mask);
    // Gives the entry's chains (and its backups) code signatures, so they survive game updates.
    // How many chains got one; *error says why when none could.
    int addSignatures(int row, QString* error);
    const QList<AddressEntry>& entries() const { return entries_; }
    void setEntries(const QList<AddressEntry>& entries);
    void setType(int row, mmod::ValueType type, int length);

    // Where an entry is in the attached process right now, if it can be resolved.
    std::optional<mmod::Address> resolve(const AddressEntry& entry) const;

    // Reads every entry's current value; called on a timer.
    void refresh();
    // Writes frozen values back; called on a timer.
    void applyFreezes();

    bool isModified() const { return modified_; }
    void setModified(bool modified);

    QJsonArray toJson() const;
    // Replaces the entries. Returns false and sets *error if the JSON is unusable.
    bool fromJson(const QJsonArray& array, QString* error);
    // Entries as text to share (forums, chat): a readable list and one "mmod:v1:" line with the
    // entries (addresses, pointer chains, types, signatures; never frozen).
    QString shareText(const QList<int>& rows) const;
    // Adds the entries found in shared text (the mmod:v1: line); how many, or -1 with *error.
    int pasteShared(const QString& text, QString* error);

signals:
    void modifiedChanged(bool modified);
    void errorMessage(const QString& message);
    void logMessage(const QString& message);

private:
    void changed();
    static bool entriesFromJson(const QJsonArray& array, QList<AddressEntry>* out, QString* error);

    QList<AddressEntry> entries_;
    QList<QByteArray> current_;  // last value read per entry; empty = unreadable
    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    SymbolLookup symbols_;
    bool modified_ = false;
};

// The Address List panel: the table plus buttons, a context menu and the refresh/freeze timers.
class AddressListPanel final : public QWidget {
    Q_OBJECT

public:
    explicit AddressListPanel(QWidget* parent = nullptr);

    AddressListModel* model() const { return model_; }
    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);

    // Adds scan results. Addresses inside a module are stored module-relative.
    void addFromScan(const QList<quint64>& addresses, mmod::ValueType type, int length);

    // Adds a pointer (or plain address) found by the pointer scanner or the Unreal browser.
    void addPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description) {
        addSourcedPath(path, type, length, description, {});
    }
    // The same for a value that may be a true/false in some bits of its byte (an Unreal field):
    // `bitMask` says which (see AddressEntry::bitMask; 0: the whole byte).
    void addMaskedPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description,
                       quint8 bitMask);
    // `source`: how to find the address again by name (see AddressEntry::source).
    void addSourcedPath(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description,
                        const QString& source);
    // One entry for several chains to the same value: the first, with the others as backups.
    void addWithBackups(const QList<mmod::PointerPath>& paths, mmod::ValueType type, int length, const QString& description);

signals:
    // "Pointer scan for this address" chosen in the context menu.
    void pointerScanRequested(quint64 address, mmod::ValueType type, int length);
    // Right-click "Browse memory" and "Find out what writes/accesses this address".
    void browseMemoryRequested(quint64 address);
    void dissectRequested(quint64 address);
    void watchRequested(quint64 address, int size, mmod::WatchKind kind);

signals:
    void logMessage(const QString& message);

private:
    void addManually();
    void deleteSelected();
    void changeValue(int row);
    void showContextMenu(const QPoint& position);
    QList<int> selectedRows() const;

    AddressListModel* model_ = nullptr;
    QTableView* view_ = nullptr;
    mmod::ModuleMap modules_;
    QTimer* refreshTimer_ = nullptr;
    QTimer* freezeTimer_ = nullptr;
};

}  // namespace mmod::app
