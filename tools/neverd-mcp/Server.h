//===- Server.h - MCP protocol over shared binary queries -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// JSON-RPC lifecycle and setup for external analysis clients.
///
///===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_MCP_SERVER_H
#define NEVERD_TOOLS_NEVERD_MCP_SERVER_H

#include "common/binary/Queries.h"
#include "common/transport/McpProtocol.h"

#include <string_view>

namespace neverd::binmcp {
using binary_tools::Backend;
using binary_tools::Json;
using RpcError = binary_tools::QueryError;

inline constexpr std::string_view ProtocolVersion = mcp::kCurrentVersion;

class Server {
  /// The session, with files by name once the client has asked for that.
  binary_tools::NamedFilesBackend Files;
  binary_tools::Queries Service;
  enum class State { New, AwaitInitialized, Ready };
  State Current = State::New;

public:
  explicit Server(Backend &Session)
      : Files(Session, false), Service(Files, true) {}
  Json handle(const Json &Request);

  std::size_t snapshotCount() const { return Service.snapshotCount(); }
  std::size_t snapshotBytes() const { return Service.snapshotBytes(); }
};
} // namespace neverd::binmcp

#endif // NEVERD_TOOLS_NEVERD_MCP_SERVER_H
