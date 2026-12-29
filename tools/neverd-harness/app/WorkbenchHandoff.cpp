//===- WorkbenchHandoff.cpp - Desktop observations -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Route observations to the active Harness investigation.

#include "Address.h"
#include "HarnessController.h"
#include "platform/AppPaths.h"
#include "runtime/WorkbenchLink.h"

#include <QFileInfo>
#include <QLocalSocket>
#include <QUuid>

namespace neverd::harness {
QString HarnessController::historicalEvidence() {
  return tr("Historical evidence only: no verified location in a matching "
            "workbench project.");
}

void HarnessController::openEvidenceInGui(const QString &id, int choice) {
  const auto session = activeSession();
  const auto *project = findProject(ActiveId);
  QJsonObject record;
  QString error;
  if (!project || Evidence["id"] != id)
    return;
  if (!EvidenceStore::read(*project, id, record, error, 0,
                           EvidenceStore::View::Reader))
    return emit operationError(error);
  const auto *object = findObject(*project, record["objectId"].toString());
  QString uri;
  const auto historical = historicalEvidence();
  const auto position = workbench::desktopDocument(record);
  if (!object ||
      (position.isEmpty() && !workbench::verifiedLocation(record, &uri)))
    return emit operationError(historical);
  // The picker can outlive both a file replacement and an open session.
  // Recheck the input on the same background path as the first lookup;
  // never redirect a confirmed choice to a different or relaunched peer.
  if (choice >= Workbenches.size())
    return emit operationError(historical);
  const auto selected =
      choice >= 0 ? Workbenches.at(choice).toObject() : QJsonObject{};
  if (!Workbenches.isEmpty()) {
    Workbenches = {};
    Evidence.remove("workbenches");
    emit evidenceChanged();
  }
  workbench::find(
      this, *object, position.isEmpty() ? "location" : "document",
      selected.isEmpty() ? findDesktopExecutable(GuiPath) : QString{},
      Profile.TimeoutSeconds,
      [this, record, session, historical, selected, position,
       uri](const QJsonArray &matches, const QString &issue) {
        if (session != activeSession() || Evidence["id"] != record["id"])
          return;
        if (issue == "mismatch")
          return emit operationError(tr("The input is a different build. The "
                                        "saved evidence was not opened."));
        if (!selected.isEmpty()) {
          for (const auto &value : matches) {
            const auto peer = value.toObject();
            if (peer["server"] == selected["server"] &&
                peer["generation"] == selected["generation"] &&
                peer["project"] == selected["project"] &&
                peer["revision"] == selected["revision"])
              return linkWorkbench(peer, record, session, uri);
          }
          return emit operationError(historical);
        }
        if (matches.isEmpty())
          return emit operationError(historical);
        const auto first = matches.first().toObject();
        if (matches.size() == 1 &&
            (!position.isEmpty() ||
             QFileInfo(first["project"].toString()).canonicalFilePath() ==
                 record["analysisProject"]))
          return linkWorkbench(first, record, session, uri);
        Workbenches = matches;
        QJsonArray choices;
        for (const auto &value : matches) {
          const auto peer = value.toObject();
          choices.append(peer["project"].toString() + " · " +
                         QString::number(peer["pid"].toInteger()));
        }
        Evidence["workbenches"] = choices;
        emit evidenceChanged();
      });
}

void HarnessController::linkWorkbench(const QJsonObject &peer,
                                      const QJsonObject &record,
                                      const SessionKey &session,
                                      const QString &uri) {
  const auto location = record["location"].toObject();
  const auto *project = findProject(ActiveId);
  if (!project || !findObject(*project, record["objectId"].toString()))
    return;
  const auto position = workbench::desktopDocument(record);
  if (!position.isEmpty()) {
    if (peer["document"] != position["document"] ||
        peer["sha256"] != record["sha256"] ||
        peer["revision"] != record["revision"])
      return emit operationError(historicalEvidence());
    workbench::send(
        this, peer, {{"kind", "document"}, {"position", position}},
        Profile.TimeoutSeconds,
        [this, session, id = record["id"]](const QJsonObject &message) {
          if (session == activeSession() && Evidence["id"] == id &&
              message["status"] != "revealed")
            emit operationError(
                message["message"].toString(historicalEvidence()));
        });
    return;
  }
  const auto destination = project->Name + " · " +
                           activeProject()["sessionTitle"].toString() + " · " +
                           record["objectName"].toString() + "\n" +
                           session.ProjectId + "/" + session.Id;
  QJsonObject request{{"kind", "location"},
                      {"uri", uri},
                      {"state", location["state"]},
                      {"destination", destination},
                      {"evidence", record["id"]}};
  // The ordinary deep link locates the target, not a row in a stored
  // result. A supporting workbench can also show its live references.
  if (record["tool"] == "list_xrefs") {
    const auto arguments = record["arguments"].toObject();
    request["references"] = arguments.contains("direction")
                                ? arguments.value("direction")
                                : QJsonValue("to");
  }
  auto *socket = workbench::send(
      this, peer, request, Profile.TimeoutSeconds,
      [this, record, session, peer](const QJsonObject &message) {
        if (session != activeSession())
          return;
        if (message["status"] == "linked")
          emit notice(tr("Workbench linked. Use the chat panel to send a "
                         "selection back."));
        else if (message["status"] == "observation" &&
                 message["project"] == peer["project"] &&
                 message["revision"] == peer["revision"])
          receiveObservation(message, record, session);
        else
          emit operationError(
              message["message"].toString(historicalEvidence()));
      });
  connect(this, &HarnessController::workspaceChanged, socket,
          [this, session, socket] {
            if (session != activeSession())
              socket->abort();
          });
}

void HarnessController::receiveObservation(const QJsonObject &message,
                                           const QJsonObject &record,
                                           const SessionKey &session) {
  const auto *project = findProject(session.ProjectId);
  const auto *object =
      project ? findObject(*project, record["objectId"].toString()) : nullptr;
  if (!object || object->Sha256 != record["sha256"] ||
      message["question"].toString().isEmpty() ||
      !gui::addressValue(message["address"]) ||
      !gui::addressValue(message["rva"]))
    return;
  auto evidence = EvidenceStore::descriptor(
      *project, *object, QUuid::createUuid().toString(QUuid::WithoutBraces),
      "workbench_selection", {}, {});
  evidence["address"] = message["address"];
  evidence["revision"] = message["revision"];
  evidence["analysisProject"] =
      QFileInfo(message["project"].toString()).canonicalFilePath();
  evidence["sourceEvidence"] = record["id"];
  evidence["sessionId"] = session.Id;
  evidence["location"] =
      QJsonObject{{"rva", message["rva"]},
                  {"state", record["location"].toObject()["state"]},
                  {"revision", message["revision"]},
                  {"view", "disasm"}};
  const auto text =
      message["question"].toString() + "\n\n" + message["text"].toString();
  QString error;
  if (!EvidenceStore::save(*project, evidence, text, error))
    return emit operationError(error);
  auto reference = EvidenceStore::reference(evidence);
  reference["text"] = message["question"];
  auto conversation = activeConversation();
  auto context = conversation["context"].toArray();
  context.append(reference);
  conversation["context"] = context;
  const auto draftText = draft();
  conversation["draft"] =
      (draftText.isEmpty() ? QString() : draftText + "\n\n") +
      message["question"].toString();
  if (commitConversation(session, conversation))
    emit notice(tr("Selection added to the investigation draft. Nothing was "
                   "sent to a model."));
}
} // namespace neverd::harness
