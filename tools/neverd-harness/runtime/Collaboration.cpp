//===- Collaboration.cpp - Explicit project channel ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "Collaboration.h"

#include "CollaborationAgent.h"
#include "Config.h"
#include "project/ProjectStore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>

namespace neverd::harness {

bool Collaboration::validName(const QString &name) {
  static const QRegularExpression rule(R"(\A[A-Za-z0-9_-]{1,64}\z)");
  return rule.match(name).hasMatch();
}

bool Collaboration::validBody(const QString &body) {
  return !body.trimmed().isEmpty() && !body.contains(QChar::Null) &&
         body.toUtf8().size() <= kCollabMessageBytes;
}

QNetworkRequest Collaboration::requestFor(const QUrl &url) const {
  QNetworkRequest request(url);
  request.setTransferTimeout(kCollabTimeoutMs);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::ManualRedirectPolicy);
  request.setRawHeader("Authorization", "Bearer " + Token);
  request.setRawHeader("Accept", "application/json");
  return request;
}

Collaboration::Collaboration(QObject *parent) : QObject(parent) {
  Poll.setSingleShot(true);
  connect(&Poll, &QTimer::timeout, this, [this] { fetch("poll"); });
}

Collaboration::~Collaboration() {
  delete Agent;
  cancel();
}

bool Collaboration::enableAgent(const QVariantMap &request,
                                const QString &session,
                                const ModelProfile &profile, const QString &key,
                                SessionUsage &usage) {
  if (Owner.isEmpty() || !Issue.isEmpty() ||
      (Agent && (Agent->enabled() || !Agent->matches(request))))
    return false;
  auto *next = new CollaborationAgent(*this);
  if (!next->enable(request, session, profile, key, usage)) {
    delete next;
    return false;
  }
  delete Agent;
  Agent = next;
  emit changed();
  return true;
}

CollaborationAgent *Collaboration::agentFor(const QString &session) const {
  return Agent && Agent->belongsTo(session) ? Agent : nullptr;
}

void Collaboration::stopAgent() {
  if (Agent)
    Agent->stop("stopped");
}

void Collaboration::leave(const QString &session) {
  if (Agent && Agent->belongsTo(session))
    stopAgent();
}

bool Collaboration::start(const QVariantMap &request, const QString &directory,
                          const QString &project) {
  const QUrl base(request.value("server").toString().trimmed(),
                  QUrl::StrictMode);
  const auto host = base.host();
  const bool local =
      host == "127.0.0.1" || host == "::1" || host == "localhost";
  Channel = request.value("channel").toString();
  const auto token = request.value("token").toString().trimmed();
  static const QRegularExpression credential(R"(\A[0-9a-f]{64}\z)");
  if (!base.isValid() || host.isEmpty() || base.authority().contains('@') ||
      base.hasQuery() || base.hasFragment() || base.port() == 0 ||
      (!base.path().isEmpty() && base.path() != "/") ||
      !(base.scheme() == "https" || (local && base.scheme() == "http")) ||
      !validName(Channel) || !credential.match(token).hasMatch())
    return false;

  Token = token.toLatin1();
  Connection = QUuid::createUuid().toString(QUuid::WithoutBraces);
  Server = base.toString(QUrl::RemovePath);
  Endpoint = base;
  Endpoint.setPath("/v1/channels/" + Channel + "/messages");
  CursorScope = project.toUtf8() + '\0' + Endpoint.toEncoded();
  CursorPath = QDir(directory).filePath("collab/");
  fetch("latest");
  return true;
}

bool Collaboration::matches(const QVariantMap &request) const {
  return request.value("connection").toString() == Connection;
}

QVariantMap Collaboration::view(const ModelProfile &profile) const {
  return {
      {"connection", Connection},
      {"server", Server},
      {"channel", Channel},
      {"actor", Actor},
      {"agent", Agent ? Agent->view() : QVariantMap{}},
      {"chatCompletions", profile.Protocol == ModelProtocol::ChatCompletions},
      {"reserveTokens", qint64(profile.ContextTokens) +
                            CollaborationAgent::outputLimit(profile)},
      {"defaultRounds", kCollabDefaultRounds},
      {"maxRounds", kCollabMaxRounds},
      {"defaultBudgetUsd", kCollabDefaultBudgetUsd},
      {"owner", Owner},
      {"mode", Mode},
      {"busy", Busy},
      {"messages", Messages},
      {"unread", Latest > Seen},
      {"latest", Latest},
      {"more", More},
      {"issue", Issue},
      {"sent", Sent},
      {"retry", !Pending.isEmpty() && !Busy}};
}

void Collaboration::cancel() {
  Poll.stop();
  if (!Active)
    return;
  Active->disconnect(this);
  Active->abort();
  Active->deleteLater();
  Active = nullptr;
}

bool Collaboration::apply(const QVariantMap &request) {
  const auto action = request.value("action").toString();
  if (Busy)
    return false;
  if (!Pending.isEmpty()) {
    if (action != "retry")
      return false;
    submit();
  } else if (action == "latest") {
    fetch("latest");
  } else if (Actor.isEmpty()) {
    return false;
  } else if (action == "questions") {
    fetch("questions");
  } else if (action == "older" && More && !Messages.isEmpty()) {
    fetch(Mode == "questions" ? "questions" : "history",
          Messages.first().toMap()["seq"].toLongLong());
  } else if (action == "read" && Mode == "latest" && Issue.isEmpty() &&
             request.value("through").toLongLong() == Latest) {
    QString error;
    if (!ProjectStore::writeJson(CursorPath, {{"seen", Latest}}, error))
      return false;
    Seen = Latest;
  } else if (action == "post" && Issue.isEmpty() && prepare(request)) {
    submit();
  } else {
    return false;
  }
  emit changed();
  return true;
}

bool Collaboration::prepare(const QVariantMap &request) {
  const auto post = QJsonObject::fromVariantMap(request.value("post").toMap());
  const auto kind =
      post.contains("kind") ? post["kind"].toString() : QString("message");
  const auto parent =
      post["reply_to"].toInteger(post.contains("reply_to") ? -1 : 0);
  if (!validBody(post["body"].toString()) || parent < 0 ||
      !(kind == "message" || (kind == "question" && !Owner.isEmpty()) ||
        (kind == "answer" && parent && Owner.isEmpty())))
    return false;
  if (parent) {
    bool found = false;
    for (const auto &value : Messages) {
      const auto row = value.toMap();
      if (row["id"].toLongLong() == parent)
        found = kind != "answer" ||
                (row["assignee"] == Actor && row["kind"] == "question" &&
                 !row["answered"].toBool());
    }
    if (!found)
      return false;
  }
  Pending = QJsonDocument(QJsonObject{{"body", post["body"].toString()},
                                      {"kind", kind},
                                      {"reply_to", parent}})
                .toJson(QJsonDocument::Compact);
  Key = QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
  return true;
}

void Collaboration::submit() {
  cancel();
  auto request = requestFor(Endpoint);
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  request.setRawHeader("Idempotency-Key", Key);
  request.setRawHeader("If-Match", '"' + Board.toLatin1() + '"');
  handle(Network.post(request, Pending), "post", 0);
}

void Collaboration::fetch(const QString &mode, qint64 before) {
  cancel();
  QUrl url = Endpoint;
  QUrlQuery query;
  if (mode == "questions")
    query.addQueryItem("tasks", "true");
  if (before)
    query.addQueryItem("before", QString::number(before));
  if (mode == "poll") {
    query.addQueryItem("after", QString::number(Latest));
    query.addQueryItem("wait", QString::number(kCollabPollSeconds));
  }
  url.setQuery(query);
  handle(Network.get(requestFor(url)), mode, before);
}

void Collaboration::limit(QNetworkReply *reply) {
  reply->setReadBufferSize(kCollabPageBytes + 1);
  connect(reply, &QNetworkReply::readyRead, reply, [reply] {
    if (reply->bytesAvailable() > kCollabPageBytes)
      reply->abort();
  });
}

void Collaboration::handle(QNetworkReply *reply, const QString &mode,
                           qint64 cursor) {
  Active = reply;
  Busy = mode != "poll";
  Issue.clear();
  limit(reply);
  connect(reply, &QNetworkReply::finished, this, [this, reply, mode, cursor] {
    Active = nullptr;
    Busy = false;
    reply->deleteLater();
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool ok = reply->error() == QNetworkReply::NoError &&
                    (status == 200 || status == 201);
    const auto page =
        ok ? QJsonDocument::fromJson(reply->readAll()).object() : QJsonObject{};
    if (mode == "post") {
      if (ok && page["id"].toInteger() > 0 &&
          page["sender"].toString() == Actor) {
        Pending.clear();
        ++Sent;
        fetch("latest");
        emit changed();
        return;
      }
      // A lost receipt is not permission to generate a second request ID.
      if (status >= 400 && status < 500 && status != 408)
        Pending.clear();
    } else if (ok && receive(page, mode, cursor)) {
      if (Mode == "latest")
        Poll.start(mode == "poll" && page["messages"].toArray().isEmpty()
                       ? kCollabPollBackoffMs
                       : 0);
      if (mode != "poll" || !page["messages"].toArray().isEmpty())
        emit changed();
      return;
    }
    if (status == 401 || status == 403 || status == 404 || status == 409)
      stopAgent();
    Issue = status == 401 || status == 403 || status == 404 ? "access"
            : status == 409                                 ? "conflict"
                                                            : "offline";
    emit changed();
  });
}

bool Collaboration::receive(const QJsonObject &page, const QString &mode,
                            qint64 before) {
  const auto actor = page["actor"].toString();
  const auto owner = page["owner"].toString();
  const auto board = page["board"].toString();
  static const QRegularExpression boardId(R"(\A[0-9a-f]{32}\z)");
  if (!validName(actor) || (!owner.isEmpty() && !validName(owner)) ||
      !boardId.match(board).hasMatch() ||
      page["channel"].toString() != Channel ||
      (!Board.isEmpty() &&
       (board != Board || actor != Actor || owner != Owner)) ||
      !page["messages"].isArray() || !page["has_more"].isBool())
    return false;
  const auto rows = page["messages"].toArray();
  if (rows.size() > kCollabPageSize)
    return false;
  const bool poll = mode == "poll";
  qint64 seq = poll ? Latest : 0;
  QVariantList result = poll ? Messages : QVariantList{};
  for (const auto &value : rows) {
    const auto row = value.toObject();
    const auto kind = row["kind"].toString();
    const auto number = row["seq"].toInteger();
    if (number <= seq || (before && number >= before) ||
        row["id"].toInteger() <= 0 || !validName(row["sender"].toString()) ||
        !validBody(row["body"].toString()) ||
        row["reply_to"].toInteger(-1) < 0 ||
        !(kind == "message" || kind == "question" || kind == "answer") ||
        (kind == "question" && !validName(row["assignee"].toString())) ||
        !row["answered"].isBool())
      return false;
    // A long poll receives the new answer, not the updated question row.
    if (poll && kind == "answer") {
      for (auto &entry : result) {
        auto parent = entry.toMap();
        if (parent["id"].toLongLong() == row["reply_to"].toInteger()) {
          parent["answered"] = true;
          entry = parent;
          break;
        }
      }
    }
    seq = number;
    result.append(row.toVariantMap());
  }
  if (seq != page["next_cursor"].toInteger(-1))
    return false;
  if (Board.isEmpty()) {
    const auto scope =
        CursorScope + '\0' + board.toLatin1() + '\0' + actor.toLatin1();
    const auto name =
        QCryptographicHash::hash(scope, QCryptographicHash::Sha256).toHex();
    const auto path = CursorPath + QString::fromLatin1(name) + ".json";
    QJsonObject state;
    QString error;
    if (!ProjectStore::readJson(path, state, error, true))
      return false;
    CursorPath = path;
    Seen = state["seen"].toInteger();
    Board = board;
    Owner = owner;
    Actor = actor;
  }
  Mode = poll ? "latest" : mode;
  if (Mode == "latest") {
    Latest = seq;
    if (Latest < Seen)
      Seen = 0; // a server may have recovered an older snapshot
  }
  More = poll ? More || result.size() > kCollabPageSize
              : page["has_more"].toBool();
  Messages = result.last(qMin(result.size(), qsizetype(kCollabPageSize)));
  return true;
}

} // namespace neverd::harness
