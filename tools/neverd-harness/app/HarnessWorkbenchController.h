//===- HarnessWorkbenchController.h - Workbench conversations ----*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_HARNESSWORKBENCHCONTROLLER_H
#define NEVERD_TOOLS_HARNESS_APP_HARNESSWORKBENCHCONTROLLER_H

#include "project/ProjectStore.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QVariantList>
#include <optional>

namespace neverd::harness {

/// Read-only until HarnessController opens the conversation with the
/// ordinary project lock. A preview never owns a live worker attachment.
struct WorkbenchConversation {
  static std::optional<WorkbenchConversation> open(const QString &dataDirectory,
                                                   const QJsonObject &binding,
                                                   QString &error);
  QVariantList execution(const QString &runId, QString &error) const;
  QString evidenceIssue(const QString &id) const;

  QString Directory, Name, Title;
  FingerprintResult Input;
  QJsonArray Messages;
  SessionIndex Index;

private:
  friend class HarnessController;
  std::optional<Project> Snapshot;
  QJsonObject SavedDraft;
};

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_HARNESSWORKBENCHCONTROLLER_H
