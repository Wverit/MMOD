#pragma once

// The tools that study an EXE or DLL from disk without running it (file_functions,
// file_decompile, ...): no game needed. Defined, like every tool, in toolbox.cpp; run here.

#include <QJsonObject>
#include <QString>

#include <atomic>

#include "toolbox.hpp"

namespace mmod::app::ai {

bool isFileTool(const QString& name);
// `cancel`: stops a long one (export_decompiled).
ToolResult runFileTool(const QString& name, const QJsonObject& input, const std::atomic<bool>* cancel);

}  // namespace mmod::app::ai
