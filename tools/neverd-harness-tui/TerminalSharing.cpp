//===- TerminalSharing.cpp - Shared work in the current project ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep coordination local to the selected main conversation. A peer card
/// contains references, never its conversation text.

#include "TerminalScreen.h"

namespace neverd::harness::terminal {
namespace {
QString modeLabel(const QString &mode) {
  if (mode == "verify")
    return guiText("CoordinationDialog", "Verify existing work");
  if (mode == "collaborate")
    return guiText("CoordinationDialog", "Collaborate");
  return guiText("CoordinationDialog", "Independent · no sharing");
}

QString phaseLabel(const QString &phase) {
  if (phase == "running")
    return guiText("ExecutionView", "Running");
  if (phase == "succeeded" || phase == "passed")
    return guiText("ResearchView", "Completed");
  if (phase == "failed")
    return guiText("ExecutionView", "Failed");
  if (phase == "partial" || phase == "save_pending")
    return guiText("CoordinationDialog", "Partial result");
  if (phase == "cancelled" || phase == "stopped")
    return guiText("ExecutionView", "Stopped");
  return {};
}

QString peerCaption(const QVariantMap &peer) {
  QStringList parts{field(peer, "peer"), field(peer, "topic"),
                    phaseLabel(field(peer, "phase")), field(peer, "objectId"),
                    field(peer, "activity")};
  if (field(peer, "mode") == "verify")
    parts << modeLabel("verify");
  if (peer.value("sameFile").toBool())
    parts << guiText("CoordinationDialog", "Same file version");
  const auto signal = field(peer, "signal");
  if (signal == "request_update")
    parts << guiText("CoordinationDialog", "Requests an update");
  else if (signal == "verifying")
    parts << guiText("CoordinationDialog", "Checking your result");
  else if (signal == "reuse")
    parts << guiText("CoordinationDialog", "Plans to reuse your result");
  else if (signal == "offer_evidence")
    parts << guiText("CoordinationDialog", "Shared evidence");
  const auto batch = peer.value("batch").toMap();
  if (!batch.isEmpty())
    parts << guiText("CoordinationDialog", "Batch · %1")
                 .arg(phaseLabel(field(batch, "status")));
  parts.removeAll(QString{});
  return parts.join("  ·  ");
}

QVariantMap sharedState(const QVariantMap &project) {
  return {{"work", project.value("coordination")},
          {"room", project.value("collaboration")}};
}
} // namespace

void WorkspaceScreen::sharingCommands() {
  if (isSide() || !Client.activeProject().contains("coordination"))
    return;
  command("coordination", guiText("CoordinationDialog", "Chat coordination"),
          [this] { coordination(); });
  command("collab",
          guiText("CollaborationDialog", "Cross-machine collaboration"),
          [this] {
            ChannelFromPeers = false;
            projectChannel(Argument);
          });
}

void WorkspaceScreen::watchSharing(Action refresh) {
  InSharing = true;
  SharedSnapshot = sharedState(Client.activeProject());
  RefreshSharing = std::move(refresh);
}

// The runtime also emits workspaceChanged for draft saves. Only rebuild live
// lists, never a field being edited, a message under review or a confirmation.
void WorkspaceScreen::refreshSharing() {
  if (!InSharing && !Outgoing)
    return;
  const auto project = Client.activeProject();
  if (Outgoing) {
    const auto room = project.value("collaboration").toMap();
    if (field(room, "connection") != Outgoing->Connection ||
        room.value("sent").toLongLong() != Outgoing->Sent)
      Outgoing.reset();
  }
  if (!InSharing)
    return;
  if (!project.contains("coordination") || isSide()) {
    chat();
    return;
  }
  if (!RefreshSharing || Current != Page::Picker ||
      SharedSnapshot == sharedState(project))
    return;
  const auto refresh = RefreshSharing;
  const auto filter = Filter;
  const auto prior = matches();
  const auto selected = static_cast<size_t>(Selected);
  // During the initial fetch Disconnect may be the only row. Preserve
  // deliberate choices, but let a newly loaded inbox focus a message.
  const bool preserve = Choices.size() > 1 || !filter.isEmpty();
  const auto label = preserve && selected < prior.size()
                         ? Choices[prior[selected]].Label
                         : QString{};
  refresh();
  Filter = filter;
  if (!Filter.isEmpty())
    Selected = 0;
  const auto updated = matches();
  for (size_t i = 0; i < updated.size(); ++i)
    if (Choices[updated[i]].Label == label) {
      Selected = static_cast<int>(i);
      break;
    }
  Screen.PostEvent(ftxui::Event::Custom);
}

void WorkspaceScreen::coordination() {
  const auto work = Client.activeProject().value("coordination").toMap();
  if (isSide() || work.isEmpty()) {
    chat();
    return;
  }
  const auto self = field(work, "peer");
  picker(self.isEmpty()
             ? guiText("CoordinationDialog", "Chat coordination")
             : guiText("CoordinationDialog", "Shared work · you are %1")
                   .arg(self));
  watchSharing([this] { coordination(); });
  const auto topic = field(work, "topic");
  choose(modeLabel(field(work, "mode")) +
             (topic.isEmpty() ? QString{} : "  ·  " + topic),
         [this, work] { configureSharing(work); });
  const auto peers = work.value("peers").toList();
  for (const auto &entry : peers) {
    const auto peer = entry.toMap();
    choose(peerCaption(peer), [this, peer] { peerActions(peer); });
  }
  choose(guiText("CollaborationDialog", "Cross-machine collaboration"), [this] {
    ChannelFromPeers = true;
    projectChannel();
  });
  Feedback = !self.isEmpty() && peers.isEmpty()
                 ? guiText("CoordinationDialog",
                           "Enable coordination in another main chat, then "
                           "ask a question there.")
                 : QString{};
}

void WorkspaceScreen::configureSharing(QVariantMap work) {
  const auto title = guiText("CoordinationDialog", "Chat coordination");
  const QStringList modes{"off", "collaborate", "verify"};
  const auto topic =
      guiText("CoordinationDialog",
              "Shared label (optional) · use the same label for related work");
  options({title,
           work,
           {{"mode",
             guiText("CoordinationDialog", "This chat"),
             modes,
             {modeLabel("off"), modeLabel("collaborate"), modeLabel("verify")}},
            {"topic", topic}},
           guiText("ModelSettings", "Save"),
           [this, title, topic](const QVariantMap &values) {
             const auto mode = field(values, "mode");
             const auto label =
                 mode == "off" ? QString{} : field(values, "topic").trimmed();
             if (label.size() > values.value("topicLimit").toInt()) {
               Feedback = topic + "  ·  " + field(values, "topicLimit");
               return;
             }
             QString body = modeLabel(mode);
             if (!label.isEmpty())
               body += "\n" + label;
             if (mode != "off")
               body +=
                   "\n\n" +
                   guiText("CoordinationDialog",
                           "Until you close Harness, participating main chats "
                           "in this project share the label, status, object "
                           "and result references with their models. No chat "
                           "text or drafts. This does not change tool access.");
             confirm(
                 title, body,
                 [this, mode, label, values] {
                   if (Client.updateCoordination(ProjectId, SessionId, mode,
                                                 label)) {
                     coordination();
                     return;
                   }
                   configureSharing(values);
                   Feedback = guiText("CoordinationDialog",
                                      "Finish active work and clear queued "
                                      "messages before changing sharing.");
                 },
                 [this, values] { configureSharing(values); });
           },
           [this] { coordination(); }});
}

void WorkspaceScreen::peerActions(QVariantMap peer) {
  picker(peerCaption(peer));
  Back = [this] { coordination(); };
  const auto id = field(peer, "evidence_id");
  if (!id.isEmpty())
    choose(guiText("ReviewView", "View evidence · %1").arg(id),
           [this, id] { readEvidence(id); });
  const auto report = field(peer, "report");
  if (!report.isEmpty())
    choose(guiText("CoordinationDialog", "View report"), [this, peer, report] {
      // Never reopen the path supplied by the peer. The runtime checks the
      // shared report against the original receipt before returning its text.
      if (!Client.previewPeerReport(ProjectId, SessionId, field(peer, "peer"),
                                    report)) {
        Feedback = guiText("CoordinationDialog",
                           "This report changed or is no longer shared.");
        return;
      }
      reader(Client.previewTitle(), Client.previewText());
      Back = [this] { coordination(); };
    });
  choose(guiText("CoordinationDialog", "Open chat"),
         [this, id = field(peer, "sessionId")] { openSession(ProjectId, id); });
}
} // namespace neverd::harness::terminal
