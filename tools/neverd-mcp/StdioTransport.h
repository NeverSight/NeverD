//===- StdioTransport.h - MCP newline transport -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Standard MCP stdio: one JSON-RPC message per line in each direction.
///
//===----------------------------------------------------------------------===//

#pragma once

#include "ResourceLimits.h"

#include <cstddef>
#include <functional>
#include <string_view>

namespace neverd::binary_tools {
class Backend;
}

namespace neverd::binmcp {
using binary_tools::Backend;
class Server;

/// Reads at most \p Size bytes into \p Into; 0 at the end of the input.
using Source = std::function<std::size_t(char *Into, std::size_t Size)>;
/// Writes one line, its newline included; false once the output has closed.
using Sink = std::function<bool(std::string_view Line)>;

/// Serves until the input ends.  A reader takes each message, and
/// cancellations of waiting ones, while this thread answers them in order;
/// between requests it runs the backend's idle analysis.  Returns 0, or 1 when
/// the output closed first.
/// An optional process-owned purge runs off the queue lock once per idle spell.
int serve(Server &Service, Backend &Session, Source Read, Sink Write,
          void (*IdlePurge)() = nullptr);

} // namespace neverd::binmcp

// Preserve interface spellings; resource values are defined by Limits.h.
namespace neverd::binmcp {
inline constexpr std::size_t MaxLine = ::neverd::limits::mcp::kStdioMaxLine;
inline constexpr std::size_t MaxPending =
    ::neverd::limits::mcp::kStdioMaxPending;
} // namespace neverd::binmcp
