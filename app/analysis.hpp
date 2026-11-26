#pragma once

#include <QString>

#include <vector>

#include <mmod/core/process.hpp>
#include <mmod/core/xref.hpp>

namespace mmod::app {

// Code in the game that refers to `target` (calls, jumps, reads, writes, lea), searched in one
// module's code: `module` (e.g. "Game.exe"), or by default the module containing `target`
// (the game's EXE if it isn't in one). Calls through the module's import slots count too, so
// "who calls Sleep" works. `searched` says which module was searched.
std::vector<mmod::CodeReference> findReferencesInGame(const mmod::Process& process, const mmod::ModuleMap& modules,
                                                       mmod::Address target, const QString& module, std::size_t max,
                                                       QString* searched, QString* error);

// Text strings in a module of the game (default: the game's EXE), containing `text`.
std::vector<mmod::FoundString> findStringsInGame(const mmod::Process& process, const mmod::ModuleMap& modules,
                                                 const QString& module, const QString& text, std::size_t max,
                                                 QString* searched, QString* error);

}  // namespace mmod::app
