#pragma once

// Saving an Unreal game's mappings file (.usmap), for the Unreal tab and the agents' tool.

#include <QString>

#include <mmod/core/unreal_usmap.hpp>

namespace mmod::app {

// Writes the game's mappings to `path` (replacing a file that's there). False with *error.
bool save_usmap(const mmod::unreal::Reader& reader, const QString& path, mmod::unreal::UsmapSummary* summary,
                QString* error);

// "Saved … : 1234 classes and structs, 56 enums." with what it's for.
QString usmap_saved_text(const QString& path, const mmod::unreal::UsmapSummary& summary);

}  // namespace mmod::app
