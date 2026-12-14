//===- ResourceLimits.h - Resource limits and defaults -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resource ceilings, work budgets and defaults owned by this component.
/// Binary layouts and instruction/ABI constants remain with their models.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_MCP_RESOURCELIMITS_H
#define NEVERD_TOOLS_NEVERD_MCP_RESOURCELIMITS_H

#include <cstddef>
#include <cstdint>

namespace neverd::limits::mcp {
// tools/neverd-mcp/Stdio.h
/// The longest message a client may send.
inline constexpr std::size_t kStdioMaxLine = 1024 * 1024;
/// Requests that may wait at once.
inline constexpr std::size_t kStdioMaxPending = 16;

// tools/neverd-mcp/Main.cpp
inline constexpr int kMainSizeLimit = 32769;

// tools/neverd-mcp/Stdio.cpp
inline constexpr int kStdioIdleGracePeriodMilliseconds = 150;
inline constexpr int kStdioServeMilliseconds = 10;

} // namespace neverd::limits::mcp

#endif // NEVERD_TOOLS_NEVERD_MCP_RESOURCELIMITS_H
