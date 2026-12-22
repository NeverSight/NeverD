//===- HarnessReviewController.cpp - Explicit reviewed ND writes
//------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "HarnessController.h"
#include "platform/AppPaths.h"
#include "project/ResearchPlan.h"
#include "runtime/ChangeReview.h"
#include "runtime/WorkbenchLink.h"

#include <QDir>
#include <QFileInfo>

namespace neverd::harness {
QString HarnessController::resolveWorker() const {
  return findWorkerExecutable(GuiPath, McpPath);
}
bool HarnessController::projectHasAnalysis(const QString &projectId) const {
  if (InspectionJobs.contains(projectId))
    return true;
  for (const auto &id : SessionIndexes.value(projectId).Ids)
    if (const auto *runtime = Runtimes.value({projectId, id});
        runtime && (runtime->running() || runtime->hasExperts() ||
                    runtime->reviewPending()))
      return true;
  for (const auto &id : projectSideChatIds(projectId)) {
    const auto *chat = SideChats.value(projectId + '/' + id);
    if (chat->running() || chat->hasExperts() || chat->reviewPending())
      return true;
  }
  return false;
}
QVariantList HarnessController::changes() {
  const auto *project = findProject(ActiveId);
  if (!project)
    return {};
  QString error;
  auto result = ChangeReview::list(*project, error);
  if (!error.isEmpty())
    emit operationError(error);
  return result;
}
QVariantMap HarnessController::researchPlan(bool side) {
  const auto *project = findProject(ActiveId);
  if (!project || (side && !sideChat()))
    return {};
  QString error;
  QJsonObject plan;
  if (!ResearchPlan::read(*project,
                          side ? sideChat()->id() : activeSession().Id, plan,
                          error)) {
    emit operationError(error);
    return {};
  }
  return plan.toVariantMap();
}
void HarnessController::refreshResearch() { emit reviewChanged(); }
void HarnessController::proposeRename(const QString &id, const QString &name) {
  const auto *project = findProject(ActiveId);
  QJsonObject record;
  QString error;
  if (!project || reviewBusy() || evidenceBusy() || name.trimmed().isEmpty() ||
      Evidence["id"] != id)
    return;
  if (!EvidenceStore::read(*project, id, record, error))
    return emit operationError(error);
  if (!workbench::verifiedLocation(record))
    return emit operationError(historicalEvidence());
  const auto worker = resolveWorker();
  if (worker.isEmpty())
    return emit operationError(
        tr("Could not find the matching neverd-worker. In "
           "settings, give the full path of the NeverD MCP "
           "server or workbench installation."));
  InspectionJobs.insert(project->Id);
  emit evidenceChanged();
  ChangeReview::propose(
      *project,
      {{"object_id", record["objectId"]},
       {"kind", "rename"},
       {"after", name.trimmed()},
       {"address", record["address"]},
       {"rationale", tr("Proposed from saved evidence.")},
       {"evidence_ids", QJsonArray{id}}},
      worker, Profile.TimeoutSeconds, this,
      [this, projectId = project->Id](const QJsonObject &result) {
        InspectionJobs.remove(projectId);
        if (ActiveId != projectId)
          return;
        emit evidenceChanged();
        emit reviewChanged();
        if (result.contains("error"))
          emit operationError(result["error"].toString());
        else
          emit notice(tr("Rename proposed. Open Changes to review it."));
      });
}

bool HarnessController::applyChange(const QString &id, bool undo) {
  return startChange(id, undo, false);
}
bool HarnessController::reviewInGui(const QString &id) {
  return startChange(id, false, true);
}
bool HarnessController::startChange(const QString &id, bool undo, bool live) {
  const auto *project = findProject(ActiveId);
  if (!project)
    return false;
  QJsonObject proposal;
  for (const auto &entry : changes())
    if (entry.toMap()["id"] == id)
      proposal = QJsonObject::fromVariantMap(entry.toMap());
  const auto *object = findObject(*project, proposal["objectId"].toString());
  if (!object)
    return false;
  const auto sourcePath = QFileInfo(object->Path).canonicalFilePath();
  QSet<QString> affected;
  for (const auto &candidate : Projects)
    for (const auto &target : candidate.Objects)
      if (QFileInfo(target.Path).canonicalFilePath() == sourcePath)
        affected.insert(candidate.Id);
  for (const auto &projectId : affected)
    if (WritingProjects.contains(projectId) || projectHasAnalysis(projectId)) {
      emit operationError(tr("An analysis, side chat or evidence query is "
                             "still running for this object. Finish or stop "
                             "it before applying changes."));
      return false;
    }
  const auto worker = resolveWorker();
  if (!live && worker.isEmpty()) {
    emit operationError(tr("Could not find the matching neverd-worker. In "
                           "settings, give the full path of the NeverD MCP "
                           "server or workbench installation."));
    return false;
  }
  const Project owner = *project;
  WritingProjects.unite(affected);
  for (const auto &projectId : affected) {
    for (const auto &sessionId : SessionIndexes.value(projectId).Ids) {
      const SessionKey session{projectId, sessionId};
      pauseSessionGoal(session);
      if (auto *runtime = Runtimes.value(session))
        runtime->retireEngines();
    }
    for (const auto &chatId : projectSideChatIds(projectId))
      SideChats[projectId + '/' + chatId]->retireEngines();
    for (const auto &key : Inspectors.keys())
      if (key.startsWith(projectId + '/'))
        delete Inspectors.take(key);
  }
  emit reviewChanged();
  const auto finished = [this, affected](const QJsonObject &result) {
    WritingProjects.subtract(affected);
    emit reviewChanged();
    if (result.contains("error"))
      emit operationError(result["error"].toString());
    else if (result["status"] != "cancelled")
      emit notice(result["status"] == "undone" ? tr("Change undone and saved.")
                  : result["status"] == "no_change"
                      ? tr("NeverD already matches the proposal; nothing "
                           "was changed.")
                      : tr("Change applied and saved."));
    for (const auto &projectId : affected)
      for (const auto &sessionId : SessionIndexes.value(projectId).Ids)
        dispatchQueuedInput({projectId, sessionId});
  };
  if (live)
    ChangeReview::reviewLive(owner, id, Profile.TimeoutSeconds, this, finished);
  else
    ChangeReview::apply(owner, id, undo, worker, Profile.TimeoutSeconds, this,
                        finished);
  return true;
}
void HarnessController::dismissChange(const QString &id) {
  const auto *project = findProject(ActiveId);
  if (!project || reviewBusy())
    return;
  QString error;
  if (!ChangeReview::dismiss(*project, id, error))
    emit operationError(error);
  emit reviewChanged();
}
} // namespace neverd::harness
