#include "analysis.hpp"

#include <mmod/core/pe.hpp>

namespace mmod::app {
namespace {

// The module to search: by name, the one holding `around`, or the game's EXE.
const mmod::ModuleInfo* pickModule(const mmod::Process& process, const mmod::ModuleMap& modules, const QString& name,
                                   mmod::Address around, QString* error) {
    if (!name.trimmed().isEmpty()) {
        for (const auto& m : modules.modules()) {
            if (QString::fromStdWString(m.name).compare(name.trimmed(), Qt::CaseInsensitive) == 0) return &m;
        }
        if (error) *error = QStringLiteral("There's no module called %1 in the game.").arg(name.trimmed());
        return nullptr;
    }
    if (around) {
        if (const auto* m = modules.find(around)) return m;
        if (error) {
            *error = QStringLiteral("That address isn't in any module (Mono compiles C# methods into memory of their own, "
                                    "which MMOD can't search for callers yet). Name a module to search its code for "
                                    "references to it.");
        }
        return nullptr;
    }
    for (const auto& m : modules.modules()) {
        if (m.name == process.name()) return &m;
    }
    if (error) *error = QStringLiteral("Couldn't find the game's EXE among its modules.");
    return nullptr;
}

}  // namespace

std::vector<mmod::CodeReference> findReferencesInGame(const mmod::Process& process, const mmod::ModuleMap& modules,
                                                       mmod::Address target, const QString& module, std::size_t max,
                                                       QString* searched, QString* error) {
    const auto* m = pickModule(process, modules, module, target, error);
    if (!m) return {};
    std::string why;
    const auto image = mmod::PeImage::from_process(process, m->base, &why);
    if (!image) {
        if (error) *error = QString::fromStdString(why);
        return {};
    }
    // The module's import slots that hold the target (calls through them are calls to it).
    std::vector<mmod::Address> pointerSlots;
    for (const auto& imp : image->imports()) {
        const mmod::Address slot = m->base + imp.slot_rva;
        if (const auto value = process.read<mmod::Address>(slot); value && *value == target) pointerSlots.push_back(slot);
    }
    if (searched) *searched = QString::fromStdWString(m->name);
    return mmod::find_references(mmod::process_reader(process), mmod::code_ranges(*image, m->base), target, max, pointerSlots);
}

std::vector<mmod::FoundString> findStringsInGame(const mmod::Process& process, const mmod::ModuleMap& modules,
                                                 const QString& module, const QString& text, std::size_t max,
                                                 QString* searched, QString* error) {
    const auto* m = pickModule(process, modules, module, 0, error);
    if (!m) return {};
    std::string why;
    const auto image = mmod::PeImage::from_process(process, m->base, &why);
    if (!image) {
        if (error) *error = QString::fromStdString(why);
        return {};
    }
    if (searched) *searched = QString::fromStdWString(m->name);
    return mmod::find_strings(mmod::process_reader(process), mmod::data_ranges(*image, m->base), 4, text.toStdString(), max);
}

}  // namespace mmod::app
