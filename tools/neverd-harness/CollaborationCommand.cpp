//===- CollaborationCommand.cpp - Headless peer collaboration -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "CollaborationCommand.h"

#include "app/HarnessController.h"
#include "client/CollaborationProfile.h"

#include <QCommandLineParser>
#include <QEventLoop>
#include <QJsonDocument>
#include <QTextStream>
#include <cstdio>

namespace neverd::harness {
namespace {
void writeEvent(const QVariantMap &event, FILE *stream = stdout) {
  // JSON lines, including untrusted text. Never print the channel token,
  // local grant, private objective or a raw terminal control sequence.
  QTextStream(stream) << QJsonDocument::fromVariant(event).toJson(
                             QJsonDocument::Compact)
                      << Qt::endl;
}

int fail(const QString &issue) {
  writeEvent({{"error", "collaboration"}, {"issue", issue}}, stderr);
  return 1;
}
} // namespace

int startCollaboration(HarnessController &controller,
                       const QCommandLineParser &parser) {
  const auto profile = CollaborationProfile::load(parser.value("collab"));
  if (!profile)
    return fail("profile");
  const auto project = controller.activeId();
  const auto session = controller.activeProject().value("sessionId").toString();
  const auto room = [&] {
    return controller.activeProject().value("collaboration").toMap();
  };
  const auto agent = [&] { return room().value("agent").toMap(); };
  const auto invoke = [&](const QVariantMap &request) {
    return controller.collaboration(project, session, request);
  };
  QEventLoop changed;
  QObject::connect(&controller, &HarnessController::workspaceChanged, &changed,
                   &QEventLoop::quit);
  QObject::connect(&controller, &HarnessController::credentialChanged, &changed,
                   &QEventLoop::quit);
  while (controller.credentialBusy())
    changed.exec();
  if (!invoke(CollaborationProfile::connection(profile->Channel)))
    return fail("connection");
  while (room().value("busy").toBool())
    changed.exec();
  const auto actor = room().value("actor").toString();
  if (actor.isEmpty())
    return fail(room().value("issue", "access").toString());
  const auto connection = room().value("connection");
  auto options = profile->Agent;
  options["action"] = "agentEnable";
  options["connection"] = connection;
  if (!invoke(options))
    return fail("agent_settings");
  while (agent().value("phase") == "connecting")
    changed.exec();
  const auto grant = agent();
  if (!grant.value("enabled").toBool())
    return fail(grant.value("issue").toString());
  const auto verb = parser.positionalArguments().value(1);
  // 'run' keeps its normal answer-only stdout and owns the event loop.
  if (verb.isEmpty())
    return 0;
  writeEvent({{"event", "listening"},
              {"actor", actor},
              {"peer", grant.value("peer")},
              {"maxRounds", grant.value("maxRounds")},
              {"limited", grant.value("limited")}});
  const bool initiator = verb != "listen";
  if (initiator && !invoke({{"action", "agentStart"},
                            {"connection", connection},
                            {"grant", grant.value("grant")},
                            {"direct", verb == "assign"},
                            {"objective", parser.value("prompt")}}))
    return fail("assignment");
  QMap<qint64, QString> phases;
  bool waiting = false;
  for (;;) {
    const auto state = agent();
    if (state.value("grant") != grant.value("grant"))
      return fail("disconnected");
    if (!waiting && state.value("waitingForPeer").toBool()) {
      waiting = true;
      writeEvent({{"event", "waiting_for_peer"}});
    }
    for (const auto &value : state.value("tasks").toList()) {
      const auto task = value.toMap();
      const auto root = task.value("root").toLongLong();
      const auto phase = task.value("state").toString();
      if (phases.value(root) == phase)
        continue;
      phases.insert(root, phase);
      if (phase != "completed") {
        writeEvent({{"event", "task"}, {"thread_id", root}, {"state", phase}});
        continue;
      }
      writeEvent({{"event", "result"},
                  {"thread_id", root},
                  {"message_id", task.value("messageId")},
                  {"sender", task.value("author")},
                  {"untrusted_peer_text", task.value("result")},
                  {"rounds", state.value("rounds")}});
      if ((initiator && task.value("from") == actor) || parser.isSet("once"))
        return 0;
    }
    if (!state.value("enabled").toBool()) {
      const auto reason = state.value("issue").toString();
      if (!initiator && state.value("completed").toInt() > 0 &&
          (reason == "rounds" || reason == "budget"))
        return 0;
      return fail(reason);
    }
    changed.exec();
  }
}
} // namespace neverd::harness
