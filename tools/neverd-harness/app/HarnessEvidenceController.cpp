//===- HarnessEvidenceController.cpp - Object-bound evidence inspection
//-----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "HarnessController.h"
#include "runtime/EvidenceCapture.h"
#include "runtime/WorkbenchLink.h"

#include <QHash>
#include <QUuid>

namespace neverd::harness {
namespace {
const QHash<QString, QString> kInspectionTools{{"c", "read_decompilation"},
                                               {"disasm", "read_disassembly"},
                                               {"xrefs", "list_xrefs"},
                                               {"cfg", "read_cfg"}};
} // namespace

bool HarnessController::openEvidence(const QString &id, qint64 offset) {
  const auto *project = findProject(ActiveId);
  if (!project)
    return false;
  QJsonObject value;
  QString error;
  if (!EvidenceStore::read(*project, id, value, error, offset)) {
    emit operationError(error);
    return false;
  }
  Workbenches = {};
  // These are presentation hints only. Each action re-reads the saved
  // record and verifies it again against the selected destination.
  value.remove("workbenches");
  value["representation"] = kInspectionTools.key(value["tool"].toString());
  const bool verified = workbench::verifiedLocation(value);
  value["hasWorkbenchLocation"] = verified;
  value["workbenchHint"] = verified ? QString{} : historicalEvidence();
  Evidence = value;
  emit evidenceChanged();
  emit evidenceOpened(id, value["objectName"].toString() + " · " +
                              value["tool"].toString());
  return true;
}
void HarnessController::inspectObject(const QString &objectId,
                                      const QString &query,
                                      const QString &representation) {
  const auto *project = findProject(ActiveId);
  const auto *object = project ? findObject(*project, objectId) : nullptr;
  if (!object || WritingProjects.contains(ActiveId) ||
      InspectionJobs.contains(ActiveId))
    return;
  if (!kInspectionTools.contains(representation) || query.trimmed().isEmpty()) {
    emit operationError(
        tr("Choose an analysis object and enter a function name or address."));
    return;
  }
  const auto mcp = resolveMcp();
  const auto executable = mcp.isEmpty() ? resolveWorker() : mcp;
  if (executable.isEmpty()) {
    emit operationError(tr("Cannot find the NeverD worker or the configured "
                           "external MCP server."));
    return;
  }
  const Project owner = *project;
  const AnalysisObject target = *object;
  const QString key = owner.Id + '/' + objectId;
  InspectionJobs.insert(owner.Id);
  emit evidenceChanged();
  const auto transport = mcp.isEmpty() ? AnalysisSession::Transport::Worker
                                       : AnalysisSession::Transport::Mcp;
  auto *engine = Inspectors.value(key);
  if (!engine || !engine->readyFor(executable, target, transport)) {
    if (engine)
      engine->deleteLater();
    engine = new AnalysisSession(this);
    Inspectors[key] = engine;
  }
  const auto finish = [this, owner](const QJsonObject &result) {
    InspectionJobs.remove(owner.Id);
    if (owner.Id != ActiveId)
      return;
    emit evidenceChanged();
    if (result.contains("error"))
      emit operationError(result["error"].toString());
    else if (result["evidence_id"].isString())
      openEvidence(result["evidence_id"].toString());
  };
  const auto run = [owner, target, engine, query, representation,
                    tool = kInspectionTools[representation],
                    finish](const QJsonObject &ready) {
    if (ready.contains("error")) {
      finish(ready);
      return;
    }
    QJsonObject arguments{{"address", query.trimmed()}};
    if (representation == "c") {
      arguments["representation"] = "c";
      arguments["exact"] = true;
    }
    engine->call(
        tool, arguments,
        [owner, target, engine, tool, arguments, finish](QJsonObject result) {
          EvidenceCapture::captureAndSave(
              engine, owner, target,
              QUuid::createUuid().toString(QUuid::WithoutBraces), tool,
              arguments, result, finish);
        });
  };
  if (engine->ready())
    run({});
  else
    engine->start(executable, target, transport, Profile.TimeoutSeconds, run);
}
} // namespace neverd::harness
