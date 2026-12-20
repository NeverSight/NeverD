//===- ToolHub.cpp - Shared Harness and gateway tool providers ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Import user-approved providers, not the Harness's private workspace actions.
/// NPH still owns activation, admission, cancellation and operation records.
//===----------------------------------------------------------------------===//

#include "ToolHub.h"

#include "Config.h"
#include "NphTools.h"
#include "StdioMcpClient.h"

#include "neverd/plugin/Config.h"
#include "neverd/tools/ProcessTools.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
QString publicName(const QString &source, const QString &tool) {
  auto name = source + "__" + tool;
  static const QRegularExpression invalid("[^a-zA-Z0-9_-]");
  if (name.size() <= kPublicToolNameCharacters && !name.contains(invalid))
    return name;
  // Never silently merge two names after replacing unsupported characters.
  const auto suffix =
      QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256)
          .toHex()
          .left(kToolNameDigestCharacters);
  return name.replace(invalid, "_")
             .left(kPublicToolNameCharacters - suffix.size() - 1) +
         "_" + QString::fromLatin1(suffix);
}

bool enabled(const ToolSource &source, bool external) {
  return source.Enabled && (external ? source.External : source.Harness);
}
} // namespace

// One process controller per consumer, only for sessions with process tools.
// Use the same Executor/ProcessActions as neverd-plugin-host tools.
struct ToolHub::Plugins {
  QTemporaryDir Output;
  plugin::Executor &Queue;
  plugin::HostServices Services;
  plugin::ProcessActions Actions;
  plugin::PluginCatalog Catalog;
  QTimer Poll;

  Plugins(plugin::Executor &queue, plugin::PluginHost &host,
          plugin::Actions &actions, plugin::Owner project)
      : Queue(queue),
        Services(host, [this](auto work) { Queue.post(std::move(work)); }, {}),
        Actions(host, actions, Queue,
                QFileInfo(Output.path()).filesystemFilePath(), {}, {}, {},
                &Services),
        Catalog(host, Actions, project) {
    Poll.setInterval(kToolProcessPollMs);
    QObject::connect(&Poll, &QTimer::timeout, &Poll, [this] {
      Queue.drain();
      Actions.poll();
      if (Actions.idle()) {
        Poll.stop();
        Queue.drain();
      }
    });
  }
};

ToolHub::ToolHub(NphTools &tools, QString home, bool external)
    : Consumer(tools), Home(std::move(home)), External(external) {}
ToolHub::~ToolHub() = default;

bool ToolHub::installPlugin(const ToolSource &source, QString &error) {
  plugin::Manifest manifest;
  plugin::Json catalog;
  if (!readProcessSource(source, manifest, catalog, error))
    return false;
  plugin::Diagnostic diagnostic;
  const auto &env = Consumer.Environment;
  if (!Processes) {
    Processes = std::make_unique<Plugins>(*Consumer.Control, Consumer.Host,
                                          Consumer.Actions, env.Project);
    if (!Processes->Output.isValid()) {
      error = Processes->Output.errorString();
      return false;
    }
    if (!Processes->Services.bind(env.Project, env.Context, false,
                                  diagnostic)) {
      error = QString::fromStdString(diagnostic.Message);
      return false;
    }
  }
  const auto owner = tools::installProcessTools(
      Processes->Catalog, Consumer.Registry, manifest, catalog, diagnostic);
  if (!owner) {
    error = QString::fromStdString(diagnostic.Message);
    return false;
  }
  PluginSources.insert(owner->id(), source.Id);
  return true;
}

bool ToolHub::installMcp(const ToolSource &source, StdioMcpClient &client,
                         QString &error) {
  for (const auto &entry : client.tools()) {
    const auto tool = entry.toObject();
    const auto hints = tool.value("annotations").toObject();
    if (hints.value("destructiveHint").toBool() ||
        hints.value("readOnlyHint") == QJsonValue(false))
      continue;
    const auto remote = tool.value("name").toString();
    const auto schema = tool.value("inputSchema").toObject();
    if (schema.value("type") != "object") {
      error =
          QCoreApplication::translate("neverd::harness::ToolCatalog",
                                      "Expected an object inputSchema for %1")
              .arg(remote);
      return false;
    }
    const auto name = publicName(source.Id, remote);
    if (!Consumer.addQuery(
            name, tool.value("description").toString(remote), schema,
            [&client, remote, external = External](auto call) {
              auto args =
                  NphTools::object(call->request().Parameters.at("arguments"));
              auto id = client.call(
                  remote, args, [call, external](QJsonObject result) {
                    if (result.contains("error"))
                      call->fail(
                          {"mcp_error",
                           result.value("error").toString().toStdString()},
                          result.value("cancelled").toBool());
                    else if (external)
                      NphTools::succeed(call, result);
                    else {
                      // Only MCP payload fields cross into a Harness turn. A
                      // provider's extension fields are not ND evidence
                      // receipts.
                      QJsonObject payload;
                      for (const auto *key :
                           {"content", "structuredContent", "isError"})
                        if (result.contains(key))
                          payload.insert(key, result.value(key));
                      NphTools::succeed(call, payload);
                    }
                  });
              if (id)
                call->onCancel([&client, id] { client.cancel(id); });
            },
            error))
      return false;
    McpSources.insert(name, source.Id);
  }
  return true;
}

void ToolHub::prepare(std::function<void(QString)> done) {
  QString error;
  if (!readToolCatalog(Home, Granted, error))
    return done(error);
  Granted.removeIf(
      [this](const auto &source) { return !enabled(source, External); });
  if (Granted.isEmpty())
    return done({});
  // Neither consumer gives third-party plugins an ND project service.
  Consumer.Environment.Context["loaded"] = false;
  if (External)
    Consumer.Environment.Context["profile"] = "gateway";
  for (const auto &source : std::as_const(Granted)) {
    if (!source.Command.isEmpty())
      ++Remaining;
    else if (!installPlugin(source, error))
      return done(source.Id + ": " + error);
  }
  if (!Remaining)
    return done({});
  Prepared = std::move(done);
  for (const auto &source : std::as_const(Granted)) {
    if (source.Command.isEmpty())
      continue;
    auto *client = new StdioMcpClient(this);
    client->start(source.Command, source.Arguments,
                  plugin::limits::kDefaultActionTimeoutMs / 1000,
                  [this, source, client](QJsonObject result) {
                    if (!Prepared)
                      return;
                    auto error = result.value("error").toString();
                    if (!error.isEmpty() || !installMcp(source, *client, error))
                      std::exchange(Prepared,
                                    nullptr)(source.Id + ": " + error);
                    else if (--Remaining == 0)
                      std::exchange(Prepared, nullptr)({});
                  });
  }
}

void ToolHub::refresh() {
  if (Granted.isEmpty())
    return;
  QList<ToolSource> current;
  QString error;
  if (!readToolCatalog(Home, current, error)) {
    Granted.clear();
    return;
  }
  // Only narrow an existing session. A replacement must be discovered anew.
  Granted.removeIf([&](const ToolSource &original) {
    return std::none_of(current.begin(), current.end(), [&](ToolSource source) {
      if (External)
        source.Harness = original.Harness;
      else
        source.External = original.External;
      return source == original;
    });
  });
}

plugin::Diagnostic ToolHub::policy(const tools::ToolInfo &tool) const {
  const auto owner = Consumer.Host.ownerOf(tool.Token);
  const auto id = owner == Consumer.Component
                      ? McpSources.value(QString::fromStdString(tool.Tool.Id))
                      : PluginSources.value(owner->id());
  if (id.isEmpty() && owner == Consumer.Component)
    return {};
  if (tool.Action.Effect != plugin::ActionEffect::Read ||
      tool.Tool.ContinuationOf)
    return {"unsupported_effect", "Only independent read tools are available"};
  for (const auto &source : Granted)
    if (source.Id == id)
      return {};
  return {"permission_denied",
          "The tool source has changed or access was revoked"};
}

QString ToolHub::name(const tools::ToolInfo &tool) const {
  const auto id = QString::fromStdString(tool.Tool.Id);
  const auto owner = Consumer.Host.ownerOf(tool.Token);
  return owner == Consumer.Component
             ? id
             : publicName(PluginSources.value(owner->id()), id);
}

void ToolHub::pollPlugins() {
  if (Processes && !Processes->Poll.isActive() && !Processes->Actions.idle())
    Processes->Poll.start();
}

void ToolHub::shutdown(std::function<void()> done) {
  Prepared = {};
  if (!Processes)
    return done();
  Processes->Actions.shutdown(std::move(done));
  Processes->Poll.start();
}
} // namespace neverd::harness
