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

#include "common/binary/ResourceLimits.h"

#include <cstddef>
#include <cstdint>

namespace neverd::limits::mcp {
// tools/neverd-mcp/Stdio.h
/// The longest message a client may send.
inline constexpr std::size_t kStdioMaxLine = 1024 * 1024;
/// Requests that may wait at once.
inline constexpr std::size_t kStdioMaxPending = 16;

// tools/neverd-mcp/FileEngine.cpp
/// Idle engines release the whole process, not just its document cache.
inline constexpr int kEngineIdleSeconds = 5 * 60;
inline constexpr int kMaxEngineIdleSeconds = 24 * 60 * 60;
inline constexpr int kEngineStartupSeconds = 10;
inline constexpr int kEngineStartupPollMs = 10;
/// Only a stalled local frame transfer times out, never engine computation.
inline constexpr int kEngineTransferSeconds = 10;
inline constexpr int kEngineMaxClients = 128;
/// Includes both keys and replies, only for one dispatch round.
inline constexpr std::size_t kEngineBatchBytes =
    ::neverd::limits::binary_tools::kServerMaxCachedResults;

// tools/neverd-mcp/Main.cpp
inline constexpr int kMainSizeLimit = 32769;

// tools/neverd-mcp/Stdio.cpp
inline constexpr int kStdioIdleGracePeriodMilliseconds = 150;
/// Return free pages once per quiet period, independently of engine retirement.
inline constexpr int kStdioIdlePurgeMilliseconds = 1000;
inline constexpr int kStdioServeMilliseconds = 10;

} // namespace neverd::limits::mcp

#endif // NEVERD_TOOLS_NEVERD_MCP_RESOURCELIMITS_H
