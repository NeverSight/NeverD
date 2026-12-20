//===- ToolCatalog.cpp - User tool sources and grants --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read configured sources from the Harness home, never from an open project.
//===----------------------------------------------------------------------===//

#include "ToolCatalog.h"

#include "Config.h"
#include "platform/AppPaths.h"
#include "project/ProjectStore.h"

#include "neverd/plugin/Config.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <string>
#include <utility>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ToolCatalog)
};

bool validId(const QString &id, QString &error) {
  static const QRegularExpression pattern(
      QStringLiteral("\\A[A-Za-z][A-Za-z0-9_.-]{0,31}\\z"));
  if (pattern.match(id).hasMatch() && !id.contains("__"))
    return true;
  error = Text::tr("Expected a tool source ID of 1-32 ASCII letters, digits, "
                   "'.', '-' or '_', starting with a letter and without '__'.");
  return false;
}

bool validPaths(const ToolSource &source, QString &error) {
  const auto local = [](const QString &path) {
    return QDir::isAbsolutePath(path) && !path.startsWith(':') &&
           !path.contains(QChar::Null) && !isRemotePath(path);
  };
  if (source.Command.isEmpty()
          ? !local(source.Manifest) || !local(source.Catalog)
          : !local(source.Command)) {
    error = Text::tr(
        "Tool commands, manifests and catalogs require absolute local paths.");
    return false;
  }
  if (!source.Command.isEmpty() &&
      QFileInfo(source.Command) ==
          QFileInfo(QCoreApplication::applicationFilePath())) {
    error = Text::tr("The Harness cannot run itself as an MCP provider.");
    return false;
  }
  if (source.Arguments.size() > plugin::limits::kMaxArguments ||
      std::any_of(
          source.Arguments.begin(), source.Arguments.end(),
          [](const QString &arg) { return arg.contains(QChar::Null); })) {
    error = Text::tr("Invalid or excessive MCP arguments.");
    return false;
  }
  return true;
}

bool decode(const QJsonObject &record, ToolSource &source, QString &error) {
  source.Id = record.value("id").toString();
  if (!validId(source.Id, error))
    return false;
  const auto invalid = [&] {
    error =
        Text::tr("Invalid tool source configuration for %1.").arg(source.Id);
    return false;
  };
  for (auto key : {"enabled", "agent", "external"})
    if (record.contains(key) && !record.value(key).isBool())
      return invalid();
  source.Enabled = record.value("enabled").toBool(source.Enabled);
  source.Harness = record.value("agent").toBool();
  source.External = record.value("external").toBool();

  auto fields = record;
  for (auto key : {"id", "type", "enabled", "agent", "external"})
    fields.remove(key);
  if (record.value("type") == "mcp") {
    if (fields.take("transport") != "stdio")
      return invalid();
    source.Command = fields.take("command").toString();
    const auto args = fields.take("args");
    if (!args.isUndefined() && !args.isArray())
      return invalid();
    for (const auto &arg : args.toArray()) {
      if (!arg.isString())
        return invalid();
      source.Arguments.append(arg.toString());
    }
  } else if (record.value("type") == "process-plugin") {
    source.Manifest = fields.take("manifest").toString();
    source.Catalog = fields.take("catalog").toString();
  } else {
    return invalid();
  }
  if (!fields.isEmpty() ||
      (source.Command.isEmpty() && source.Manifest.isEmpty()))
    return invalid();
  return validPaths(source, error);
}
} // namespace

bool readToolCatalog(const QString &home, QList<ToolSource> &sources,
                     QString &error) {
  sources.clear();
  if (!QDir::isAbsolutePath(home)) {
    error = Text::tr("The tool catalog requires an absolute Harness home.");
    return false;
  }
  const auto path = QDir(home).filePath("tools.json");
  if (!QFileInfo::exists(path))
    return true;
  QJsonObject root;
  if (!ProjectStore::readJson(path, root, error))
    return false;
  if (root.size() != 2 || root.value("version") != kStorageVersion ||
      !root.value("providers").isArray() ||
      root.value("providers").toArray().size() > plugin::limits::kMaxPlugins) {
    error = Text::tr("Invalid tool catalog: %1").arg(path);
    return false;
  }
  QList<ToolSource> loaded;
  QSet<QString> ids;
  for (const auto &entry : root.value("providers").toArray()) {
    ToolSource source;
    if (!decode(entry.toObject(), source, error))
      return false;
    if (ids.contains(source.Id)) {
      error = Text::tr("Duplicate tool source ID: %1").arg(source.Id);
      return false;
    }
    ids.insert(source.Id);
    loaded.append(std::move(source));
  }
  sources = std::move(loaded);
  return true;
}

bool readProcessSource(const ToolSource &source, plugin::Manifest &manifest,
                       plugin::Json &catalog, QString &error) {
  std::string why;
  auto declaration = plugin::loadManifest(
      QFileInfo(source.Manifest).filesystemFilePath(), why);
  if (!declaration || !declaration->GuiLibrary.empty()) {
    error = declaration ? Text::tr("Expected a process plugin.")
                        : QString::fromStdString(why);
    return false;
  }
  QFile file(source.Catalog);
  if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly) ||
      file.size() > plugin::limits::kMaxManifestBytes) {
    error =
        Text::tr("Cannot read plugin tools catalog or file is too large: %1")
            .arg(source.Catalog);
    return false;
  }
  catalog = plugin::parseJson(
      file.read(plugin::limits::kMaxManifestBytes).toStdString());
  // installProcessTools owns the detailed declarations and action bindings.
  if (!catalog.is_object() || !catalog.contains("schema") ||
      catalog.at("schema") != "neverd.tools.v1" || !catalog.contains("tools") ||
      !catalog.at("tools").is_array() || catalog.at("tools").empty()) {
    error = Text::tr("Invalid plugin tools catalog: %1").arg(source.Catalog);
    return false;
  }
  manifest = std::move(*declaration);
  return true;
}

bool inspectToolSource(ToolSource &source, QString &error) {
  if (!validPaths(source, error))
    return false;
  if (source.Command.isEmpty()) {
    plugin::Manifest manifest;
    plugin::Json catalog;
    if (!readProcessSource(source, manifest, catalog, error))
      return false;
    if (source.Id.isEmpty())
      source.Id = QString::fromStdString(manifest.Id);
  } else {
    const QFileInfo command(source.Command);
    if (!command.isFile() || !command.isExecutable()) {
      error = Text::tr("Tool command is not an executable file: %1")
                  .arg(source.Command);
      return false;
    }
  }
  return validId(source.Id, error);
}
} // namespace neverd::harness
