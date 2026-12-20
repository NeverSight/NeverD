//===- ToolCommands.cpp - Harness tool management commands ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Edit the same user-owned list from the CLI and Harness settings.
//===----------------------------------------------------------------------===//

#include "ToolCommands.h"

#include "Config.h"
#include "runtime/ToolCatalog.h"

#include "neverd/plugin/Config.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QTextStream>
#include <algorithm>
#include <cstdio>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ToolCatalog)
};

constexpr auto Usage =
    "neverd-harness tools [--data-dir DIR] [--language CODE] list | doctor\n"
    "neverd-harness tools add-mcp ID -- /absolute/program [ARG ...]\n"
    "neverd-harness tools add-plugin /path/plugin.json --catalog "
    "/path/tools.json [--id ID]\n"
    "neverd-harness tools grant|revoke ID agent|external\n"
    "neverd-harness tools enable|disable|remove ID";

QJsonArray providers(const QList<ToolSource> &sources, bool forStorage) {
  QJsonArray records;
  for (const auto &source : sources) {
    QJsonObject record{{"id", source.Id},
                       {"enabled", source.Enabled},
                       {"agent", source.Harness},
                       {"external", source.External}};
    if (!source.Command.isEmpty()) {
      record["type"] = "mcp";
      record["transport"] = "stdio";
      record["command"] = source.Command;
      if (forStorage)
        record["args"] = QJsonArray::fromStringList(source.Arguments);
    } else {
      record["type"] = "process-plugin";
      record["manifest"] = source.Manifest;
      record["catalog"] = source.Catalog;
    }
    records.append(record);
  }
  return records;
}

bool save(const QString &home, const QList<ToolSource> &sources,
          QString &error) {
  const QJsonObject root{{"version", kStorageVersion},
                         {"providers", providers(sources, true)}};
  const auto bytes = QJsonDocument(root).toJson();
  if (bytes.size() > kMaxStateBytes) {
    error = Text::tr("Tool catalog exceeds the Harness state size limit.");
    return false;
  }
  // Unlike a list response, the on-disk catalog contains private arguments.
  QSaveFile file(QDir(home).filePath("tools.json"));
  if (!file.open(QIODevice::WriteOnly) ||
      !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
      file.write(bytes) != bytes.size() || !file.commit()) {
    error = Text::tr("Cannot save tool catalog: %1").arg(file.errorString());
    return false;
  }
  return true;
}

bool parseAddition(const QStringList &args, ToolSource &source) {
  if (args.first() == "add-mcp") {
    if (args.size() < 4 || args[2] != "--")
      return false;
    source.Id = args[1];
    source.Command = args[3];
    source.Arguments = args.mid(4);
    return true;
  }
  if (args.size() != 4 && args.size() != 6)
    return false;
  source.Manifest = args[1];
  for (int index = 2; index < args.size(); index += 2) {
    if (args[index] == "--catalog" && source.Catalog.isEmpty())
      source.Catalog = args[index + 1];
    else if (args[index] == "--id" && source.Id.isEmpty())
      source.Id = args[index + 1];
    else
      return false;
  }
  return !source.Catalog.isEmpty();
}
} // namespace

QVariantMap toolCommand(const QString &home, const QStringList &arguments) {
  const auto fail = [](const QString &message) {
    return QVariantMap{{"error", message}};
  };
  const auto action = arguments.value(0);
  const bool inspect = action == "list" || action == "doctor";
  const bool add = action == "add-mcp" || action == "add-plugin";
  const bool grant = action == "grant" || action == "revoke";
  const bool toggle = action == "enable" || action == "disable";
  ToolSource incoming;
  if (!((inspect && arguments.size() == 1) ||
        (add && parseAddition(arguments, incoming)) ||
        (grant && arguments.size() == 3 &&
         (arguments[2] == "agent" || arguments[2] == "external")) ||
        ((toggle || action == "remove") && arguments.size() == 2)))
    return fail(Usage);

  QString error;
  if (add && !inspectToolSource(incoming, error))
    return fail(error);
  QLockFile lock(QDir(home).filePath("tools.lock"));
  if (!inspect && (!QDir().mkpath(home) || !lock.tryLock()))
    return fail(Text::tr("Cannot lock the Harness tool catalog for editing."));
  QList<ToolSource> sources;
  if (!readToolCatalog(home, sources, error))
    return fail(error);
  if (action == "doctor") {
    for (auto &source : sources)
      if (!inspectToolSource(source, error))
        return fail(source.Id + ": " + error);
  }
  if (!inspect) {
    const auto id = add ? incoming.Id : arguments.at(1);
    auto source = std::find_if(sources.begin(), sources.end(),
                               [&](const auto &item) { return item.Id == id; });
    if (add) {
      if (source != sources.end())
        return fail(Text::tr("Duplicate tool source ID: %1").arg(id));
      if (sources.size() >= plugin::limits::kMaxPlugins)
        return fail(Text::tr("Tool source limit reached."));
      sources.append(incoming);
    } else if (source == sources.end()) {
      return fail(Text::tr("Unknown tool source ID: %1").arg(id));
    } else if (grant) {
      if (arguments[2] == "agent")
        source->Harness = action == "grant";
      else
        source->External = action == "grant";
    } else if (toggle) {
      source->Enabled = action == "enable";
    } else {
      sources.erase(source);
    }
    if (!save(home, sources, error))
      return fail(error);
  }
  return {{"providers", providers(sources, false).toVariantList()}};
}

int runToolCommand(const QString &home, const QStringList &arguments) {
  if (arguments == QStringList{"--help"} || arguments == QStringList{"-h"}) {
    QTextStream(stdout) << Text::tr(
                               "Manage Harness tool sources and permissions.")
                        << Qt::endl
                        << Usage << Qt::endl;
    return 0;
  }
  const auto result = toolCommand(home, arguments);
  if (result.contains("error")) {
    QTextStream(stderr) << result.value("error").toString() << Qt::endl;
    return 1;
  }
  const auto output = QJsonDocument::fromVariant(result).toJson();
  QTextStream(stdout) << QString::fromUtf8(output);
  return 0;
}
} // namespace neverd::harness
