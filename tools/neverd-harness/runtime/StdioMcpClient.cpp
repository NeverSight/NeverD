//===- StdioMcpClient.cpp - One local MCP session -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One process, one complete tool catalog and independent request lifetimes.
//===----------------------------------------------------------------------===//

#include "StdioMcpClient.h"

#include "common/transport/Json.h"
#include "common/transport/McpProtocol.h"
#include "models/ModelProfile.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <string_view>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::StdioMcpClient)
};
} // namespace

StdioMcpClient::StdioMcpClient(QObject *parent) : QObject(parent) {
#ifdef Q_OS_WIN
  Process.setCreateProcessArgumentsModifier(
      [](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
      });
#endif
  Startup.setSingleShot(true);
  connect(&Startup, &QTimer::timeout, this, [this] {
    fail(Text::tr("MCP startup and tool discovery timed out."));
  });
  connect(&Process, &QProcess::readyReadStandardOutput, this,
          &StdioMcpClient::readOutput);
  // Never mix provider diagnostics into the model or gateway response.
  connect(&Process, &QProcess::readyReadStandardError, this,
          [this] { Process.readAllStandardError(); });
  connect(&Process, &QProcess::errorOccurred, this, [this](auto) {
    fail(Text::tr("MCP process: %1").arg(Process.errorString()));
  });
  connect(&Process, &QProcess::finished, this, [this](int code, auto) {
    fail(Text::tr("MCP process exited (%1).").arg(code));
  });
}

StdioMcpClient::~StdioMcpClient() {
  Process.disconnect(this);
  if (Process.state() != QProcess::NotRunning) {
    Process.kill();
    Process.waitForFinished(model_limits::kProcessExitWaitMs);
  }
}

void StdioMcpClient::start(const QString &executable,
                           const QStringList &arguments, int timeoutSeconds,
                           Done ready, const QJsonObject &capabilities) {
  connect(
      &Process, &QProcess::started, this,
      [this, capabilities] { initialize(capabilities); },
      Qt::SingleShotConnection);
  TimeoutMs = timeoutSeconds * 1000;
  OnReady = std::move(ready);
  Startup.start(TimeoutMs);
  Process.setWorkingDirectory(QFileInfo(executable).absolutePath());
  Process.start(executable, arguments);
}

void StdioMcpClient::initialize(const QJsonObject &capabilities) {
  request("initialize",
          {{"protocolVersion", mcp::kPreviousVersion},
           {"capabilities", capabilities},
           {"clientInfo",
            QJsonObject{{"name", "neverd-harness"}, {"version", "0.1"}}}},
          [this](QJsonObject result) {
            if (result.contains("error"))
              return fail(result["error"].toString());
            const auto version = result.value("protocolVersion");
            if (version != mcp::kPreviousVersion &&
                version != mcp::kCurrentVersion)
              return fail(Text::tr("Unsupported MCP protocol version."));
            if (!send({{"jsonrpc", "2.0"},
                       {"method", "notifications/initialized"}}))
              return fail(Text::tr("Cannot initialize the MCP connection."));
            ServerCapabilities = result.value("capabilities").toObject();
            listTools({});
          });
}

void StdioMcpClient::listTools(const QString &cursor) {
  QJsonObject params;
  if (!cursor.isEmpty())
    params["cursor"] = cursor;
  request("tools/list", params, [this](QJsonObject result) {
    if (result.contains("error"))
      return fail(result["error"].toString());
    if (!result["tools"].isArray())
      return fail(Text::tr("Malformed MCP tool list."));
    for (const auto &tool : result["tools"].toArray()) {
      const auto name = tool.toObject().value("name").toString();
      if (name.isEmpty() || Names.contains(name))
        return fail(Text::tr("Missing or repeated MCP tool name."));
      Names.insert(name);
      Tools.append(tool);
    }
    if (result.contains("nextCursor")) {
      const auto next = result["nextCursor"].toString();
      if (next.isEmpty() || Cursors.contains(next))
        return fail(Text::tr("Missing or repeated MCP tool cursor."));
      Cursors.insert(next);
      return listTools(next);
    }
    Startup.stop();
    Cursors.clear();
    Ready = true;
    auto done = std::exchange(OnReady, nullptr);
    done({{"ready", true}, {"capabilities", ServerCapabilities}});
  });
}

bool StdioMcpClient::send(const QJsonObject &message) {
  const auto frame =
      QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
  return frame.size() + Process.bytesToWrite() <=
             model_limits::kMaxResponseBytes &&
         Process.write(frame) == frame.size();
}

qint64 StdioMcpClient::request(const QString &method, const QJsonObject &params,
                               Done done) {
  const auto id = ++NextId;
  QTimer *timer = nullptr;
  // Discovery has one deadline across all pages, not one per cursor.
  if (Ready) {
    timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this,
            [this, id] { cancelRequest(id, true); });
    timer->start(TimeoutMs);
  }
  Pending.insert(id, Request{std::move(done), timer});
  if (!send({{"jsonrpc", "2.0"},
             {"id", id},
             {"method", method},
             {"params", params}})) {
    fail(Text::tr(
        "Unable to queue the MCP request within the transport limit."));
    return 0;
  }
  return id;
}

void StdioMcpClient::readOutput() {
  Buffer += Process.readAllStandardOutput();
  QPointer<StdioMcpClient> guard(this);
  while (guard && (Ready || OnReady)) {
    const auto end = Buffer.indexOf('\n');
    if ((end < 0 ? Buffer.size() : end) > model_limits::kMaxResponseBytes)
      return fail(Text::tr("MCP response exceeds the size limit."));
    if (end < 0)
      return;
    if (!Ready && (DiscoveryBytes += end + 1) > model_limits::kMaxResponseBytes)
      return fail(Text::tr("MCP tool discovery exceeds the size limit."));
    const auto line = Buffer.left(end);
    Buffer.remove(0, end + 1);
    if (line.trimmed().isEmpty())
      continue;
    try {
      // Use the shared transport's UTF-8, nesting and duplicate-key checks.
      transport::parseJson(std::string_view(line.constData(), line.size()),
                           model_limits::kMaxResponseBytes);
    } catch (const transport::Error &error) {
      return fail(QString::fromUtf8(error.what()));
    }
    const auto response = QJsonDocument::fromJson(line).object();
    if (response["jsonrpc"] != "2.0")
      return fail(Text::tr("Malformed MCP JSON-RPC message."));
    // Server requests have their own ID space. Never consume an outstanding
    // caller's request ID for a ping or an unsupported client capability.
    if (response.contains("method")) {
      if (!response["method"].isString())
        return fail(Text::tr("Malformed MCP method."));
      if (response.contains("id")) {
        QJsonObject reply{{"jsonrpc", "2.0"}, {"id", response["id"]}};
        if (response["method"] == "ping")
          reply["result"] = QJsonObject{};
        else
          reply["error"] = QJsonObject{
              {"code", -32601}, {"message", "Client capability not supported"}};
        if (!send(reply))
          return fail(Text::tr("Cannot send MCP client response."));
      }
      continue;
    }
    const auto id = response["id"].toInteger(-1);
    if (id <= 0 || id > NextId ||
        response.contains("result") == response.contains("error"))
      return fail(Text::tr("Malformed MCP response."));
    auto request = Pending.take(id);
    if (!request.Complete)
      continue; // A reply after cancellation or timeout.
    if (request.Timer)
      request.Timer->deleteLater();
    if (response.contains("error")) {
      const auto message =
          response["error"].toObject().value("message").toString();
      request.Complete(
          {{"error",
            message.isEmpty() ? Text::tr("MCP request failed.") : message}});
    } else if (!response["result"].isObject() ||
               response["result"].toObject().contains("error"))
      request.Complete({{"error", Text::tr("Malformed MCP result object.")}});
    else
      request.Complete(response["result"].toObject());
  }
}

qint64 StdioMcpClient::call(const QString &tool, const QJsonObject &arguments,
                            Done done) {
  if (!Ready || !Names.contains(tool)) {
    done({{"error", Text::tr("MCP tool is unavailable.")}});
    return 0;
  }
  return request(
      "tools/call", {{"name", tool}, {"arguments", arguments}},
      [done = std::move(done)](QJsonObject result) {
        if (!result.contains("error") &&
            (!result["content"].isArray() ||
             (result.contains("structuredContent") &&
              !result["structuredContent"].isObject()) ||
             (result.contains("isError") && !result["isError"].isBool())))
          return done({{"error", Text::tr("Malformed MCP tool result.")}});
        done(result);
      });
}

qint64 StdioMcpClient::readResource(const QString &uri, Done done) {
  if (!Ready) {
    done({{"error", Text::tr("MCP session is unavailable.")}});
    return 0;
  }
  return request("resources/read", {{"uri", uri}}, std::move(done));
}

void StdioMcpClient::close(std::function<void()> done) {
  Process.disconnect(this);
  Ready = false;
  if (Process.state() == QProcess::NotRunning)
    return done();
  connect(&Process, &QProcess::finished, this, std::move(done));
  Process.closeWriteChannel();
}

void StdioMcpClient::cancel(qint64 id) {
  if (Ready)
    cancelRequest(id, false);
}

void StdioMcpClient::cancelRequest(qint64 id, bool timeout) {
  auto request = Pending.take(id);
  if (!request.Complete)
    return;
  request.Timer->deleteLater();
  send({{"jsonrpc", "2.0"},
        {"method", "notifications/cancelled"},
        {"params", QJsonObject{{"requestId", id}}}});
  if (timeout)
    request.Complete(
        {{"error",
          Text::tr(
              "MCP request timed out; computation may still be finishing.")}});
  else
    request.Complete(
        {{"error",
          Text::tr(
              "MCP request cancelled; computation may still be finishing.")},
         {"cancelled", true}});
}

void StdioMcpClient::fail(const QString &error) {
  Ready = false;
  Startup.stop();
  Process.disconnect(this);
  if (Process.state() != QProcess::NotRunning)
    Process.kill();
  auto pending = std::exchange(Pending, {});
  if (auto done = std::exchange(OnReady, nullptr))
    return done({{"error", error}});
  for (auto &request : pending)
    request.Timer->deleteLater();
  for (auto &request : pending)
    request.Complete({{"error", error}});
}
} // namespace neverd::harness
