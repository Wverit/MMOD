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

// Your types and signatures (no game needed either): define_types, list_types, and giving the
// function with FunctionNotes key `key` a signature (x86: checked for 32-bit code).
ToolResult defineTypes(const QJsonObject& input);
ToolResult listTypes();
ToolResult setSignature(const QString& key, const QString& prototype, bool x86);

}  // namespace mmod::app::ai
