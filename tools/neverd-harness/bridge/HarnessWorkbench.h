//===- HarnessWorkbench.h - Attached workbench conversation ------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Serve a workbench-bound conversation through the Harness CLI.

#ifndef NEVERD_TOOLS_HARNESS_BRIDGE_HARNESSWORKBENCH_H
#define NEVERD_TOOLS_HARNESS_BRIDGE_HARNESSWORKBENCH_H

#include "app/HarnessController.h"
#include "app/HarnessWorkbenchController.h"

#include <QJsonArray>
#include <QList>
#include <QUuid>
#include <functional>
#include <optional>

namespace neverd::harness {
class HarnessWorkbench final : public QObject {
public:
  HarnessWorkbench(const QString &home,
                   std::function<void(const QJsonObject &)> publish);
  void bind(const QJsonObject &context);
  std::optional<QJsonValue> dispatch(const QString &method,
                                     const QJsonArray &args);
  ShutdownStatus prepareShutdown();

private:
  void fail(const QString &text, bool fatal = false);
  void announceReady();
  void finishPreparation();
  void prepare(const QString &attachment);
  void publishMessages();
  void manageChat(const QString &method, const QJsonArray &args);
  void publishExecution(const QString &runId, qsizetype first,
                        const QJsonArray &rows);
  void readExecution(const QString &runId);
  void navigateEvidence(const QString &id);
  void publishState();

  HarnessController Controller;
  std::function<void(const QJsonObject &)> Publish;
  QJsonObject Binding, PublishedState;
  QJsonArray Published;
  // Parallel to Published: a changed suffix invalidates just its edit keys.
  QList<QUuid> EditKeys;
  std::optional<WorkbenchConversation> Preview;
  bool Prepared = false;
  bool AnalysisReady = false;
  bool Ready = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_BRIDGE_HARNESSWORKBENCH_H
