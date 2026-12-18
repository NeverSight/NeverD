//===- ToolHub.h - User tool sources in one NPH session --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind explicitly granted tools to the existing consumer's registry.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_TOOLHUB_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_TOOLHUB_H

#include "ToolCatalog.h"

#include "neverd/tools/ToolRegistry.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <functional>
#include <memory>

namespace neverd::harness {
class NphTools;
class StdioMcpClient;
class ToolHub final : public QObject {
public:
  ToolHub(NphTools &tools, QString home, bool external);
  ~ToolHub() override;
  void prepare(std::function<void(QString)> done);
  void shutdown(std::function<void()> done);
  bool external() const { return External; }
  void refresh();
  plugin::Diagnostic policy(const tools::ToolInfo &tool) const;
  QString name(const tools::ToolInfo &tool) const;
  void pollPlugins();

private:
  struct Plugins;
  bool installPlugin(const ToolSource &source, QString &error);
  bool installMcp(const ToolSource &source, StdioMcpClient &client,
                  QString &error);
  NphTools &Consumer;
  QString Home;
  bool External;
  std::unique_ptr<Plugins> Processes;
  QHash<QString, QString> McpSources;
  QHash<quint64, QString> PluginSources;
  QList<ToolSource> Granted;
  std::function<void(QString)> Prepared;
  int Remaining = 0;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_TOOLHUB_H
