//===- NphTools.h - Harness consumer of shared ND tools ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind model-visible actions to an exact NPH registration set per model step.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_NPHTOOLS_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_NPHTOOLS_H
#include "models/ProviderCodec.h"

#include "neverd/plugin/Config.h"
#include "neverd/plugin/Executor.h"
#include "neverd/tools/ToolRegistry.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <functional>
#include <memory>

namespace neverd::harness {
// Per-run ceiling for agent tools. Full still requires the usual grants.
enum class ToolAccess { Full, ReadOnly, ChatOnly };

class ToolHub;
class NphTools final : public QObject {
public:
  using Done = std::function<void(QJsonObject)>;
  using Handler = plugin::Actions::Handler;
  using Availability = std::function<bool()>;
  NphTools(QString project, QString session, QObject *parent = nullptr);
  ~NphTools() override;
  void prepareHub(const QString &home, bool external,
                  std::function<void(QString)> done);
  bool add(const QString &name, const QString &description,
           const QJsonArray &parameters, Handler handler, QString &error,
           plugin::ActionEffect effect = plugin::ActionEffect::Read,
           bool concurrent = false, Availability available = {});
  /// Register a query whose parameter contract is owned by its provider.
  bool addQuery(const QString &name, const QString &description,
                const QJsonObject &schema, Handler handler, QString &error,
                Availability available = {});
  void defer(const QString &name, QStringList aliases);
  void setAccess(ToolAccess access) { Access = access; }
  bool chatOnly() const { return Access == ToolAccess::ChatOnly; }
  bool readOnly() const { return Access == ToolAccess::ReadOnly; }
  void setEager(bool value) { Eager = value; }
  bool concurrent(const QString &name) const {
    return Concurrent.contains(name);
  }
  bool activate(QString &error);
  QJsonArray resolve(int step, QString &error, const QString &initialRequest,
                     bool projectFileOnly = false);
  void call(const ModelToolCall &call, Done done);
  void cancel(const QString &id);
  void cancel();
  /// Retire the tools asynchronously. Notify only a still-live session.
  void close(std::function<void()> done);
  std::function<void(QJsonObject, plugin::ActionEffect)> Receipt;
  static QJsonObject
  stringParameter(const QString &id, const QString &title,
                  int maxLength = plugin::limits::kMaxParameterCharacters);
  static plugin::Json json(const QJsonObject &object);
  static QJsonObject object(const plugin::Json &value);
  static void succeed(const std::shared_ptr<plugin::ActionCall> &call,
                      const QJsonObject &result);

private:
  std::shared_ptr<plugin::Executor> Control;
  plugin::PluginHost Host;
  plugin::Actions Actions;
  tools::Environment Environment;
  tools::ToolRegistry Registry;
  plugin::Owner Component;
  tools::ResolvedTools Set;
  QString Session, SetupError;
  QHash<QString, Availability> Available;
  QHash<QString, plugin::Registration> Tokens;
  QHash<QString, plugin::Registration> Loaded, Searchable;
  QStringList LoadedOrder;
  QHash<QString, QStringList> Aliases;
  QHash<QString, QJsonObject> QuerySchemas;
  QHash<QString, QJsonObject> ParameterSchemas;
  struct SearchEntry {
    QString Name, Description;
  };
  QList<SearchEntry> Deferred;
  QHash<QString, Done> Pending;
  QHash<QString, QString> Operations;
  friend class ToolHub;
  std::unique_ptr<ToolHub> Hub;
  QSet<QString> Concurrent;
  ToolAccess Access = ToolAccess::Full;
  bool Eager = false;

  QJsonObject search(const QString &query);
  void load(const QString &name, const plugin::Registration &token);
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_NPHTOOLS_H
