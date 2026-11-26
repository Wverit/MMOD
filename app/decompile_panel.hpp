#pragma once

#include <QWidget>

#include <memory>
#include <optional>

#include <mmod/core/pe.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/xref.hpp>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;

namespace mmod::decompiler {
class Decompiler;
}

namespace mmod::app {

// A function decompiled to C, wherever it came from.
struct Decompiled {
    bool ok = false;
    QString code;
    QString error;
    mmod::Address start = 0;  // where the function starts
    QString name;
};

// Decompiles the function containing `address` in the game: its start comes from the C# runtime
// (Unity games, once connected), the module's function table, or the padding before it. Names
// callees by C# method, export or import, else Module+offset. GUI thread only (it may ask the
// in-game helper for names).
// `csharpMethod` ("il2cpp:Class:Method"): the C# method asked for, when the code may be shared by
// several methods (IL2CPP); it's named and typed as that one.
Decompiled decompileInGame(const mmod::Process& process, const mmod::ModuleMap& modules, mmod::Address address,
                           const std::string& csharpMethod = {});
// Drops what was kept for a game (call when detaching).
void forgetGameDecompiler(std::uint32_t pid);
// Drops every game's decompiler (names changed: the next decompile starts fresh).
void forgetGameDecompilers();

// The Decompile tab: Ghidra's decompiler on the attached game's code, or on an EXE/DLL opened
// from disk (its functions listed by export name and from its function table).
class DecompilePanel final : public QWidget {
    Q_OBJECT
public:
    explicit DecompilePanel(QWidget* parent = nullptr);
    ~DecompilePanel() override;

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules) { modules_ = modules; }

    // Decompiles the function containing `address` in the game.
    bool decompileAt(mmod::Address address, QString* error = nullptr, const QString& csharpMethod = {});
    // Decompiles what `text` names: an address, Module+offset, a pointer chain or mono:Class:Method
    // (in the game), or, with a file open and no game target, an address in the file.
    bool decompileText(const QString& text, QString* error = nullptr);
    // Opens an EXE or DLL from disk and lists its functions.
    bool openFile(const QString& path, QString* error = nullptr);
    // Decompiles the function containing `address` in the open file (addresses as the file
    // expects to be loaded: image base + RVA).
    bool decompileInFile(mmod::Address address, QString* error = nullptr);
    void closeFile();
    QString code() const;
    // What calls the function shown (in the game, or the open file). Returns how many were found.
    int showCallers(QString* error = nullptr);
    // Strings containing `text` in the open file, or in the game's module holding the shown
    // function (else the game's EXE). Returns how many were found.
    int showStrings(const QString& text, QString* error = nullptr);
    // What uses the data at `address` (e.g. a string from showStrings).
    int showReferences(mmod::Address address, QString* error = nullptr);
    // Opens result `row`: a reference decompiles the function it's in; a string lists its users.
    bool openResult(int row, QString* error = nullptr);
    // Shows text that isn't decompiled machine code (a Unity game's C# source).
    void showText(const QString& title, const QString& text);
    // Gives the function shown your name and note (saved with the project), and shows it again.
    bool renameShown(const QString& name, const QString& note, QString* error = nullptr);

signals:
    void logMessage(const QString& message);
    void browseMemoryRequested(quint64 address);

private:
    void show(const Decompiled& d, const QString& where);
    void chooseFile();
    void fillFunctions(const QString& filter);

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::optional<mmod::PeImage> file_;
    QString fileName_;
    std::unique_ptr<mmod::decompiler::Decompiler> fileDecompiler_;
    mmod::Address shownStart_ = 0;
    bool shownInFile_ = false;
    void showResults(const QString& title, const std::vector<mmod::CodeReference>& refs, bool inFile);
    // References to `address` in the file (inFile) or the game.
    int showReferencesIn(mmod::Address address, bool inFile, QString* error);
    QString shownKey() const;
    bool makeFileDecompiler(std::string* error);

    QLineEdit* targetEdit_ = nullptr;
    QPushButton* decompileButton_ = nullptr;
    QPushButton* openButton_ = nullptr;
    QLabel* whatLabel_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QTreeWidget* functions_ = nullptr;
    QWidget* fileSide_ = nullptr;
    QPlainTextEdit* view_ = nullptr;
    QLabel* resultsLabel_ = nullptr;
    QTreeWidget* results_ = nullptr;
};

}  // namespace mmod::app
