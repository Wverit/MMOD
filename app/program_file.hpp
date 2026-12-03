#pragma once

#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

#include <mmod/core/pe.hpp>
#include <mmod/core/program.hpp>
#include <mmod/core/xref.hpp>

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

// An EXE or DLL from disk, studied without running it, as Ghidra does: the whole program gone
// through (every function, who calls what, the strings each uses) and decompiled on request.
// Shared by the Decompile tab and agents. Thread-safe.
class ProgramFile {
public:
    using Progress = std::function<void(std::size_t done, std::size_t found)>;
    // Opens and goes through the file (a second or so for big ones; call off the GUI thread then).
    // Null with *error if it isn't a program MMOD can read, or if cancelled.
    static std::shared_ptr<ProgramFile> open(const QString& path, QString* error,
                                             const std::atomic<bool>* cancel = nullptr, const Progress& progress = {});
    ~ProgramFile();

    QString path() const { return path_; }
    QString fileName() const { return fileName_; }
    const mmod::PeImage& image() const { return image_; }
    mmod::Address base() const { return image_.image_base(); }
    const mmod::ProgramMap& map() const { return map_; }
    mmod::ByteReader reader() const { return mmod::image_reader(image_); }
    bool contains(mmod::Address address) const {
        return address >= base() && address - base() < image_.image_size();
    }

    // A function's name: yours (Rename), its export name, else FUN_<address> as Ghidra names them.
    QString name(mmod::Address start) const;
    // Your name's key for a function (FunctionNotes): "Game.exe+1A2B0", the same as in the game.
    QString key(mmod::Address start) const;
    // An address as "name+0x12 (0x140001012)" when it's in a function, else "0x140001012".
    QString where(mmod::Address address) const;
    // The start of the function containing `address`, if any.
    std::optional<mmod::Address> functionStart(mmod::Address address) const;
    // What a pointer slot holds: "KERNEL32.dll!Sleep" for an import slot, else empty.
    QString slotName(mmod::Address slot) const;
    // The strings a function uses ("text", or L"text" for UTF-16).
    QStringList strings(const mmod::ProgramFunction& f) const;
    // A summary of a function, as comment lines: where it is, how it was found, its callers, what
    // it calls (functions and imports) and the strings it uses. At most `maxEach` of each list.
    QString describe(const mmod::ProgramFunction& f, int maxEach = 20) const;

    // Decompiles the function containing `address` (its start from the analysis, else the address).
    // Kept, so asking again (or searching) is quick.
    Decompiled decompile(mmod::Address address);

    // The functions whose name or address contains `filter` (all if empty), in address order.
    std::vector<const mmod::ProgramFunction*> functions(const QString& filter = {}) const;

    struct Match {
        mmod::Address start = 0;
        int line = 0;  // 1-based, in the decompiled code
        QString text;
    };
    // Lines of decompiled code containing `text` (case-insensitive), going through the functions
    // `filter` picks. Decompiles what hasn't been yet (slow the first time on big programs).
    // `progress(done, total)`. At most `max` matches.
    // Functions bigger than kBulkMaxInstructions aren't decompiled for it (one can take minutes)
    // unless they already were: they're added to *skipped.
    std::vector<Match> search(const QString& text, const QString& filter, std::size_t max, const std::atomic<bool>* cancel,
                              const std::function<void(std::size_t, std::size_t)>& progress = {},
                              std::vector<mmod::Address>* skipped = nullptr);
    static constexpr std::uint32_t kBulkMaxInstructions = 2500;

    struct ExportSummary {
        bool ok = false;
        QString error;
        std::size_t functions = 0;  // written
        std::size_t failed = 0;     // couldn't be decompiled (written with the reason)
        std::size_t skipped = 0;    // too big to decompile in a batch (written with a note)
        bool stopped = false;
        QString text() const;
    };
    // Writes every function `filter` picks as C into `folder` (new or empty): functions/<name>.c
    // each (with who calls it, what it calls and its strings), index.tsv (one line per function),
    // calls.tsv (caller -> callee) and strings.tsv (each string and the functions using it).
    ExportSummary exportTo(const QString& folder, const QString& filter, const std::atomic<bool>* cancel,
                           const std::function<void(std::size_t, std::size_t)>& progress = {});

private:
    ProgramFile() = default;

    QString path_;
    QString fileName_;
    mmod::PeImage image_;
    mmod::ProgramMap map_;
    std::mutex lock_;
    std::unique_ptr<mmod::decompiler::Decompiler> decompiler_;
    int namesVersion_ = -1;  // FunctionNotes' version the decompiler was made with
    int typesVersion_ = -1;  // and UserTypes'
    bool current() const;
    bool isDecompiled(mmod::Address start);
    QStringList typeProblems_;  // your types or signatures that didn't apply
    std::map<mmod::Address, Decompiled> decompiled_;  // made with namesVersion_'s names
    bool makeDecompiler(QString* error);
    // Jumps in the function to other functions' starts (tail calls, thunks).
    std::vector<mmod::Address> tailJumps(mmod::Address start) const;
};

// The file at `path`, opened once and kept for later calls (agents look at one file many times).
// Opened again if the file changed on disk.
std::shared_ptr<ProgramFile> openProgramFile(const QString& path, QString* error);

}  // namespace mmod::app
