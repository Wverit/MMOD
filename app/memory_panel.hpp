#pragma once

#include <QSet>
#include <QByteArray>
#include <QList>
#include <QMap>
#include <QWidget>

#include <memory>
#include <optional>

#include <mmod/core/debugger.hpp>
#include <mmod/core/disasm.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/unreal.hpp>

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace mmod::app {

class HexView;

// The Memory tab: a live hex view (left) and the game's code as instructions (right). The address
// box takes plain addresses, Module.exe+offset, pointer chains and Unreal paths.
class MemoryPanel final : public QWidget {
    Q_OBJECT

public:
    explicit MemoryPanel(QWidget* parent = nullptr);

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules);
    void setReader(std::shared_ptr<mmod::unreal::Reader> reader) { reader_ = std::move(reader); }

    // Shows memory at an address (and code, if it's code). Returns false if `text` isn't usable.
    bool goTo(const QString& text, QString* error = nullptr);
    void showMemory(mmod::Address address);
    void showCode(mmod::Address address);

    // Disabling instructions (replacing them with NOPs) and putting them back.
    bool disableInstruction(mmod::Address address, QString* error = nullptr);
    bool restoreInstruction(mmod::Address address);
    // Replaces the instruction at `address` with new code (Auto Assembler syntax, one instruction
    // per line), padding with NOPs; it can be restored like a disabled one.
    bool assembleAt(mmod::Address address, const QString& code, QString* error = nullptr);
    bool isDisabled(mmod::Address address) const { return patches_.contains(address); }

    HexView* hexView() const { return hex_; }
    mmod::Address codeAddress() const { return codeStart_; }

signals:
    void watchRequested(mmod::Address address, int size, mmod::WatchKind kind);
    void debugRequested(mmod::Address address);  // "Pause the game here (step through the code)"
    void dissectRequested(mmod::Address address);
    void injectionRequested(mmod::Address address, bool aob);  // "Create a code injection script"
    void decompileRequested(mmod::Address address);  // "Decompile this function"
    void addRequested(const mmod::PointerPath& path, mmod::ValueType type, int length, const QString& description);
    void logMessage(const QString& message);

private:
    std::optional<mmod::Address> resolve(const QString& text, QString* error) const;
    void fillCode();
    void codeContextMenu(const QPoint& position);
    void updateRegionLabel(mmod::Address address);
    QString where(mmod::Address address) const;
    // The name from the game's debug symbols (.pdb): "Function" at its start, "Function+0x1A"
    // inside it; "" without symbols.
    QString symbolText(mmod::Address address) const;
    mutable QSet<QString> pdbLoading_;  // modules whose .pdb is being loaded in the background

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    mmod::Address codeStart_ = 0;
    std::vector<mmod::Instruction> code_;
    QList<mmod::Address> history_;
    QMap<mmod::Address, QByteArray> patches_;  // disabled instructions: their original bytes

    QLineEdit* addressEdit_ = nullptr;
    QPushButton* backButton_ = nullptr;
    QLabel* regionLabel_ = nullptr;
    HexView* hex_ = nullptr;
    QTableWidget* codeTable_ = nullptr;
};

}  // namespace mmod::app
