//===- HarnessEvidenceController.cpp - Object-bound evidence inspection
//-----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "HarnessController.h"
#include "common/binary/ResourceLimits.h"
#include "runtime/EvidenceCapture.h"
#include "runtime/WorkbenchLink.h"

#include <QHash>
#include <QJsonDocument>
#include <QUuid>

namespace neverd::harness {
namespace {
static_assert(limits::binary_tools::kDocumentTableBytes <= kMaxPreviewBytes);

const QHash<QString, QString> kInspectionTools{
    {"c", "read_decompilation"},
    {"disasm", "read_disassembly"},
    {"xrefs", "list_xrefs"},
    {"cfg", "read_cfg"},
    {"script-list", "list_script_code"},
    {"script-read", "read_script_code"}};

bool scriptInspection(const QString &representation) {
  return representation == "script-list" || representation == "script-read";
}

// The object is always the one registered in the project. A script query
// names only a logical member, function and page, never a file or an RVA.
bool scriptArguments(const QString &query, bool list, QJsonObject &arguments) {
  const auto document = QJsonDocument::fromJson(query.toUtf8());
  if (!document.isObject())
    return false;
  arguments = document.object();
  const bool matches = list && arguments.value("part") == "matches";
  if (list && (matches != arguments.contains("view") ||
               (matches && arguments.value("filter").toString().isEmpty())))
    return false;
  for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it) {
    const auto key = it.key();
    const auto value = it.value();
    if (key == "component" || key == "offset" || (!list && key == "function")) {
      if (value.toInt(-1) < 0)
        return false;
    } else if (list && key == "part") {
      if (value != "components" && value != "functions" && !matches)
        return false;
    } else if (list && key == "filter") {
      if (!value.isString())
        return false;
    } else if ((!list || matches) && key == "view") {
      if (value != "source" && value != "instructions")
        return false;
    } else {
      return false;
    }
  }
  return true;
}
} // namespace

bool HarnessController::openEvidence(const QString &id, qint64 offset) {
  const auto *project = findProject(ActiveId);
  if (!project)
    return false;
  QJsonObject value;
  QString error;
  if (!EvidenceStore::read(*project, id, value, error, offset,
                           EvidenceStore::View::Reader)) {
    emit operationError(error);
    return false;
  }
  Workbenches = {};
  // These are presentation hints only. Each action re-reads the saved
  // record and verifies it again against the selected destination.
  value.remove("workbenches");
  const auto representation = kInspectionTools.key(value["tool"].toString());
  value["representation"] = representation;
  const bool script = scriptInspection(representation);
  value["hasDocumentLocation"] =
      script && !workbench::desktopDocument(value).isEmpty();
  value.remove("documentLocation");
  if (script) {
    value["address"] = "";
    value.remove("location");
    value.remove("attachedLocation");
  }
  const bool verified = !script && workbench::verifiedLocation(value);
  value["hasWorkbenchLocation"] = verified;
  value["workbenchHint"] =
      verified || script ? QString{} : historicalEvidence();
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
  QJsonObject arguments;
  if (scriptInspection(representation)) {
    if (!scriptArguments(query, representation == "script-list", arguments)) {
      emit operationError(tr("Invalid script inspection parameters."));
      return;
    }
    // Count Unicode characters like the worker, not UTF-16 code units.
    constexpr int limit = limits::binary_tools::kToolsFilterMaxLength;
    if (arguments.value("filter").toString().toUcs4().size() > limit) {
      emit operationError(
          tr("Use at most %1 characters for this search.").arg(limit));
      return;
    }
  } else if (!kInspectionTools.contains(representation) ||
             query.trimmed().isEmpty()) {
    emit operationError(
        tr("Choose an analysis object and enter a function name or address."));
    return;
  } else {
    arguments["address"] = query.trimmed();
    if (representation == "c") {
      arguments["representation"] = "c";
      arguments["exact"] = true;
    }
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
  const auto run = [owner, target, engine, arguments,
                    tool = kInspectionTools[representation],
                    finish](const QJsonObject &ready) {
    if (ready.contains("error")) {
      finish(ready);
      return;
    }
    // AnalysisSession::call checks the live provider's read-only catalog.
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
