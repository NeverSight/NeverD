//===- TerminalChannel.cpp - Optional project channel -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the standalone runtime's channel. Keep the inbox and the outgoing
/// message separate from draft text, history, evidence links and tools.

#include "CollaborationPrice.h"
#include "TerminalScreen.h"
#include "client/CollaborationProfile.h"

namespace neverd::harness::terminal {
namespace {
QString destination(const QVariantMap &room) {
  return field(room, "server") + "  ·  #" + field(room, "channel");
}

QString caption(const QVariantMap &row) {
  auto name = "#" + field(row, "id") + "  " + field(row, "sender");
  if (row.value("reply_to").toLongLong())
    name += "   ↳ #" + field(row, "reply_to");
  if (!field(row, "recipient").isEmpty())
    name += "   → " + field(row, "recipient");
  if (field(row, "dispatch") == "result")
    name += "   ✓";
  if (field(row, "kind") == "question" && !row.value("answered").toBool())
    name += "   → " + field(row, "assignee") + " ?";
  return name;
}

QString roomIssue(const QVariantMap &room) {
  if (room.value("retry").toBool())
    return guiText("CollaborationDialog",
                   "No receipt. Retry the same message or disconnect.");
  const auto issue = field(room, "issue");
  if (issue == "access")
    return guiText("CollaborationDialog",
                   "Access denied. Check the channel and token.");
  if (issue == "conflict")
    return guiText("CollaborationDialog",
                   "The channel changed. Refresh before sending.");
  if (!issue.isEmpty())
    return guiText("CollaborationDialog",
                   "Cannot read this server. Check the address and refresh.");
  if (room.value("busy").toBool())
    return guiText("ExecutionView", "Running");
  return {};
}

QString badPost() {
  return guiText("CollaborationDialog",
                 "Check the settings or message (up to 8192 UTF-8 bytes).");
}

QString badGrant(bool limited = false) {
  if (!limited)
    return guiText("CollaborationDialog",
                   "Check the chat model, peer and round limit.");
  return guiText("CollaborationDialog",
                 "Check the chat model, peer, limits and price.");
}
} // namespace

bool WorkspaceScreen::channelRequest(const ChannelRef &target,
                                     const QString &action,
                                     QVariantMap fields) {
  if (!Client.connected() || isSide() || target.Project != Client.activeId() ||
      target.Session != field(Client.activeProject(), "sessionId"))
    return false;
  fields["action"] = action;
  fields["connection"] = target.Connection;
  fields["grant"] = target.Grant;
  return Client.collaboration(target.Project, target.Session, fields);
}

void WorkspaceScreen::projectChannel(QString profile) {
  const auto project = Client.activeProject();
  if (!project.contains("coordination") || isSide()) {
    chat();
    return;
  }
  InSharing = true;
  const auto room = project.value("collaboration").toMap();
  if (room.isEmpty()) {
    if (profile.isEmpty()) {
      connectChannel({{"channel", "general"}});
    } else if (auto loaded = CollaborationProfile::load(profile)) {
      connectChannel(loaded->Channel, loaded->Agent);
    } else {
      Feedback = TerminalText::tr("Cannot read the collaboration profile.");
    }
    return;
  }
  const auto actor = field(room, "actor");
  const auto owner = field(room, "owner");
  const auto agent = room.value("agent").toMap();
  const ChannelRef target{ProjectId, SessionId, field(room, "connection"),
                          field(agent, "grant")};
  picker(destination(room) + (actor.isEmpty() ? QString{} : "  ·  " + actor));
  watchSharing([this] { projectChannel(); });
  if (ChannelFromPeers)
    Back = [this] { coordination(); };
  Feedback = roomIssue(room);
  const auto run = [this, target](const QString &action,
                                  QVariantMap request = {}) {
    const auto ok = channelRequest(target, action, std::move(request));
    projectChannel();
    if (!ok && Feedback.isEmpty())
      Feedback = badPost();
  };
  const auto rows = room.value("messages").toList();
  const bool retry = room.value("retry").toBool();
  const bool busy = room.value("busy").toBool();
  const bool pending = Outgoing && Outgoing->Connection == target.Connection &&
                       Outgoing->Sent == room.value("sent").toLongLong();
  if (retry) {
    const auto title = guiText("TurnUsageLabel", "Retry");
    const auto preview = pending ? Outgoing->Preview : destination(room);
    choose(title, [this, title, run, preview] {
      confirm(
          title,
          guiText("CollaborationDialog",
                  "No receipt. Retry the same message or disconnect.") +
              "\n\n" + preview,
          [run] { run("retry"); }, [this] { projectChannel(); });
    });
  } else if (!busy) {
    choose(!field(room, "issue").isEmpty()
               ? guiText("ToolCenter", "Refresh")
               : guiText("CollaborationDialog", "Latest"),
           [run] { run("latest"); });
    if (!actor.isEmpty()) {
      if (room.value("more").toBool())
        choose(guiText("CollaborationDialog", "Older"),
               [run] { run("older"); });
      choose(guiText("CollaborationDialog", "Open questions"),
             [run] { run("questions"); });
      if (room.value("unread").toBool() && field(room, "mode") == "latest" &&
          field(room, "issue").isEmpty())
        choose(guiText("CollaborationDialog", "Mark as read"),
               [run, through = room.value("latest")] {
                 run("read", {{"through", through}});
               });
      if (field(room, "issue").isEmpty()) {
        // A definite rejection released the runtime's request ID. Let the
        // user edit and review the original message after refreshing.
        if (pending)
          choose(guiText("ChatComposer", "Restore draft"), Outgoing->Restore);
        choose(guiText("CollaborationDialog", "Write to this channel"),
               [this, target] { composePost(target, {}, "message"); });
        if (!owner.isEmpty())
          choose(guiText("CollaborationDialog", "Ask %1").arg(owner),
                 [this, target] { composePost(target, {}, "question"); });
        const auto last =
            Messages.isEmpty() ? QVariantMap{} : Messages.last().toMap();
        if (field(last, "role") == "assistant" &&
            field(last, "status") == "succeeded")
          choose(guiText("CollaborationDialog", "Insert last chat reply"),
                 [this, target, last] {
                   composePost(target, {}, "message", field(last, "text"));
                 });
      }
    }
  }
  if (!owner.isEmpty())
    choose((agent.value("enabled").toBool() ? "● " : "") +
               guiText("CollaborationDialog", "Agent collaboration"),
           [this] { channelAgent(); });

  // Use stable message IDs, with the newest messages first. No link
  // detection, clipboard read, Markdown or chat action for remote content.
  if (!rows.isEmpty() && Feedback.isEmpty())
    Selected = static_cast<int>(Choices.size());
  for (auto it = rows.crbegin(); it != rows.crend(); ++it) {
    const auto row = it->toMap();
    choose(caption(row) + "  ·  " + plain(field(row, "body")).simplified(),
           [this, target, row] { channelMessage(target, row); });
  }
  if (rows.isEmpty() && Feedback.isEmpty())
    Feedback = guiText("CollaborationDialog", "No messages");
  const auto disconnect = guiText("ToolCenter", "Disconnect");
  choose(disconnect, [this, target, disconnect, room] {
    confirm(
        disconnect, destination(room),
        [this, target] {
          if (channelRequest(target, "disconnect"))
            chat();
          else
            projectChannel();
        },
        [this] { projectChannel(); });
  });
}

void WorkspaceScreen::connectChannel(QVariantMap settings,
                                     QVariantMap defaults) {
  const auto label =
      guiText("CollaborationDialog", "Cross-machine collaboration");
  const auto server = guiText("CollaborationDialog", "NeverD Collab server");
  const auto name = guiText("CollaborationDialog", "Channel");
  const auto join = guiText("ToolCenter", "Connect");
  const auto example = QStringLiteral("https://collab.example.org");
  Feedback = field(settings, "server").isEmpty() ? example : QString{};
  const ChannelRef target{ProjectId, SessionId, {}, {}};
  options(
      {label,
       settings,
       {{"server", server},
        {"channel", name},
        {"tokenFile",
         TerminalText::tr("Token file"),
         {},
         {},
         false,
         PathKind::File}},
       join,
       [this, target, join, server, name, example,
        defaults](const QVariantMap &data) {
         const bool missingServer = field(data, "server").isEmpty();
         if (missingServer || field(data, "channel").isEmpty()) {
           Filter.clear();
           Selected = missingServer ? 0 : 1;
           Feedback = missingServer ? server + "  ·  " + example
                                    : name + "  ·  general";
           return;
         }
         const auto back = [this, data, defaults] {
           connectChannel(data, defaults);
         };
         const auto file = field(data, "tokenFile");
         auto preview = destination(data);
         if (!file.isEmpty())
           preview +=
               "\n" + TerminalText::tr("Token file") + "  ·  " + plain(file);
         confirm(
             join,
             preview + "\n\n" +
                 guiText(
                     "CollaborationDialog",
                     "Off by default. The token is not saved. An agent token "
                     "enables a separate choice to collaborate automatically."),
             [this, target, data, back, file, defaults] {
               // Read the token only after reviewing the destination. Neither
               // input method puts the token in a settings sheet or a draft.
               const auto connect = [this, target, back,
                                     defaults](QVariantMap request) {
                 if (!request.isEmpty() &&
                     channelRequest(target, "connect", std::move(request))) {
                   CollaborationDefaults = defaults;
                   CollaborationConnection = field(
                       Client.activeProject().value("collaboration").toMap(),
                       "connection");
                   projectChannel();
                 } else {
                   back();
                   Feedback =
                       guiText("CollaborationDialog",
                               "Access denied. Check the channel and token.");
                 }
               };
               if (!file.isEmpty()) {
                 connect(CollaborationProfile::connection(data));
                 return;
               }
               ask(guiText("CollaborationDialog", "Personal or agent token"),
                   {}, [connect, data](const QString &token) {
                     connect({{"server", field(data, "server")},
                              {"channel", field(data, "channel")},
                              {"token", token}});
                     return false;
                   });
               SecretField = true;
               Back = back;
             },
             back);
       },
       [this] {
         if (ChannelFromPeers)
           coordination();
         else
           chat();
       }});
}

void WorkspaceScreen::channelMessage(ChannelRef target, QVariantMap row) {
  const auto room = Client.activeProject().value("collaboration").toMap();
  const bool answer = field(room, "owner").isEmpty() &&
                      field(row, "kind") == "question" &&
                      !row.value("answered").toBool() &&
                      field(row, "assignee") == field(room, "actor");
  const auto body = plain(field(row, "body"), true);
  if (roomIssue(room).isEmpty()) {
    details(caption(row), body,
            answer ? guiText("CollaborationDialog", "Answer")
                   : guiText("CollaborationDialog", "Reply"),
            [this, target, row, answer] {
              composePost(target, row, answer ? "answer" : "message");
            });
  } else {
    reader(caption(row), body);
  }
  Back = [this] { projectChannel(); };
}

void WorkspaceScreen::composePost(ChannelRef target, QVariantMap parent,
                                  QString kind, QString draft) {
  const auto room = Client.activeProject().value("collaboration").toMap();
  const auto title =
      kind == "answer" ? guiText("CollaborationDialog", "Answer")
      : kind == "question"
          ? guiText("CollaborationDialog", "Ask %1").arg(field(room, "owner"))
      : parent.isEmpty()
          ? guiText("CollaborationDialog", "Write to this channel")
          : guiText("CollaborationDialog", "Reply");
  const auto context = parent.isEmpty() ? QString{} : "   ↳ " + caption(parent);
  edit(title + context, draft,
       [this, target, parent, kind, room, title, context](const QString &body) {
         if (body.trimmed().isEmpty()) {
           Feedback = badPost();
           return false;
         }
         const auto restore = [this, target, parent, kind, body] {
           composePost(target, parent, kind, body);
         };
         const QVariantMap post{{"body", body},
                                {"kind", kind},
                                {"reply_to", parent.value("id", 0)}};
         const auto preview = destination(room) + "\n" + title + context +
                              "\n\n" + plain(body, true);
         const auto sent = room.value("sent").toLongLong();
         confirm(
             guiText("CollaborationDialog", "Send"), preview,
             [this, target, post, restore, preview, sent] {
               if (channelRequest(target, "post", {{"post", post}})) {
                 Outgoing =
                     ReviewedPost{target.Connection, sent, preview, restore};
                 projectChannel();
               } else {
                 restore();
                 Feedback = badPost();
               }
             },
             restore);
         return false;
       });
  Back = [this] { projectChannel(); };
}

namespace {
QString dollars(qint64 micros) {
  const auto units = QString::number(micros / 1000000);
  auto fraction = QString::number(micros % 1000000).rightJustified(6, '0');
  while (fraction.endsWith('0'))
    fraction.chop(1);
  return fraction.isEmpty() ? units : units + '.' + fraction;
}

QString taskState(const QString &state) {
  if (state == "completed")
    return guiText("GoalStrip", "Completed");
  if (state == "sent")
    return guiText("CollaborationDialog", "Awaiting pickup");
  if (state == "accepted")
    return guiText("CollaborationDialog", "Peer accepted");
  if (state == "working")
    return guiText("GoalStrip", "In progress");
  return guiText("ExecutionView", "Stopped");
}

QString agentReason(const QString &reason) {
  if (reason == "stopped")
    return guiText("CollaborationDialog", "Agent collaboration is off.");
  if (reason == "budget")
    return guiText("CollaborationDialog",
                   "Stopped: not enough budget for another request.");
  if (reason == "rounds")
    return guiText("CollaborationDialog", "Stopped: round limit reached.");
  if (reason == "absent")
    return guiText(
        "CollaborationDialog",
        "The peer did not start listening. The queued task was not sent.");
  if (reason == "upgrade")
    return guiText("CollaborationDialog",
                   "Update the collaboration server to wait for a peer.");
  if (reason == "private")
    return guiText("CollaborationDialog",
                   "Stopped: the text contains a local path or credential.");
  if (reason == "usage")
    return guiText("CollaborationDialog",
                   "Stopped: token usage could not be verified.");
  if (reason == "access")
    return guiText("CollaborationDialog",
                   "Access denied. Check the channel and token.");
  if (reason == "timeout" || reason == "receipt")
    return guiText(
        "CollaborationDialog",
        "Stopped: no confirmation. Check the channel before retrying.");
  if (reason == "format" || reason == "context" || reason == "model")
    return guiText(
        "CollaborationDialog",
        "Stopped: check the model, context window and reply format.");
  return guiText("CollaborationDialog",
                 "Stopped: check the server version, connection and peer.");
}

QString reserveText(qint64 reserve, qint64 held) {
  return guiText("CollaborationDialog",
                 "Reserved per request: USD %1. Unconfirmed: USD %2.")
      .arg(dollars(reserve), dollars(held));
}
} // namespace

void WorkspaceScreen::channelAgent() {
  const auto room = Client.activeProject().value("collaboration").toMap();
  if (field(room, "owner").isEmpty()) {
    projectChannel();
    return;
  }
  const auto agent = room.value("agent").toMap();
  const ChannelRef target{ProjectId, SessionId, field(room, "connection"),
                          field(agent, "grant")};
  const auto title = guiText("CollaborationDialog", "Agent collaboration");
  picker(title);
  watchSharing([this] { channelAgent(); });
  Back = [this] { projectChannel(); };
  Feedback = roomIssue(room);
  const bool enabled = agent.value("enabled").toBool();
  if (!target.Grant.isEmpty()) {
    const auto peer = field(agent, "peer");
    const auto status =
        !enabled ? agentReason(field(agent, "issue"))
        : agent.value("waitingForPeer").toBool()
            ? guiText("CollaborationDialog",
                      "Waiting for %1 to listen before sending")
                  .arg(peer)
        : field(agent, "phase") == "listening"
            ? guiText("CollaborationDialog", "Listening for %1").arg(peer)
            : guiText("ExecutionView", "Running") + " · " + peer;
    const auto held = agent.value("heldMicros").toLongLong();
    const auto budget = agent.value("budgetMicros").toLongLong();
    const auto totals =
        budget
            ? guiText("CollaborationDialog",
                      "%1/%2 rounds · USD %3/%4 · %5 pending · %6 completed")
                  .arg(field(agent, "rounds"), field(agent, "maxRounds"),
                       dollars(agent.value("usedMicros").toLongLong() + held),
                       dollars(budget), field(agent, "waiting"),
                       field(agent, "completed"))
            : guiText("CollaborationDialog", "%1/%2 rounds · No spending limit "
                                             "· %3 pending · %4 completed")
                  .arg(field(agent, "rounds"), field(agent, "maxRounds"),
                       field(agent, "waiting"), field(agent, "completed"));
    auto detail = status + "  ·  " + field(agent, "model") + "\n" + totals;
    if (budget)
      detail +=
          "\n" + reserveText(agent.value("reserveMicros").toLongLong(), held);
    choose(status + "  ·  " + totals, [this, title, detail] {
      reader(title, detail);
      Back = [this] { channelAgent(); };
    });
  }
  if (enabled) {
    if (field(agent, "session") != SessionId) {
      choose(guiText("CoordinationDialog", "Open chat"),
             [this, session = field(agent, "session")] {
               openSession(ProjectId, session);
             });
      return;
    }
    if (agent.value("canStart").toBool()) {
      choose(guiText("CollaborationDialog", "Divide work"),
             [this, target] { divideWork(target, false); });
      choose(guiText("CollaborationDialog", "Assign as written"),
             [this, target] { divideWork(target, true); });
    }
    choose(guiText("CollaborationDialog", "Stop local agent"), [this, target] {
      const bool stopped = channelRequest(target, "agentStop");
      channelAgent();
      if (!stopped)
        Feedback = badGrant();
    });
  } else if (Feedback.isEmpty() && !running()) {
    choose(guiText("CollaborationDialog", "Enable for this chat"),
           [this, target, room] {
             auto data = target.Connection == CollaborationConnection
                             ? CollaborationDefaults
                             : QVariantMap{};
             data["maxRounds"] =
                 data.value("maxRounds", room.value("defaultRounds")).toInt();
             data["waitForPeer"] = data.value("waitForPeer", true);
             data["structured"] = data.value("structured", false);
             data["limited"] =
                 data.contains("budgetUsd") || data.contains("rateUsd");
             enableAgent(target, data);
           });
  } else if (Feedback.isEmpty()) {
    Feedback = guiText("ExecutionView", "Running");
  }
  if (field(agent, "session") == SessionId) {
    for (const auto &value : agent.value("tasks").toList()) {
      const auto task = value.toMap();
      const auto name =
          "#" + field(task, "root") + "  ·  " + taskState(field(task, "state"));
      choose(name + "  ·  " + plain(field(task, "brief")).left(100),
             [this, task, name] {
               auto body = field(task, "from") + "\n" +
                           plain(field(task, "brief"), true);
               if (!field(task, "result").isEmpty())
                 body += "\n\n#" + field(task, "messageId") + "  ·  " +
                         field(task, "author") + "\n" +
                         plain(field(task, "result"), true);
               reader(name, body);
               Back = [this] { channelAgent(); };
             });
    }
  }
}

void WorkspaceScreen::enableAgent(ChannelRef target, QVariantMap settings) {
  const auto room = Client.activeProject().value("collaboration").toMap();
  const auto title = guiText("CollaborationDialog", "Enable for this chat");
  QList<Option> rows{
      {"peer", guiText("CollaborationDialog", "Peer agent")},
      {"maxRounds", guiText("GoalEditor", "Maximum rounds")},
      {"waitForPeer",
       guiText("CollaborationDialog",
               "Wait for the peer to listen before starting a task")},
      {"limited", guiText("CollaborationDialog",
                          "Set a local spending limit (unlimited by default)")},
      {"budgetUsd",
       guiText("CollaborationDialog", "Local budget · USD"),
       {},
       {},
       false,
       PathKind::None,
       "limited"},
      {"rateUsd",
       guiText("CollaborationDialog", "Max USD per million tokens"),
       {},
       {},
       false,
       PathKind::None,
       "limited"}};
  if (room.value("chatCompletions").toBool())
    rows.append(
        {"structured",
         guiText("CollaborationDialog",
                 "Require JSON Schema replies (compatible servers only)")});
  const auto model = field(sessionModel(), "model");
  options(
      {guiText("CollaborationDialog", "Agent collaboration"), settings, rows,
       title,
       [this, target, room, title, model, rows](const QVariantMap &data) {
         const auto peer = field(data, "peer");
         const auto rounds = data.value("maxRounds").toLongLong();
         auto request = data;
         const bool limited = request.take("limited").toBool();
         if (limited) {
           request["budgetUsd"] = field(data, "budgetUsd").trimmed();
           request["rateUsd"] = field(data, "rateUsd").trimmed();
         } else {
           request.remove("budgetUsd");
           request.remove("rateUsd");
         }
         const auto price = CollaborationPrice::from(request);
         if (peer.isEmpty() || peer == field(room, "actor") || rounds <= 0 ||
             rounds > room.value("maxRounds").toLongLong() ||
             (limited && !price.valid())) {
           Feedback = badGrant(limited);
           return;
         }
         QStringList body{destination(room) + "  ·  " + field(room, "actor"),
                          guiText("SessionModelDialog", "Model for this chat") +
                              " · " + model};
         for (const auto &row : rows) {
           if (!row.VisibleIf.isEmpty() && !data.value(row.VisibleIf).toBool())
             continue;
           if (data.value(row.Key).typeId() == QMetaType::Bool) {
             body << (data.value(row.Key).toBool() ? "[✓] " : "[ ] ") +
                         row.Label;
           } else {
             body << row.Label + "  ·  " + request.value(row.Key).toString();
           }
         }
         if (limited) {
           const auto reserve = CollaborationPrice::charge(
               room.value("reserveTokens").toLongLong(), price.RateMillis);
           body << reserveText(reserve, 0);
         }
         body << QString{}
              << guiText(
                     "CollaborationDialog",
                     "Off by default. Enable both agents with each other’s "
                     "name. This chat can delegate text tasks. New tasks from "
                     "that peer wake a tool-free model, even with this panel "
                     "closed. Everyone in the channel can read the exchanges.");
         if (limited)
           body << QString{}
                << guiText("CollaborationDialog",
                           "Use the highest input, output or cache price. Only "
                           "automatic calls here count against this budget. "
                           "Ordinary "
                           "chat and the other machine are billed separately.");
         const auto back = [this, target, data] { enableAgent(target, data); };
         confirm(
             title, body.join('\n'),
             [this, target, request, model, back, limited] {
               if (!running() && field(sessionModel(), "model") == model &&
                   channelRequest(target, "agentEnable", request)) {
                 CollaborationConnection = target.Connection;
                 CollaborationDefaults = request;
                 channelAgent();
                 return;
               }
               back();
               Feedback = badGrant(limited);
             },
             back);
       },
       [this] { channelAgent(); }});
}

void WorkspaceScreen::divideWork(ChannelRef target, bool direct,
                                 QString objective) {
  const auto room = Client.activeProject().value("collaboration").toMap();
  const auto peer = field(room.value("agent").toMap(), "peer");
  const auto title = direct
                         ? guiText("CollaborationDialog", "Assign as written")
                         : guiText("CollaborationDialog", "Divide work");
  edit(direct ? title : guiText("CollaborationDialog", "Shared goal"),
       objective,
       [this, target, room, peer, direct, title](const QString &text) {
         if (text.trimmed().isEmpty())
           return false;
         const auto back = [this, target, text, direct] {
           divideWork(target, direct, text);
         };
         confirm(
             title,
             destination(room) + "   → " + peer + "\n\n" + plain(text, true),
             [this, target, text, back, direct] {
               if (channelRequest(
                       target, "agentStart",
                       {{"direct", direct},
                        {"objective", direct ? text : text.trimmed()}})) {
                 channelAgent();
                 return;
               }
               back();
               Feedback = badPost();
             },
             back);
         return false;
       });
  Back = [this] { channelAgent(); };
}
} // namespace neverd::harness::terminal
