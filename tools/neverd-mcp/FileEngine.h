//===- FileEngine.h - Shared read-only file analysis -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A private local engine for compatible --file invocations. Each frontend
/// continues to own its stdio transport and its MCP server.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_MCP_FILEENGINE_H
#define NEVERD_TOOLS_NEVERD_MCP_FILEENGINE_H

#include "common/binary/Backend.h"

#include <chrono>
#include <filesystem>

namespace neverd::binmcp {
std::unique_ptr<binary_tools::Backend>
connectFileEngine(const std::filesystem::path &Input, std::chrono::seconds Idle,
                  bool Trace);
void hostFileEngine(const std::filesystem::path &Input,
                    std::chrono::seconds Idle, bool Trace);
} // namespace neverd::binmcp

#endif // NEVERD_TOOLS_NEVERD_MCP_FILEENGINE_H
