//===- McpProtocol.h - MCP session negotiation ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share protocol semantics, never tool catalogs or application permissions.

#ifndef NEVERD_TOOLS_COMMON_TRANSPORT_MCPPROTOCOL_H
#define NEVERD_TOOLS_COMMON_TRANSPORT_MCPPROTOCOL_H

#include "Json.h"

#include <string>

namespace neverd::mcp {
inline constexpr auto kCurrentVersion = "2025-11-25";
inline constexpr auto kPreviousVersion = "2025-06-18";

/// A malformed initialize is not a request for the default revision.
inline const char *negotiateVersion(const transport::Json &params) {
  if (!params.contains("protocolVersion") ||
      !params["protocolVersion"].is_string() ||
      !params.contains("capabilities") || !params["capabilities"].is_object() ||
      !params.contains("clientInfo") || !params["clientInfo"].is_object())
    return nullptr;
  return params["protocolVersion"] == kPreviousVersion ? kPreviousVersion
                                                       : kCurrentVersion;
}

/// Neither server issues calls of its own. Never answer another response.
inline bool isResponse(const transport::Json &message) {
  return message.contains("jsonrpc") && message["jsonrpc"] == "2.0" &&
         !message.contains("method") && message.contains("id") &&
         (message.contains("result") || message.contains("error"));
}

inline bool notificationMethod(const transport::Json &method) {
  return method.is_string() &&
         method.get_ref<const std::string &>().starts_with("notifications/");
}
} // namespace neverd::mcp

#endif // NEVERD_TOOLS_COMMON_TRANSPORT_MCPPROTOCOL_H
