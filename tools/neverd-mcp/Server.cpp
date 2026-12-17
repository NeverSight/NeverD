//===- Server.cpp - MCP protocol over shared binary queries --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// JSON-RPC lifecycle and setup for external analysis clients.
///
///===----------------------------------------------------------------------===//

#include "Server.h"

namespace neverd::binmcp {
using binary_tools::member;
using binary_tools::truthy;

Json Server::handle(const Json &Request) {
  if (!Request.is_object() || member(Request, "jsonrpc") != "2.0" ||
      !member(Request, "method").is_string())
    throw RpcError{-32600, "Invalid JSON-RPC request"};
  if (const auto &ID = member(Request, "id");
      Request.contains("id") && !ID.is_string() && !ID.is_number_integer())
    throw RpcError{-32600, "Invalid request id"};
  const auto &Method = Request["method"].get_ref<const std::string &>();
  const Json Params =
      Request.contains("params") ? Request["params"] : Json::object();
  if (!Params.is_object())
    throw RpcError{-32602, "params must be an object"};
  if (Method == "initialize") {
    if (Initialized)
      throw RpcError{-32600, "Session already initialized"};
    if (!member(Params, "protocolVersion").is_string() ||
        !member(Params, "capabilities").is_object() ||
        !member(Params, "clientInfo").is_object())
      throw RpcError{-32602, "Missing initialization parameters"};
    Initialized = true;
    // A client whose reader is not given the host's file system asks for
    // files by name, in the experimental capability neverd.nameFiles.
    const bool Naming = truthy(
        member(member(member(Params["capabilities"], "experimental"), "neverd"),
               "nameFiles"));
    Files.setNaming(Naming);
    // A client of the previous revision gets it: every result is the same.
    const auto &Requested = Params["protocolVersion"];
    Json Capabilities{{"tools", Json::object()}, {"resources", Json::object()}};
    // Said back, so the client knows its answers name files.
    if (Naming)
      Capabilities["experimental"] = {{"neverd", {{"nameFiles", true}}}};
    return {{"protocolVersion", Requested == "2025-06-18"
                                    ? Requested
                                    : Json(std::string(ProtocolVersion))},
            {"capabilities", std::move(Capabilities)},
            {"serverInfo", {{"name", "neverd-mcp"}, {"version", "0.2.0"}}}};
  }
  if (Method == "ping")
    return Json::object();
  if (Method == "notifications/initialized") {
    if (Initialized)
      Ready = true;
    return nullptr;
  }
  if (!Ready)
    throw RpcError{-32002, "Initialize the MCP session first"};
  if (Method == "tools/list") {
    if (truthy(member(Params, "cursor")))
      throw RpcError{-32602, "Unknown tool cursor"};
    return Service.listTools();
  }
  if (Method == "tools/call")
    return Service.invoke(member(Params, "name"),
                          Params.value("arguments", Json::object()));
  if (Method == "resources/list") {
    if (truthy(member(Params, "cursor")))
      throw RpcError{-32602, "Unknown resource cursor"};
    return Service.listResources();
  }
  if (Method == "resources/templates/list") {
    const auto Template = [](const char *URI, const char *Name) {
      return Json{{"uriTemplate", URI},
                  {"name", Name},
                  {"mimeType", "application/json"}};
    };
    return {{"resourceTemplates",
             Json::array(
                 {Template("neverd://project/functions{?offset,limit,filter,"
                           "expected_revision}",
                           "Function page"),
                  Template("neverd://project/"
                           "disasm{?address,limit,expected_revision}",
                           "Disassembly"),
                  Template("neverd://project/decompile{?address,"
                           "representation,offset,limit,expected_revision}",
                           "C and IR"),
                  Template("neverd://project/xrefs{?address,direction,offset,"
                           "limit,expected_revision}",
                           "Cross references")})}};
  }
  if (Method == "resources/read")
    return Service.readResource(member(Params, "uri"));
  if (Method.rfind("notifications/", 0) == 0)
    return nullptr;
  throw RpcError{-32601, "Method not found"};
}

} // namespace neverd::binmcp
