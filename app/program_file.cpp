#include "program_file.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <map>
#include <set>

#include <mmod/core/disasm.hpp>
#include <mmod/decompiler/decompiler.hpp>

#include "format.hpp"
#include "function_notes.hpp"
#include "user_types.hpp"

namespace mmod::app {
namespace {

QString hex(std::uint64_t v) {
    return QString::number(v, 16).toUpper();
}

constexpr std::size_t kKeepDecompiled = 30000;  // functions kept decompiled

QString quoted(const mmod::FoundString& s) {
    QString text = QString::fromStdString(s.text);
    if (text.size() > 120) text = text.left(120) + QStringLiteral("...");
    text.replace('\\', QStringLiteral("\\\\")).replace('"', QStringLiteral("\\\"")).replace('\n', QStringLiteral("\\n"))
        .replace('\r', QStringLiteral("\\r")).replace('\t', QStringLiteral("\\t"));
    return (s.wide ? QStringLiteral("L\"") : QStringLiteral("\"")) + text + '"';
}

}  // namespace

ProgramFile::~ProgramFile() = default;

std::shared_ptr<ProgramFile> ProgramFile::open(const QString& path, QString* error, const std::atomic<bool>* cancel,
                                               const Progress& progress) {
    std::string why;
    auto image = mmod::PeImage::from_file(path.toStdWString(), &why);
    if (!image) {
        if (error) *error = QString::fromStdString(why);
        return nullptr;
    }
    std::shared_ptr<ProgramFile> file(new ProgramFile);
    file->path_ = QFileInfo(path).absoluteFilePath();
    file->fileName_ = QFileInfo(path).fileName();
    file->image_ = std::move(*image);
    file->map_ = mmod::analyse_image(file->image_, file->image_.image_base(), mmod::image_reader(file->image_), cancel, progress);
    if (cancel && *cancel) {
        if (error) *error = QStringLiteral("Stopped.");
        return nullptr;
    }
    return file;
}

QString ProgramFile::key(mmod::Address start) const {
    return FunctionNotes::keyForFile(fileName_, static_cast<std::uint32_t>(start - base()));
}

QString ProgramFile::name(mmod::Address start) const {
    if (const auto note = FunctionNotes::instance().find(key(start)); note && !note->name.isEmpty()) return note->name;
    if (contains(start)) {
        const std::string exported = image_.name_at(static_cast<std::uint32_t>(start - base()));
        if (!exported.empty()) return QString::fromStdString(exported);
    }
    return QStringLiteral("FUN_") + hex(start);
}

QString ProgramFile::where(mmod::Address address) const {
    if (const auto start = functionStart(address)) {
        return *start == address ? QStringLiteral("%1 (%2)").arg(name(*start), formatAddress(address))
                                 : QStringLiteral("%1+0x%2 (%3)").arg(name(*start), hex(address - *start), formatAddress(address));
    }
    return formatAddress(address);
}

std::optional<mmod::Address> ProgramFile::functionStart(mmod::Address address) const {
    if (const auto* f = map_.containing(address)) return f->start;
    if (contains(address)) {
        if (const auto f = image_.function_at(static_cast<std::uint32_t>(address - base()))) return base() + f->start;
    }
    return std::nullopt;
}

QString ProgramFile::slotName(mmod::Address slot) const {
    if (!contains(slot)) return {};
    return QString::fromStdString(image_.name_at(static_cast<std::uint32_t>(slot - base())));
}

QStringList ProgramFile::strings(const mmod::ProgramFunction& f) const {
    QStringList out;
    const auto read = reader();
    for (const mmod::Address d : f.data) {
        if (const auto s = mmod::string_at(read, d)) out << quoted(*s);
    }
    return out;
}

QString ProgramFile::describe(const mmod::ProgramFunction& f, int maxEach) const {
    auto list = [&](QStringList items) {
        if (items.size() > maxEach) {
            const auto more = items.size() - maxEach;
            items = items.mid(0, maxEach);
            items << QStringLiteral("... %1 more").arg(more);
        }
        return items.join(QStringLiteral(", "));
    };
    QStringList lines;
    lines << QStringLiteral("// %1 at %2 (+0x%3 in %4), found by its %5; %6 instruction(s)")
                 .arg(name(f.start), formatAddress(f.start), hex(f.start - base()), fileName_,
                      QString::fromUtf8(mmod::to_string(f.found).data()))
                 .arg(f.instructions);
    if (const auto note = FunctionNotes::instance().find(key(f.start)); note && !note->note.isEmpty()) {
        lines << QStringLiteral("// Note: ") + QString(note->note).replace('\n', QStringLiteral("\n// "));
    }
    QStringList callers;
    for (const mmod::Address c : map_.callers(f.start)) callers << name(c);
    if (!callers.isEmpty()) lines << QStringLiteral("// Called by: ") + list(callers);
    QStringList calls;
    for (const mmod::Address c : f.calls) calls << name(c);
    for (const mmod::Address s : f.slot_calls) {
        const QString n = slotName(s);
        calls << (n.isEmpty() ? QStringLiteral("[%1]").arg(formatAddress(s)) : n);
    }
    if (!calls.isEmpty()) lines << QStringLiteral("// Calls: ") + list(calls);
    const QStringList text = strings(f);
    if (!text.isEmpty()) lines << QStringLiteral("// Strings: ") + list(text);
    return lines.join('\n');
}

bool ProgramFile::current() const {
    return namesVersion_ == FunctionNotes::instance().version() && typesVersion_ == UserTypes::instance().version();
}

bool ProgramFile::makeDecompiler(QString* error) {
    const mmod::PeImage* img = &image_;
    mmod::decompiler::CodeSource source;
    source.read = [img](mmod::Address at, void* out, std::size_t size) -> std::size_t {
        if (at < img->image_base() || at - img->image_base() >= img->image_size()) return 0;
        return img->read(static_cast<std::uint32_t>(at - img->image_base()), out, size);
    };
    source.name = [img](mmod::Address at) -> std::string {
        if (at < img->image_base()) return {};
        return img->name_at(static_cast<std::uint32_t>(at - img->image_base()));
    };
    std::string why;
    const int version = FunctionNotes::instance().version();
    const int typesVersion = UserTypes::instance().version();
    decompiler_ = mmod::decompiler::Decompiler::create(source, mmod::decompiler::default_language_dir(), &why, !img->is_64bit());
    if (!decompiler_) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    for (const auto& imp : image_.imports()) decompiler_->name_code_pointer(base() + imp.slot_rva, imp.dll + "!" + imp.name);
    for (const auto& e : image_.exports()) {
        if (!e.name.empty() && e.forward.empty()) decompiler_->name_function(base() + e.rva, e.name);
    }
    // Every function found has its name in calls to it (FUN_<address>, as in the list), and names
    // you gave functions of this module (in the game or here) apply here too.
    for (const auto& f : map_.functions()) decompiler_->name_function(f.start, name(f.start).toStdString());
    // Your types and the signatures you gave this file's functions.
    const QString prefix = fileName_ + '+';
    typeProblems_ = UserTypes::instance().applyTo(*decompiler_, [this, &prefix](const QString& key) -> std::optional<mmod::Address> {
        if (!key.startsWith(prefix, Qt::CaseInsensitive)) return std::nullopt;
        bool ok = false;
        const auto rva = key.mid(prefix.size()).toULongLong(&ok, 16);
        return ok && rva < image_.image_size() ? std::optional<mmod::Address>(base() + rva) : std::nullopt;
    });
    namesVersion_ = version;
    typesVersion_ = typesVersion;
    return true;
}

Decompiled ProgramFile::decompile(mmod::Address address) {
    Decompiled d;
    d.start = functionStart(address).value_or(address);
    d.name = name(d.start);
    if (!contains(address)) {
        d.error = QStringLiteral("%1 isn't inside %2 (it's at %3 to %4).")
                      .arg(formatAddress(address), fileName_, formatAddress(base()), formatAddress(base() + image_.image_size()));
        return d;
    }
    std::lock_guard guard(lock_);
    if (!decompiler_ || !current()) {
        decompiled_.clear();
        if (!makeDecompiler(&d.error)) return d;
    }
    if (const auto it = decompiled_.find(d.start); it != decompiled_.end()) return it->second;
    const auto r = decompiler_->decompile(d.start, d.name.startsWith(QStringLiteral("FUN_")) ? std::string() : d.name.toStdString(),
                                          tailJumps(d.start));
    d.ok = r.ok;
    d.code = QString::fromStdString(r.code).trimmed();
    d.error = QString::fromStdString(r.error);
    if (d.ok) d.code = typeProblemsComment(typeProblems_) + d.code;
    if (decompiled_.size() < kKeepDecompiled) decompiled_[d.start] = d;
    return d;
}

std::vector<mmod::Address> ProgramFile::tailJumps(mmod::Address start) const {
    std::vector<mmod::Address> out;
    const auto* f = map_.at(start);
    if (!f) return out;
    const auto read = reader();
    std::vector<std::uint8_t> code(static_cast<std::size_t>(f->end - f->start) + 16);
    code.resize(read(f->start, code.data(), code.size()));
    for (std::size_t at = 0; at < code.size() && f->start + at < f->end;) {
        const auto i = mmod::decode(std::span<const std::uint8_t>(code).subspan(at), f->start + at, !image_.is_64bit(), false);
        if (!i) {
            ++at;
            continue;
        }
        if (i->is_branch && !i->is_call && !i->is_conditional && i->target && *i->target != start && map_.at(*i->target)) {
            out.push_back(i->address);
        }
        at += i->length;
    }
    return out;
}

bool ProgramFile::isDecompiled(mmod::Address start) {
    std::lock_guard guard(lock_);
    return decompiler_ && current() && decompiled_.count(start) > 0;
}

std::vector<const mmod::ProgramFunction*> ProgramFile::functions(const QString& filter) const {
    std::vector<const mmod::ProgramFunction*> out;
    for (const auto& f : map_.functions()) {
        if (filter.isEmpty() || name(f.start).contains(filter, Qt::CaseInsensitive) ||
            formatAddress(f.start).contains(filter, Qt::CaseInsensitive)) {
            out.push_back(&f);
        }
    }
    return out;
}

std::vector<ProgramFile::Match> ProgramFile::search(const QString& text, const QString& filter, std::size_t max,
                                                    const std::atomic<bool>* cancel,
                                                    const std::function<void(std::size_t, std::size_t)>& progress,
                                                    std::vector<mmod::Address>* skipped) {
    std::vector<Match> out;
    const auto picked = functions(filter);
    std::size_t done = 0;
    for (const auto* f : picked) {
        if ((cancel && *cancel) || out.size() >= max) break;
        if (f->instructions > kBulkMaxInstructions && !isDecompiled(f->start)) {
            if (skipped) skipped->push_back(f->start);
            continue;
        }
        const Decompiled d = decompile(f->start);
        if (d.ok) {
            const QStringList lines = d.code.split('\n');
            for (int i = 0; i < lines.size() && out.size() < max; ++i) {
                if (lines[i].contains(text, Qt::CaseInsensitive)) out.push_back({f->start, i + 1, lines[i].trimmed()});
            }
        }
        if (progress && (++done % 20 == 0 || done == picked.size())) progress(done, picked.size());
    }
    return out;
}

QString ProgramFile::ExportSummary::text() const {
    if (!ok) return error;
    QString t = QStringLiteral("Wrote %1 function(s) as C").arg(functions);
    if (failed) t += QStringLiteral(" (%1 couldn't be decompiled; their files say why)").arg(failed);
    if (skipped) {
        t += QStringLiteral("; %1 very big one(s) were left out (their files say which: decompile them on their own)").arg(skipped);
    }
    if (stopped) t += QStringLiteral("; stopped before the end");
    return t + '.';
}

ProgramFile::ExportSummary ProgramFile::exportTo(const QString& folder, const QString& filter, const std::atomic<bool>* cancel,
                                                 const std::function<void(std::size_t, std::size_t)>& progress) {
    ExportSummary summary;
    QDir out(QFileInfo(folder).absoluteFilePath());
    if (out.exists() && !out.isEmpty()) {
        summary.error = QDir::toNativeSeparators(out.path()) + " already has files in it; give a new or empty folder.";
        return summary;
    }
    if (!out.mkpath(QStringLiteral("functions"))) {
        summary.error = "Couldn't make the folder " + QDir::toNativeSeparators(out.path()) + '.';
        return summary;
    }
    QFile index(out.filePath(QStringLiteral("index.tsv")));
    QFile calls(out.filePath(QStringLiteral("calls.tsv")));
    QFile texts(out.filePath(QStringLiteral("strings.tsv")));
    if (!index.open(QIODevice::WriteOnly | QIODevice::Text) || !calls.open(QIODevice::WriteOnly | QIODevice::Text) ||
        !texts.open(QIODevice::WriteOnly | QIODevice::Text)) {
        summary.error = "Couldn't write in " + QDir::toNativeSeparators(out.path()) + '.';
        return summary;
    }
    auto line = [](QFile& f, const QStringList& cells) {
        QStringList clean;
        for (QString c : cells) clean << c.replace('\t', ' ').replace('\n', ' ');
        f.write((clean.join('\t') + '\n').toUtf8());
    };
    line(index, {"address", "rva", "name", "file", "found_by", "instructions", "callers", "calls", "strings"});
    line(calls, {"caller", "caller_name", "callee", "callee_name"});
    line(texts, {"string_address", "text", "used_by"});

    const auto picked = functions(filter);
    std::set<QString> usedNames;
    std::map<mmod::Address, std::set<mmod::Address>> stringUsers;
    std::size_t done = 0;
    for (const auto* f : picked) {
        if (cancel && *cancel) {
            summary.stopped = true;
            break;
        }
        // A file name from the function's name, made unique.
        QString stem = name(f->start);
        stem.replace(QRegularExpression(QStringLiteral(R"([^A-Za-z0-9_.@$-])")), QStringLiteral("_"));
        if (stem.size() > 100) stem = stem.left(100);
        QString fileName = stem + ".c";
        if (usedNames.count(fileName.toLower())) fileName = QStringLiteral("%1_%2.c").arg(stem, hex(f->start));
        usedNames.insert(fileName.toLower());

        Decompiled d;
        {
            // Not kept (an export of a big program would keep it all in memory).
            std::lock_guard guard(lock_);
            if (!decompiler_ || !current()) {
                decompiled_.clear();
                if (!makeDecompiler(&summary.error)) return summary;
            }
            if (const auto it = decompiled_.find(f->start); it != decompiled_.end()) {
                d = it->second;
            } else if (f->instructions > kBulkMaxInstructions) {
                d.error = QStringLiteral("not decompiled in this batch: it has %1 instructions, and one this big can take "
                                         "minutes. Decompile it on its own (Decompile tab or file_decompile).")
                              .arg(f->instructions);
                ++summary.skipped;
            } else {
                const QString n = name(f->start);
                const auto r = decompiler_->decompile(f->start, n.startsWith(QStringLiteral("FUN_")) ? std::string() : n.toStdString(),
                                                      tailJumps(f->start));
                d.ok = r.ok;
                d.code = QString::fromStdString(r.code).trimmed();
                d.error = QString::fromStdString(r.error);
            }
        }
        QFile c(out.filePath(QStringLiteral("functions/") + fileName));
        if (c.open(QIODevice::WriteOnly | QIODevice::Text)) {
            c.write((describe(*f, 1000000) + '\n' + (d.ok ? d.code : QStringLiteral("// Couldn't decompile: ") + d.error) + '\n').toUtf8());
        }
        if (d.ok) {
            ++summary.functions;
        } else if (f->instructions <= kBulkMaxInstructions || decompiled_.count(f->start)) {
            ++summary.failed;
        }
        const QStringList strs = strings(*f);
        line(index, {formatAddress(f->start), hex(f->start - base()), name(f->start), QStringLiteral("functions/") + fileName,
                     QString::fromUtf8(mmod::to_string(f->found).data()), QString::number(f->instructions),
                     QString::number(map_.callers(f->start).size()), QString::number(f->calls.size() + f->slot_calls.size()),
                     QString::number(strs.size())});
        for (const mmod::Address callee : f->calls) line(calls, {formatAddress(f->start), name(f->start), formatAddress(callee), name(callee)});
        for (const mmod::Address slot : f->slot_calls) {
            line(calls, {formatAddress(f->start), name(f->start), formatAddress(slot), slotName(slot)});
        }
        for (const mmod::Address data : f->data) stringUsers[data].insert(f->start);
        if (progress && (++done % 20 == 0 || done == picked.size())) progress(done, picked.size());
    }
    const auto read = reader();
    for (const auto& [at, users] : stringUsers) {
        const auto s = mmod::string_at(read, at);
        if (!s) continue;
        QStringList names;
        for (const mmod::Address u : users) names << name(u);
        line(texts, {formatAddress(at), quoted(*s), names.join(QStringLiteral(", "))});
    }
    summary.ok = true;
    return summary;
}

std::shared_ptr<ProgramFile> openProgramFile(const QString& path, QString* error) {
    struct Kept {
        QDateTime modified;
        qint64 size = 0;
        std::shared_ptr<ProgramFile> file;
    };
    static std::mutex lock;
    static std::map<QString, Kept> kept;
    const QFileInfo info(path);
    if (!info.isFile()) {
        if (error) *error = QStringLiteral("There's no file at %1.").arg(path);
        return nullptr;
    }
    const QString key = info.absoluteFilePath().toLower();
    std::lock_guard guard(lock);
    if (const auto it = kept.find(key);
        it != kept.end() && it->second.modified == info.lastModified() && it->second.size == info.size()) {
        return it->second.file;
    }
    auto file = ProgramFile::open(path, error);
    if (!file) return nullptr;
    if (kept.size() >= 4) kept.erase(kept.begin());  // a few at a time is plenty
    kept[key] = {info.lastModified(), info.size(), file};
    return file;
}

}  // namespace mmod::app
