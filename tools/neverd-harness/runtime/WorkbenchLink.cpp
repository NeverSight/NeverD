//===- WorkbenchLink.cpp - Same-user workbench transport ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve saved locations and deliver desktop requests without a GUI client.

#include "WorkbenchLink.h"

#include "Address.h"
#include "Config.h"
#include "DeepLink.h"
#include "InstanceServer.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <optional>
#include <utility>

namespace neverd::harness::workbench {
using gui::InstanceServer;
namespace {
std::optional<gui::LinkView> verifiedView(const QJsonObject &record,
                                          const QJsonObject &location) {
  if (record["tool"] == "read_script_code" ||
      record["tool"] == "list_script_code" || location.contains("document") ||
      !record["complete"].toBool() || !record["successful"].toBool() ||
      record["revision"].toString().isEmpty() ||
      record["revision"] != location["revision"])
    return std::nullopt;
  for (const auto view :
       {gui::LinkView::Pseudocode, gui::LinkView::Graph, gui::LinkView::Disasm})
    if (location["view"] == gui::linkViewName(view))
      return view;
  return std::nullopt;
}

QJsonArray peers(const QString &hash, qint64 launched, bool document) {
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
    if (document) {
      auto reader = info["reader"].toObject();
      if (reader["document"].toString().isEmpty())
        continue;
      reader["pid"] = info["pid"];
      reader["handoff"] = info["handoff"];
      info = reader;
    } else if (!info["loaded"].toBool()) {
      continue;
    }
    if (info["sha256"] == hash && !info["generation"].toString().isEmpty() &&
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

bool verifiedLocation(const QJsonObject &record, QString *uri) {
  const auto location = record["location"].toObject();
  const auto address = gui::addressValue(record["address"]);
  gui::DeepLink link;
  link.view = verifiedView(record, location);
  link.rva = gui::addressValue(location["rva"]);
  link.sha256 = record["sha256"].toString();
  // Selections returned by the workbench have the address on the record.
  // Native tool results also carry it inside the resolved location.
  if (!link.view || !link.rva || !address ||
      (location.contains("address") &&
       gui::addressValue(location["address"]) != address) ||
      !ProjectStore::validHash(location["state"]) ||
      record["analysisProject"].toString().isEmpty())
    return false;
  if (uri)
    *uri = gui::formatDeepLink(link);
  return true;
}

namespace {
QJsonObject verifiedDocument(const QJsonObject &record, const QJsonObject &page,
                             const QJsonObject &location) {
  // The original request, resolved row and saved reader page must agree.
  // Do not infer targets from source text, user-supplied names or a URI.
  const auto request = record["arguments"].toObject();
  if (record["tool"] != "read_script_code" || record.contains("location") ||
      !record["issue"].toString().isEmpty() ||
      !ProjectStore::validHash(record["sha256"]) ||
      !record["complete"].toBool() || !record["successful"].toBool() ||
      !record["address"].toString().isEmpty() || location.contains("address") ||
      record["revision"].toString().isEmpty() ||
      page["revision"] != record["revision"] ||
      location["revision"] != record["revision"] ||
      page["language"].toString().isEmpty() ||
      location["document"] != page["language"] ||
      (page["view"] != "source" && page["view"] != "instructions") ||
      page["offset"].toInt(-1) < 0 || page["function"].toInt(-1) < 0 ||
      page["offset"].toInt() >= page["total_lines"].toInt(-1) ||
      page["offset"].toInt() != request["offset"].toInt(0) ||
      (page.contains("component") && page["component"].toInt(-1) < 0))
    return {};
  QJsonObject target{{"document", page["language"]}};
  for (const auto *field : {"component", "function", "view", "offset"}) {
    if (location[field] != page[field] ||
        (request.contains(field) && request[field] != page[field]))
      return {};
    if (page.contains(field))
      target.insert(field, page[field]);
  }
  return target;
}

} // namespace

QJsonObject attachedDocument(const QJsonObject &record,
                             const QJsonObject &page) {
  if (!record["attachedSession"].toBool())
    return {};
  return verifiedDocument(record, page, record["attachedLocation"].toObject());
}

QJsonObject desktopDocument(const QJsonObject &record) {
  if (record["attachedSession"].toBool() ||
      !record.contains("documentLocation") ||
      record["offset"].toInteger(-1) != 0)
    return {};
  const auto text = record["text"].toString();
  const auto header =
      QJsonDocument::fromJson(text.section('\n', 0, 0).toUtf8()).object();
  return verifiedDocument(record, header,
                          record["documentLocation"].toObject());
}

QJsonObject attachedLocation(const QJsonObject &record) {
  const auto location = record["attachedLocation"].toObject();
  if (!verifiedView(record, location) ||
      !gui::addressValue(location["address"]) ||
      record["address"] != location["address"])
    return {};
  return location;
}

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
    const bool document = operation == "document";
    const auto matches = peers(object.Sha256, 0, document);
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
      const auto opened = peers(object.Sha256, pid, document);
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
} // namespace neverd::harness::workbench
