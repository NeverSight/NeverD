//===- HarnessArmModesController.cpp - Asserted ARM function modes --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The object action that shows and saves ARM/Thumb function modes.
///
/// Saving writes beside the object's file, as an accepted change does, so
/// the same rule holds: nothing reads the object while it is rewritten, and
/// every engine that had it open starts anew.
///
//===----------------------------------------------------------------------===//

#include "HarnessController.h"
#include "runtime/ArmFunctionModes.h"

#include <QFileInfo>

namespace neverd::harness {
void HarnessController::readFunctionModes(const QString &projectId,
                                          const QString &objectId) {
  const auto *project = findProject(projectId);
  const auto *object = project ? findObject(*project, objectId) : nullptr;
  if (!object)
    return;
  const auto request = ++FunctionModesRequest;
  FunctionModes = {{"projectId", projectId},
                   {"objectId", objectId},
                   {"name", object->Name},
                   {"state", "reading"}};
  emit functionModesChanged();
  const auto answer = [this, request](const QJsonObject &result) {
    if (request != FunctionModesRequest)
      return;
    if (result.contains("error")) {
      FunctionModes["state"] = "failed";
      FunctionModes["error"] = result["error"];
    } else if (!result["supported"].toBool()) {
      FunctionModes["state"] = "unsupported";
      FunctionModes["error"] = arm_function_modes::unsupported();
    } else {
      FunctionModes["state"] = "ready";
      FunctionModes["text"] = result["text"];
    }
    emit functionModesChanged();
  };
  const auto worker = resolveWorker();
  if (worker.isEmpty()) {
    answer({{"error", tr("Could not find the matching neverd-worker. In "
                         "settings, give the full path of the NeverD MCP "
                         "server or workbench installation.")}});
    return;
  }
  arm_function_modes::read(worker, *object, Profile.TimeoutSeconds, this,
                           answer);
}

void HarnessController::applyFunctionModes(const QString &projectId,
                                           const QString &objectId,
                                           const QString &text) {
  const auto *project = findProject(projectId);
  const auto *object = project ? findObject(*project, objectId) : nullptr;
  if (!object)
    return;
  const auto request = ++FunctionModesRequest;
  FunctionModes = {{"projectId", projectId},
                   {"objectId", objectId},
                   {"name", object->Name},
                   {"state", "failed"},
                   {"text", text}};
  const auto refuse = [this](const QString &why) {
    FunctionModes["error"] = why;
    emit functionModesChanged();
  };
  const auto modes = arm_function_modes::parse(text);
  if (!modes) {
    refuse(tr("Enter each hexadecimal function address once, followed by "
              ":arm or :thumb. Separate entries with commas."));
    return;
  }
  // NeverD keeps the choice beside the file, so every project that holds
  // the file is affected.
  const auto sourcePath = QFileInfo(object->Path).canonicalFilePath();
  QSet<QString> affected{projectId};
  for (const auto &candidate : Projects)
    for (const auto &target : candidate.Objects)
      if (QFileInfo(target.Path).canonicalFilePath() == sourcePath)
        affected.insert(candidate.Id);
  for (const auto &id : affected)
    if (WritingProjects.contains(id) || projectHasAnalysis(id)) {
      refuse(tr("An analysis, side chat or evidence query is still running "
                "for this object. Finish or stop it before changing how the "
                "object is loaded."));
      return;
    }
  const auto worker = resolveWorker();
  if (worker.isEmpty()) {
    refuse(tr("Could not find the matching neverd-worker. In settings, give "
              "the full path of the NeverD MCP server or workbench "
              "installation."));
    return;
  }
  const AnalysisObject target = *object;
  WritingProjects.unite(affected);
  for (const auto &id : affected) {
    for (const auto &sessionId : SessionIndexes.value(id).Ids) {
      const SessionKey session{id, sessionId};
      pauseSessionGoal(session);
      if (auto *runtime = Runtimes.value(session))
        runtime->retireEngines();
    }
    for (const auto &chatId : projectSideChatIds(id))
      SideChats[id + '/' + chatId]->retireEngines();
    for (const auto &key : Inspectors.keys())
      if (key.startsWith(id + '/'))
        delete Inspectors.take(key);
  }
  FunctionModes["state"] = "saving";
  emit reviewChanged();
  emit functionModesChanged();
  arm_function_modes::apply(
      worker, target, *modes, Profile.TimeoutSeconds, this,
      [this, affected, request](const QJsonObject &result) {
        WritingProjects.subtract(affected);
        emit reviewChanged();
        if (request == FunctionModesRequest) {
          if (result.contains("error")) {
            FunctionModes["state"] = "failed";
            FunctionModes["error"] = result["error"];
          } else {
            FunctionModes["state"] = "saved";
            FunctionModes["text"] = result["text"];
            FunctionModes["decoded"] = result["decoded"];
            FunctionModes["more"] = result["more"];
          }
          emit functionModesChanged();
        }
        if (!result.contains("error"))
          emit notice(tr("Function modes saved. New analysis reads the "
                         "object with them."));
        for (const auto &id : affected)
          for (const auto &sessionId : SessionIndexes.value(id).Ids)
            dispatchQueuedInput({id, sessionId});
      });
}
} // namespace neverd::harness
