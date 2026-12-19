//===- Gateway.cpp - External MCP tool gateway ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Adapt one frozen, externally authorized NPH tool set to MCP over stdio.
//===----------------------------------------------------------------------===//

#include "Gateway.h"

#include "ClientListing.h"
#include "ToolCommands.h"
#include "bridge/Stdio.h"
#include "client/HarnessProtocol.h"
#include "common/transport/Json.h"
#include "runtime/NphTools.h"

#include "neverd/plugin/Config.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QUuid>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace neverd::harness {
namespace {
using transport::Json;

Json failure(const Json &id, int code, const std::string &message) {
  return {{"jsonrpc", "2.0"},
          {"id", id},
          {"error", {{"code", code}, {"message", message}}}};
}

Json toolResult(const QJsonObject &data, bool mcp) {
  const auto error = data.value("error");
  if (mcp && !error.isString())
    return NphTools::json(data);
  Json result;
  std::string text;
  if (error.isString()) {
    result["isError"] = true;
    text = error.toString().toStdString();
  } else {
    result["structuredContent"] = NphTools::json(data);
    text = result["structuredContent"].dump();
  }
  result["content"] =
      Json::array({{{"type", "text"}, {"text", std::move(text)}}});
  return result;
}

class Gateway final : public QObject {
public:
  explicit Gateway(const QString &home)
      : Home(home), Registration(desktopRegistration()),
        Tools("gateway", QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

  bool frame(const QByteArray &bytes) {
    Json request;
    try {
      request = transport::parseJson(bytes.toStdString(),
                                     plugin::limits::kMaxFrameBytes);
    } catch (const transport::Error &) {
      post(failure(nullptr, -32700, "Invalid JSON frame"));
      return !WriteFailed;
    }
    dispatch(std::move(request));
    return !WriteFailed;
  }

  void close(bool invalid) {
    if (invalid && !WriteFailed)
      post(failure(nullptr, -32700, "Invalid stdio frame"));
    ExitCode = invalid || WriteFailed ? 1 : 0;
    Pending.clear();
    if (Current == State::Stopped)
      QCoreApplication::exit(*ExitCode);
    else if (Current != State::Stopping)
      stopTools();
  }

private:
  enum class State {
    New,
    Preparing,
    AwaitInitialized,
    Ready,
    Stopping,
    Stopped
  };
  struct Tool {
    Json Listed;
    bool Mcp;
  };
  QString Home;
  QByteArray Registration;
  std::unique_ptr<QLockFile> Listing;
  NphTools Tools;
  State Current = State::New;
  std::map<std::string, Tool> Catalog;
  std::map<std::string, QString> Pending;
  quint64 Serial = 0;
  bool WriteFailed = false;
  std::optional<int> ExitCode;

  // A failed handshake must release already started providers even if the
  // client keeps stdin open. EOF can arrive before retirement finishes.
  void stopTools() {
    Current = State::Stopping;
    Tools.close([this] {
      Current = State::Stopped;
      if (ExitCode)
        QCoreApplication::exit(*ExitCode);
    });
  }

  void post(const Json &message, bool listing = false) {
    QByteArray bytes;
    try {
      bytes = QByteArray::fromStdString(
          transport::serializeJson(message, wire::kMaxFrameBytes - 1));
    } catch (const transport::Error &) {
      listing = false;
      bytes = QByteArray::fromStdString(
          failure(message.at("id"), -32603,
                  "MCP response exceeds the frame limit")
              .dump());
    }
    if (!writeStdio(bytes + '\n'))
      WriteFailed = true;
    else if (listing && !Listing && !Registration.isEmpty())
      Listing = holdListing(Home, Registration,
                            QJsonDocument::fromJson(bytes)
                                .object()
                                .value("result")
                                .toObject()
                                .value("tools")
                                .toArray());
  }

  void reply(const Json &id, Json result, bool listing = false) {
    post({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}},
         listing);
  }

  void initialize(const Json &id, Json &params) {
    if (Current != State::New)
      return post(failure(id, -32600, "Session already initialized"));
    if (!params["protocolVersion"].is_string() ||
        !params["capabilities"].is_object() ||
        !params["clientInfo"].is_object())
      return post(failure(id, -32602, "Missing initialization parameters"));
    // The Tool Center's own fresh discovery is never client evidence.
    if (params["clientInfo"]["name"] == "neverd-harness")
      Registration.clear();
    const auto version =
        params["protocolVersion"] == "2025-06-18" ? "2025-06-18" : "2025-11-25";
    Current = State::Preparing;
    Tools.prepareHub(Home, true, [this, id, version](QString error) {
      if (Current != State::Preparing)
        return;
      QJsonArray tools;
      if (error.isEmpty() && Tools.activate(error))
        tools = Tools.resolve(1, error, {});
      if (!error.isEmpty()) {
        stopTools();
        return post(failure(id, -32603, error.toStdString()));
      }
      for (const auto &entry : tools) {
        const auto tool = entry.toObject();
        const auto name = tool.value("name").toString().toStdString();
        Catalog.emplace(
            name,
            Tool{{{"name", name},
                  {"description",
                   tool.value("description").toString().toStdString()},
                  {"_meta",
                   {{"neversight.dev/source",
                     tool.value("mcp").toBool() ? "mcp" : "process-plugin"}}},
                  {"inputSchema",
                   NphTools::json(tool.value("input_schema").toObject())}},
                 tool.value("mcp").toBool()});
      }
      Current = State::AwaitInitialized;
      reply(id, {{"protocolVersion", version},
                 {"capabilities", {{"tools", {{"listChanged", false}}}}},
                 {"serverInfo",
                  {{"name", "neverd-harness-gateway"},
                   {"version",
                    QCoreApplication::applicationVersion().toStdString()}}}});
    });
  }

  void notify(const Json &method, Json &params) {
    if (method == "notifications/initialized" &&
        Current == State::AwaitInitialized)
      Current = State::Ready;
    if (method == "notifications/cancelled") {
      auto call = Pending.extract(params["requestId"].dump());
      if (!call.empty())
        Tools.cancel(call.mapped());
    }
  }

  void call(const Json &id, Json &params) {
    if (!params["name"].is_string() ||
        (params.contains("arguments") && !params["arguments"].is_object()))
      return post(failure(id, -32602, "Invalid tool parameters"));
    const auto &name = params["name"].get_ref<const std::string &>();
    const auto tool = Catalog.find(name);
    if (tool == Catalog.end())
      return post(failure(id, -32602, "Unknown tool"));
    if (Pending.size() >= plugin::limits::kMaxOutstandingQueries)
      return post(failure(id, -32000, "Too many pending requests"));
    // NPH deduplicates within a frozen set. Wire IDs may be reused after
    // completion, and a cancelled call can finish after its replacement.
    const auto callId = QString::number(++Serial);
    Pending.emplace(id.dump(), callId);
    Tools.call({callId, QString::fromStdString(name),
                NphTools::object(params.value("arguments", Json::object()))},
               [this, id, callId, mcp = tool->second.Mcp](QJsonObject result) {
                 const auto pending = Pending.find(id.dump());
                 if (pending == Pending.end() || pending->second != callId)
                   return;
                 Pending.erase(pending);
                 reply(id, toolResult(result, mcp));
               });
  }

  void dispatch(Json request) {
    if (!request.is_object() || request["jsonrpc"] != "2.0")
      return post(failure(nullptr, -32600, "Invalid request"));
    // The gateway sends no requests of its own. Do not answer a response.
    if (!request.contains("method") && request.contains("id") &&
        (request.contains("result") || request.contains("error")))
      return;
    const auto &method = request["method"];
    const bool notification = !request.contains("id");
    const auto &id = request["id"];
    if (!method.is_string() ||
        (!notification && !id.is_string() && !id.is_number_integer()))
      return post(failure(nullptr, -32600, "Invalid request"));
    auto params = request.value("params", Json::object());
    if (notification) {
      if (params.is_object())
        notify(method, params);
      return;
    }
    if (!params.is_object())
      return post(failure(id, -32602, "Invalid params"));
    if (Pending.contains(id.dump()))
      return post(failure(id, -32600, "Duplicate request id"));
    if (method == "ping")
      return reply(id, Json::object());
    if (method == "initialize")
      return initialize(id, params);
    if (Current != State::Ready)
      return post(failure(id, -32002, "Initialize the MCP session first"));
    if (method == "tools/list") {
      if (params.contains("cursor"))
        return post(failure(id, -32602, "Unknown tool cursor"));
      Json tools = Json::array();
      for (const auto &[name, tool] : Catalog)
        tools.push_back(tool.Listed);
      return reply(id, {{"tools", std::move(tools)}}, true);
    }
    if (method == "tools/call")
      return call(id, params);
    post(failure(id, -32601, "Method not found"));
  }
};
} // namespace

int runGateway(const QString &home) {
  // The client registration marker does not belong to downstream servers.
  Gateway server(home);
  qunsetenv(kGatewayRegistrationVar);
  return serveStdio(
      server,
      [&server](const QByteArray &frame) { return server.frame(frame); },
      [&server](bool invalid) { server.close(invalid); });
}
} // namespace neverd::harness
