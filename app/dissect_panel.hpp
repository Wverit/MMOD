#pragma once

#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QWidget>

#include <memory>
#include <optional>
#include <vector>

#include <mmod/core/debugger.hpp>
#include <mmod/core/dissect.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/unreal.hpp>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace mmod::app {

// The data dissector (Dissect tab): lays a struct over memory and shows each field's live value.
// The layout is guessed from the memory, taken from Unreal's reflection for engine objects and
// structs, or one you saved (layouts are kept in the project file). Snapshots A and B show which
// fields changed between two moments, e.g. before and after taking damage.
class DissectPanel final : public QWidget {
    Q_OBJECT

public:
    enum Column { OffsetColumn, NameColumn, TypeColumn, ValueColumn, AColumn, BColumn, ColumnCount };
    enum class Filter { All, Changed, Unchanged };

    explicit DissectPanel(QWidget* parent = nullptr);

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules) { modules_ = modules; }
    void setReader(std::shared_ptr<mmod::unreal::Reader> reader) { reader_ = std::move(reader); }

    // Dissects what `text` points at (address, Module+offset, pointer chain or Unreal path). Unreal
    // objects and structs get their engine layout, anything else a guessed one.
    bool dissect(const QString& text, QString* error = nullptr);
    void dissectAddress(mmod::Address address);
    // An Unreal struct value at `address`, laid out by its UScriptStruct `structType`.
    bool dissectUnrealStruct(mmod::Address address, mmod::Address structType, const QString& label);
    void guessLayout();
    bool useUnrealLayout();  // false if the address isn't an Unreal object

    void takeSnapshot(bool b);  // A (false) or B (true)
    void clearSnapshots();
    void setFilter(Filter filter);

    // Changing the layout.
    void retype(int fieldIndex, mmod::ValueType type, int length, bool pointer);
    void rename(int fieldIndex, const QString& name);
    bool writeValue(int fieldIndex, const QString& text, QString* error = nullptr);

    // Saved layouts (kept in the project file).
    bool saveLayout(const QString& name);
    bool applyLayout(const QString& name);
    void deleteLayout(const QString& name);
    QStringList layoutNames() const;
    // A saved layout by name (case-insensitive), e.g. for Lua's readStruct().
    std::optional<mmod::StructDef> savedLayout(const QString& name) const;
    QJsonArray layoutsJson() const;
    bool loadLayoutsJson(const QJsonArray& json, QString* error = nullptr);

    const mmod::StructDef& layout() const { return def_; }
    mmod::Address address() const { return address_; }
    int rowOfOffset(int offset) const;  // table row showing the field at `offset`, or -1
    QString valueText(int fieldIndex) const;

signals:
    void addRequested(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description);
    void watchRequested(mmod::Address address, int size, mmod::WatchKind kind);
    void browseMemoryRequested(mmod::Address address);
    void layoutsChanged();
    void logMessage(const QString& message);

private:
    void showLayout(mmod::StructDef def, const QString& source);
    void refresh();
    void fillTable();
    void updateRow(int row);
    void contextMenu(const QPoint& position);
    void updateControls();
    int fieldOfRow(int row) const;
    QString fieldValue(const mmod::StructField& field, const mmod::Snapshot& snap) const;
    mmod::PointerPath fieldPath(const mmod::StructField& field) const;
    QString where(mmod::Address address) const;
    void followPointer(int fieldIndex);

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    mmod::Address address_ = 0;
    mmod::PointerPath path_;  // how to find the struct again (for the address list)
    QString pathText_;        // what was typed, e.g. "player.PlayerInventory"
    mmod::StructDef def_;
    mmod::Snapshot live_, a_, b_;
    std::vector<qint64> changedAt_;  // per field: when its value last changed (ms)
    mutable QHash<quint64, mmod::unreal::Property> properties_;  // Unreal property cache, by FProperty
    QList<mmod::StructDef> saved_;
    QList<QPair<QString, mmod::Address>> history_;  // for Back after following pointers
    Filter filter_ = Filter::All;
    bool filling_ = false;

    QPushButton* backButton_ = nullptr;
    QLineEdit* addressEdit_ = nullptr;
    QComboBox* layoutCombo_ = nullptr;
    QSpinBox* sizeSpin_ = nullptr;
    QPushButton* saveButton_ = nullptr;
    QPushButton* deleteButton_ = nullptr;
    QPushButton* snapAButton_ = nullptr;
    QPushButton* snapBButton_ = nullptr;
    QPushButton* clearButton_ = nullptr;
    QComboBox* filterCombo_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QTableWidget* table_ = nullptr;
    QTimer* timer_ = nullptr;
};

}  // namespace mmod::app
