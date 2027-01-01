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

#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QUuid>
#include <QVariantMap>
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
  void publishPrompts(const QString &method, const QString &active,
                      const QString &target);
  void manageChat(const QString &method, const QJsonArray &args);
  QJsonObject chatTask(const QString &method, const QJsonArray &args);
  void publishExecution(const QString &runId, qsizetype first,
                        const QJsonArray &rows);
  void readExecution(const QString &runId);
  void navigateEvidence(const QString &id);
  void publishQueue();
  bool changeQueue(const QJsonArray &args);
  bool submit(const QString &text, const QJsonObject &context,
              const QString &mode,
              const QJsonValue &effort = QJsonValue::Undefined,
              const QJsonArray &uploads = {});
  void publishState();

  HarnessController Controller;
  std::function<void(const QJsonObject &)> Publish;
  // Only set while a synchronous action is being accepted or rejected.
  QString *ActionError = nullptr;
  QJsonObject GoalPreview;
  QString AdvisorServer;
  QJsonObject Binding, PublishedState;
  QJsonArray Published;
  QString ImageDirectory;
  QHash<QString, QPair<qsizetype, QJsonObject>> ImageKeys;
  // Only one consecutive batch is staged. Never write partial uploads to a
  // draft or accept a reference to an arbitrary file from the plugin.
  struct ImageBatch {
    QString Id, Session;
    QJsonArray Uploads;
  };
  ImageBatch Batch;
  // Private IDs are resolved here, never sent to the plugin.
  // Parallel to Published: a changed suffix invalidates just its edit keys.
  QList<QUuid> EditKeys;
  // As for transcript edits, queue operations use opaque display handles.
  QJsonArray PublishedQueue;
  QStringList QueueKeys;
  bool QueuePaused = false;
  std::optional<WorkbenchConversation> Preview;
  bool Prepared = false;
  bool AnalysisReady = false;
  bool Ready = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_BRIDGE_HARNESSWORKBENCH_H
