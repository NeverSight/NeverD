//===- WorkbenchHandoff.cpp - Desktop observations -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "WorkbenchHandoff.h"

#include "Config.h"
#include "DeepLink.h"
#include "HarnessController.h"
#include "InstanceServer.h"
#include "platform/AppPaths.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QThread>
#include <QUuid>
#include <QtConcurrentRun>

namespace neverd::harness {
using gui::InstanceServer;
namespace workbench {
QString historicalEvidence() {
  return QCoreApplication::translate(
      "neverd::harness::HarnessController",
      "Historical evidence only: no verified location in a matching workbench "
      "project.");
}
namespace {
QJsonArray peers(const QString &hash, qint64 launched) {
  QStringList endpoints;
  for (const auto &instance : InstanceServer::discover())
    if (!launched || instance.pid == launched)
      endpoints.append(instance.server);
  const auto replies =
      InstanceServer::requestMany(endpoints, {{"cmd", "get_info"}});
  QJsonArray result;
  for (qsizetype i = 0; i < replies.size(); ++i) {
    if (!replies[i])
      continue;
    auto info = *replies[i];
    if (info["loaded"].toBool() && info["sha256"] == hash &&
        !info["generation"].toString().isEmpty() &&
        !info["revision"].toString().isEmpty()) {
      info["server"] = endpoints[i];
      result.append(info);
    }
  }
  return result;
}

// A matching project can be open in an older workbench. It is not a
// handoff destination, and is not a reason to launch another writer.
QJsonArray capable(const QJsonArray &matches, const QString &operation) {
  QJsonArray result;
  for (const auto &entry : matches) {
    const auto handoff = entry.toObject()["handoff"].toObject();
    const auto actions = handoff["operations"].toArray();
    if (handoff["version"] != InstanceServer::HandoffVersion ||
        !actions.contains(operation))
      continue;
    if ((operation == "rename" || operation == "undo") &&
        !actions.contains("receipt"))
      continue;
    result.append(entry);
  }
  return result;
}
} // namespace
void find(QObject *owner, const AnalysisObject &object,
          const QString &operation, const QString &launcher, int timeoutSeconds,
          std::function<void(QJsonArray, QString)> done) {
  using Result = std::pair<QJsonArray, QString>;
  auto *watcher = new QFutureWatcher<Result>(owner);
  QObject::connect(watcher, &QFutureWatcher<Result>::finished, owner,
                   [watcher, done] {
                     watcher->deleteLater();
                     const auto [matches, error] = watcher->result();
                     done(matches, error);
                   });
  watcher->setFuture(QtConcurrent::run([object, operation, launcher,
                                        timeoutSeconds]() -> Result {
    const bool present = QFileInfo::exists(object.Path);
    if (present &&
        ProjectStore::fingerprint(object.Path).Sha256 != object.Sha256)
      return {{}, "mismatch"};
    const auto matches = peers(object.Sha256, 0);
    if (!matches.isEmpty() || launcher.isEmpty() || !present)
      return {capable(matches, operation), {}};
    // Never dispatch an unqualified link on startup. Bind to the exact
    // launched instance after it has loaded, then use the normal verifier.
    qint64 pid = 0;
    if (!QProcess::startDetached(launcher, {"--", object.Path},
                                 QFileInfo(launcher).absolutePath(), &pid) ||
        pid <= 0)
      return {};
    QDeadlineTimer deadline(timeoutSeconds * 1000);
    do {
      const auto opened = peers(object.Sha256, pid);
      if (!opened.isEmpty())
        return {capable(opened, operation), {}};
      QThread::msleep(kClientStatusPollMs);
    } while (!deadline.hasExpired());
    return {};
  }));
}

QLocalSocket *send(QObject *owner, const QJsonObject &peer, QJsonObject request,
                   int timeoutSeconds, Reply done) {
  auto *socket = new QLocalSocket(owner);
  socket->setReadBufferSize(limits::gui::kInstanceServerMaxReplyBytes + 1);
  request["cmd"] = "handoff";
  for (auto key : {"project", "sha256", "generation", "revision"})
    request[key] = peer[key];
  const auto bytes = QJsonDocument(request).toJson(QJsonDocument::Compact);
  auto *timer = new QTimer(socket);
  timer->setSingleShot(true);
  auto finish = [socket, timer, done](const QJsonObject &reply) {
    timer->stop();
    socket->disconnect();
    socket->deleteLater();
    done(reply);
  };
  QObject::connect(socket, &QLocalSocket::readyRead, socket,
                   [socket, done, finish, timer] {
                     while (socket->canReadLine()) {
                       const auto message =
                           QJsonDocument::fromJson(socket->readLine()).object();
                       if (message["status"] == "linked" ||
                           message["status"] == "observation") {
                         timer->stop();
                         done(message);
                       } else
                         return finish(message);
                     }
                     if (socket->bytesAvailable() >
                         limits::gui::kInstanceServerMaxReplyBytes)
                       finish({});
                   });
  const auto lost = [timer, finish, socket] {
    if (timer->isActive())
      finish({});
    else
      socket->deleteLater();
  };
  // The writer may have exited after discovery. Until connected no request
  // could have reached it; only a later disconnect needs receipt recovery.
  const auto unavailable = QObject::connect(
      socket, &QLocalSocket::errorOccurred, socket, [socket, finish] {
        finish({{"status", "rejected"}, {"message", socket->errorString()}});
      });
  QObject::connect(
      socket, &QLocalSocket::connected, socket,
      [socket, bytes, finish, unavailable, lost] {
        QObject::disconnect(unavailable);
        QObject::connect(socket, &QLocalSocket::errorOccurred, socket, lost);
        QObject::connect(socket, &QLocalSocket::disconnected, socket, lost);
        if (bytes.size() + 1 > limits::gui::kInstanceServerMaxRequestBytes)
          return finish({{"status", "rejected"},
                         {"message",
                          QCoreApplication::translate(
                              "neverd::harness::HarnessController",
                              "Desktop request exceeds the instance limit.")}});
        socket->write(bytes + '\n');
      });
  QObject::connect(timer, &QTimer::timeout, socket, [finish] { finish({}); });
  timer->start(timeoutSeconds * 1000);
  socket->connectToServer(peer["server"].toString());
  return socket;
}
} // namespace workbench

namespace {
bool verifiedLocation(const QJsonObject &record, const QJsonObject &location) {
  return record["complete"].toBool() && record["successful"].toBool() &&
         !record["revision"].toString().isEmpty() &&
         record["revision"] == location["revision"] &&
         (location["view"] == "pseudocode" || location["view"] == "graph" ||
          location["view"] == "disasm");
}
} // namespace

QJsonObject HarnessController::attachedEvidenceLocation() const {
  const auto location = Evidence["attachedLocation"].toObject();
  const auto *runtime = Runtimes.value(activeSession());
  if (!runtime || WorkbenchAttachment.isEmpty() ||
      !verifiedLocation(Evidence, location) ||
      !gui::addressValue(location["address"]) ||
      !runtime->ownsAttachedSession(Evidence["objectId"].toString(),
                                    Evidence["analysisSession"].toString()))
    return {};
  return location;
}

void HarnessController::openEvidenceInGui(const QString &id, int choice) {
  const auto session = activeSession();
  const auto *project = findProject(ActiveId);
  QJsonObject record;
  QString error;
  if (!project || Evidence["id"] != id ||
      !EvidenceStore::read(*project, id, record, error))
    return;
  const auto *object = findObject(*project, record["objectId"].toString());
  const auto location = record["location"].toObject();
  const auto historical = workbench::historicalEvidence();
  if (!object || !verifiedLocation(record, location) ||
      location["state"].toString().size() != 64 ||
      !gui::addressValue(location["rva"]) ||
      record["analysisProject"].toString().isEmpty())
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
      this, *object, "location",
      selected.isEmpty() ? findDesktopExecutable(GuiPath) : QString{},
      Profile.TimeoutSeconds,
      [this, record, session, historical, selected](const QJsonArray &matches,
                                                    const QString &issue) {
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
              return linkWorkbench(peer, record, session);
          }
          return emit operationError(historical);
        }
        if (matches.isEmpty())
          return emit operationError(historical);
        const auto first = matches.first().toObject();
        if (matches.size() == 1 &&
            QFileInfo(first["project"].toString()).canonicalFilePath() ==
                record["analysisProject"])
          return linkWorkbench(first, record, session);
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
                                      const SessionKey &session) {
  const auto location = record["location"].toObject();
  gui::DeepLink link;
  link.sha256 = record["sha256"].toString();
  link.rva = gui::addressValue(location["rva"]);
  link.view = location["view"] == "graph"        ? gui::LinkView::Graph
              : location["view"] == "pseudocode" ? gui::LinkView::Pseudocode
                                                 : gui::LinkView::Disasm;
  const auto *project = findProject(ActiveId);
  if (!project || !findObject(*project, record["objectId"].toString()))
    return;
  const auto destination = project->Name + " · " +
                           activeProject()["sessionTitle"].toString() + " · " +
                           record["objectName"].toString() + "\n" +
                           session.ProjectId + "/" + session.Id;
  auto *socket = workbench::send(
      this, peer,
      {{"kind", "location"},
       {"uri", gui::formatDeepLink(link)},
       {"state", location["state"]},
       {"destination", destination},
       {"evidence", record["id"]}},
      Profile.TimeoutSeconds,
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
              message["message"].toString(workbench::historicalEvidence()));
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
