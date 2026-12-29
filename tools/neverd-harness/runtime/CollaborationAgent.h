//===- CollaborationAgent.h - One opt-in peer grant ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One in-memory authorization for a main chat, a fixed peer and a model.
/// Channel history is never a work queue. Only claimed deliveries can wake
/// this tool-free client, independently of the manual inbox's current page.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_COLLABORATIONAGENT_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_COLLABORATIONAGENT_H

#include "models/ModelClient.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QTimer>
#include <QVariantMap>
#include <functional>

namespace neverd::harness {
class Collaboration;
class SessionUsage;

class CollaborationAgent final : public QObject {
public:
  using Completion = std::function<void(QJsonObject)>;
  explicit CollaborationAgent(Collaboration &room);
  ~CollaborationAgent() override;

  static int outputLimit(const ModelProfile &profile);
  bool matches(const QVariantMap &request) const;
  bool enable(const QVariantMap &request, const QString &session,
              ModelProfile profile, const QString &key, SessionUsage &usage);
  bool belongsTo(const QString &session) const;
  bool apply(const QVariantMap &request);
  QVariantMap view() const;
  bool enabled() const { return Enabled; }
  void stop(const QString &issue);

  // The only foreground capability. A new authorization creates a new
  // object; a running tool can never inherit the replacement's grant.
  bool delegate(const QString &task, Completion done);
  void cancelDelegation();

private:
  struct Exchange {
    qint64 Root = 0;
    QString Objective, Previous;
    QJsonArray Earlier;
    bool Foreground = false;
  };
  // Public, confirmed messages only. Never expose the private goal, model
  // context or a not-yet-dispatched brief through the project view.
  struct Task {
    qint64 Message = 0;
    QString From, Brief, State, Author, Result;
  };
  Collaboration &Room;
  QNetworkReply *Active = nullptr;
  QTimer Poll, Deadline, Rendezvous;
  ModelClient Client;
  ModelProfile Profile;
  QString Key, Grant, Session, Peer, Phase, Issue;
  QString Queued;
  bool WaitForPeer = false, Direct = false, Coordination = false;
  bool Enabled = false, Structured = false;
  int MaxRounds = 0, Rounds = 0, Sent = 0, Completed = 0, Failures = 0;
  qint64 Budget = 0, Rate = 0, Reserve = 0, Used = 0, Held = 0;
  qint64 Cursor = 0;
  // A follow-up/result must match the latest message in an open exchange.
  QHash<qint64, Exchange> Waiting;
  QMap<qint64, Task> Tasks;
  Exchange Current;
  QJsonObject Incoming;
  Completion Pending;

  bool allowed() const;
  bool canStart() const;
  bool begin(const QString &objective, bool direct, Completion done = {});
  void launch();
  bool publicText(const QString &text) const;
  qint64 charge(qint64 tokens) const;
  void cancelNetwork();
  void request(const QUrl &url, const QJsonObject &post, Completion done);
  void poll();
  void listen();
  void receive(const QJsonObject &page);
  bool acceptClaims(const QJsonValue &claims);
  void claim();
  void think();
  void finish(const ModelTurn &turn);
  void send(const QString &dispatch, const QString &body);
  void complete(const QString &body, qint64 id, const QString &sender);
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_COLLABORATIONAGENT_H
