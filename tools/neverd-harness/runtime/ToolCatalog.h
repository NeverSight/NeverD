//===- ToolCatalog.h - User tool sources and grants -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Tool sources shared by the Harness and the external MCP gateway.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_TOOLCATALOG_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_TOOLCATALOG_H

#include "neverd/plugin/Manifest.h"

#include <QList>
#include <QString>
#include <QStringList>

namespace neverd::harness {
struct ToolSource {
  QString Id, Command, Manifest, Catalog;
  QStringList Arguments;
  bool Enabled = true, Harness = false, External = false;
  bool operator==(const ToolSource &) const = default;
};

/// Read only the user catalog. A missing catalog means no configured sources.
bool readToolCatalog(const QString &home, QList<ToolSource> &sources,
                     QString &error);
/// Check local files without executing a tool. Infer an omitted plugin ID.
bool inspectToolSource(ToolSource &source, QString &error);
bool readProcessSource(const ToolSource &source, plugin::Manifest &manifest,
                       plugin::Json &catalog, QString &error);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_TOOLCATALOG_H
