//===- TerminalSessions.cpp - Conversation and queue navigation ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Work with saved conversations, side chats, alternate drafts and queued
/// inputs.

#include "TerminalScreen.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <algorithm>
#include <utility>

namespace neverd::harness::terminal {
namespace {
QString conversationName(const QVariantMap &row) {
  const auto name = field(row, "title");
  return name.isEmpty()
             ? TerminalText::tr("Conversation ") +
                   (row.value("number").toInt() ? field(row, "number")
                                                : field(row, "id").left(8))
             : name;
}
} // namespace

void WorkspaceScreen::sessionCommands() {
  command("next", guiText("ShortcutGuide", "Next conversation"),
          [this] { nextChat(1); });
  command("previous", guiText("ShortcutGuide", "Previous conversation"),
          [this] { nextChat(-1); });
  if (!PreviousChats.empty())
    command("back", guiText("Main", "Back to visited conversation"),
            [this] { revisitChat(false); });
  if (!NextChats.empty())
    command("forward", guiText("Main", "Forward to visited conversation"),
            [this] { revisitChat(true); });
  command("links", TerminalText::tr("Links and file locations"), [this] {
    if (!Argument.isEmpty()) {
      openLink(Argument);
      return;
    }
    // The command opens directly from the draft. Only the message actions
    // menu needs to reopen the selected message on Escape.
    if (Located && Located->Message >= 0 &&
        Located->Message < Messages.size()) {
      messageLinks(Messages.at(Located->Message)["text"].toString());
      return;
    }
    for (auto i = Messages.crbegin(); i != Messages.crend(); ++i) {
      if (i->value("role") == "assistant") {
        messageLinks(i->value("text").toString());
        return;
      }
    }
    messageLinks({});
  });
  command(
      "new",
      isSide()
          ? guiText("SideChatView", "New side chat from the main conversation")
          : guiText("ProjectSidebar", "New conversation"),
      [this] {
        const bool useSide = isSide();
        if (useSide ? Client.createSideChat() : Client.createSession(ProjectId))
          switchChat(useSide);
      });
  command("resume",
          "Ctrl-K   " + guiText("Main", "Search projects and conversations"),
          [this] { sessions(Argument); });
  command("rename", guiText("Main", "Rename conversation"),
          [this] { renameChat(Argument); });
  command("export", guiText("Main", "Export conversation…") + "  ·  Markdown",
          [this] { exportChat(Argument); });
  if (!isSide()) {
    if (Client.supportsRelatedChats())
      command("related", guiText("ChatTranscript", "Related chats"),
              [this] { relatedChats(Argument); });
    command("pin",
            Client.activeProject().value("sessionPinned").toBool()
                ? guiText("Main", "Unpin conversation")
                : guiText("Main", "Pin conversation"),
            [this] { togglePin(); });
    command("archive", guiText("Main", "Archive conversation"), [this] {
      const auto project = ProjectId, session = SessionId;
      confirm(guiText("Main", "Archive conversation"),
              field(Client.activeProject(), "name") + "\n\n" +
                  field(Client.activeProject(), "sessionTitle"),
              [this, project, session] {
                if (Client.archiveSession(project, session)) {
                  switchChat(false);
                  Feedback =
                      guiText("Main", "Archived. Restore it in Workspace "
                                      "settings → Archived conversations.");
                } else
                  chat();
              });
    });
    command("delete", guiText("Main", "Delete conversation…"), [this] {
      deleteSession(Client.activeProject(),
                    {{"id", SessionId},
                     {"title", field(Client.activeProject(), "sessionTitle")}});
    });
  } else {
    command("main", guiText("ResearchView", "Main conversation"),
            [this] { switchChat(false); });
    command(
        "inherited",
        guiText("SideChatView", "Inherited messages: %1")
            .arg(side()->inheritedMessages().size()),
        [this] {
          QStringList rows;
          for (const auto &item : side()->inheritedMessages()) {
            const auto message = item.toMap();
            rows << speakerLabel(field(message, "role")) + "\n" +
                        field(message, "text");
          }
          const auto at =
              QDateTime::fromString(side()->forkedAt(), Qt::ISODate);
          if (!rows.isEmpty() && at.isValid())
            rows.prepend(guiText("SideChatView",
                                 "Inherited on %1. Both conversations continue "
                                 "separately, and side answers can be quoted "
                                 "back into the main conversation.")
                             .arg(QLocale().toString(at.toLocalTime(),
                                                     QLocale::ShortFormat)));
          reader(guiText("ResearchView", "Main conversation"),
                 rows.isEmpty()
                     ? guiText("SideChatView", "No main conversation history · "
                                               "Starts independently here")
                     : rows.join("\n\n"));
        });
  }
  command("archived", guiText("WorkspaceSettings", "Archived conversations"),
          [this] { archive(); });
  command(
      "side", "Ctrl-B   " + guiText("SideChatView", "Side chat history"),
      [this] { sideChats(); }, "chat");
  command(
      isSide() ? "prompts" : "history",
      guiText("PromptHistory", "Search prompts in this chat"),
      [this] { prompts(Argument); }, isSide() ? "" : "prompts");
  if (isSide())
    command("history", guiText("SideChatView", "Side chat history"),
            [this] { sideChats(); });
  command("stash",
          "Ctrl-S   " + (stashed() < 0 ? guiText("ChatComposer", "Stash draft")
                         : Draft.empty() && attachments().isEmpty()
                             ? guiText("ChatComposer", "Restore draft")
                             : guiText("ChatComposer", "Swap drafts")),
          [this] { swapDraft(); });
  command("queue",
          TerminalText::tr("F3   Activity and queue") + "  ·  " +
              QString::number(pending().size()),
          [this] { queue(); });
  command("messages", guiText("ChatTranscript", "Message actions"),
          [this] { messagePicker({}, Argument); });
  command("copy", guiText("ChatComposer", "Copy reply or block · [N]"),
          [this] { copyReply(Argument); });
  command(
      "rewind", guiText("ChatComposer", "Rewind to a question"),
      [this] { messagePicker("rewind", Argument); }, "undo");
  command("branch", guiText("ChatTranscript", "Branch from this message"),
          [this] { messagePicker("branch", Argument); });
  command("fork", guiText("ChatTranscript", "Fork into a new chat"),
          [this] { messagePicker("fork", Argument); });
  command("outline", guiText("ChatTranscript", "Reply outline"),
          [this] { messagePicker("outline", Argument); });
  command("map", guiText("ChatTranscript", "Conversation map") + "  ·  Ctrl-T",
          [this] { conversationMap(Argument); });
  command("edit", guiText("ChatTranscript", "Edit message"),
          [this] { messagePicker("edit", Argument); });
}

void WorkspaceScreen::openSession(const QString &project, const QString &id) {
  if (Client.selectSession(project, id)) {
    if (ProjectId != project || SessionId != id || isSide())
      saveLocation();
    switchChat(false);
  }
}

void WorkspaceScreen::relatedChats(QString query) {
  picker(guiText("ChatTranscript", "Related chats"));
  Filter = std::move(query);
  const auto project = ProjectId;
  const auto hits = Client.relatedChats();
  if (hits.isEmpty())
    EmptyChoices =
        guiText("ChatTranscript", "No other chats share these references");
  for (const auto &hit : hits) {
    const auto item = hit.toMap();
    const auto session = field(item, "id");
    const auto question = field(item, "question");
    auto reason = field(item, "detail");
    const auto count = item.value("count").toInt();
    if (count > 1)
      reason += "  +" + QString::number(count - 1);
    choose(conversationName(item), [this, project, session, question] {
      // The original conversation has an empty session ID. Only navigate
      // after the runtime has actually selected the intended conversation.
      if (ProjectId != project || isSide())
        return;
      openSession(project, session);
      if (ProjectId == project && SessionId == session)
        jumpTo({{"id", question}});
    });
    Choices.back().Summary = reason;
    Choices.back().Aliases = reason;
  }
}

void WorkspaceScreen::sessions(QString filter) {
  picker(guiText("Main", "Search projects and conversations"));
  Filter = std::move(filter);
  Current = Page::Sessions;
  const auto approvals = Client.analysisObjectApprovals();
  Sections = {{guiText("ConversationPicker", "All"), {}},
              {guiText("ConversationPicker", "Pinned"), {}},
              {guiText("ConversationPicker", "Drafts"), {}},
              {guiText("ConversationPicker", "Running"), {}},
              {guiText("ConversationPicker", "Needs approval"), {}}};
  const auto projects = Client.projects();
  // Keep pinned chats at the top across projects, preserving the runtime's
  // existing order within each group.
  for (const bool pinned : {true, false}) {
    for (const auto &p : projects) {
      const auto project = p.toMap();
      const auto projectId = field(project, "id");
      for (const auto &item : project.value("sessions").toList()) {
        const auto row = item.toMap();
        if (row.value("pinned").toBool() != pinned)
          continue;
        const auto id = field(row, "id");
        const bool current = ProjectId == projectId && SessionId == id;
        const bool active = row.value("running").toBool();
        const bool draft = current && !isSide()
                               ? !Draft.empty() || !attachments().empty()
                               : row.value("hasDraft").toBool();
        const bool waiting = std::any_of(
            approvals.cbegin(), approvals.cend(), [&](const QVariant &value) {
              auto request = value.toMap();
              return field(request, "projectId") == projectId &&
                     field(request, "sessionId") == id;
            });
        const auto index = Choices.size();
        Sections[0].Items.push_back(index);
        QStringList parts{conversationName(row), field(project, "name")};
        if (pinned) {
          Sections[1].Items.push_back(index);
          parts << guiText("ConversationPicker", "Pinned");
        }
        if (draft) {
          Sections[2].Items.push_back(index);
          parts << guiText("ConversationPicker", "Draft");
        }
        if (active) {
          Sections[3].Items.push_back(index);
          parts << guiText("ConversationPicker", "Running");
        }
        if (waiting) {
          Sections[4].Items.push_back(index);
          parts << guiText("ConversationPicker", "Needs approval");
        }
        if (!field(row, "lastMessageAt").isEmpty())
          parts << localStamp(field(row, "lastMessageAt"), true);
        const QString marker = current ? "* " : "  ";
        choose(marker + parts.join("  ·  "),
               [this, projectId, id] { openSession(projectId, id); });
        Choices.back().ChatTitleEnd = marker.size() + parts.first().size();
        Choices.back().Aliases =
            projectId + " " + id + " " + field(project, "directory");
        Choices.back().FullTitle = parts.first();
        QStringList detail{field(project, "name"),
                           localStamp(field(row, "lastMessageAt")),
                           "#" + id.left(8)};
        detail.removeAll({});
        Choices.back().Summary =
            detail.join("  ·  ") + "\n" +
            QDir::toNativeSeparators(field(project, "directory"));
        Choices.back().Details = [this, project, row] {
          sessionActions(project, row);
        };
      }
    }
  }
}

void WorkspaceScreen::sessionActions(QVariantMap project, QVariantMap row) {
  const auto pid = field(project, "id"), id = field(row, "id");
  const bool pinned = row.value("pinned").toBool();
  const auto name = conversationName(row);
  auto restore = [this, query = Filter, section = Section, pid, id,
                  back = Back] {
    sessions(query);
    Back = back;
    Section = section;
    const auto items = matches();
    for (size_t i = 0; i < items.size(); ++i)
      if (Choices[items[i]].Aliases.startsWith(pid + " " + id + " ")) {
        Selected = static_cast<int>(i);
        break;
      }
  };
  picker(guiText("ProjectSidebar", "Conversation menu") + "  ·  " + name);
  Back = restore;
  choose(guiText("GoalStrip", "Details…"), [this, name, project, row, id,
                                            restore] {
    QStringList info{name, field(project, "name"), field(project, "directory"),
                     localStamp(field(row, "lastMessageAt")), id};
    info.removeAll({});
    reader(guiText("ProjectSidebar", "Conversation menu"), info.join("\n\n"));
    Back = restore;
  });
  choose(pinned ? guiText("Main", "Unpin conversation")
                : guiText("Main", "Pin conversation"),
         [this, pid, id, pinned, restore] {
           if (Client.setSessionPinned(pid, id, !pinned))
             restore();
         });
  choose(guiText("Main", "Rename conversation"),
         [this, pid, id, name, restore] {
           ask(guiText("Main", "Rename conversation"), name,
               [this, pid, id, restore](const QString &value) {
                 if (Client.renameSession(pid, id, {}, value))
                   restore();
                 return false;
               });
           Back = restore;
         });
  choose(guiText("Main", "Export conversation…"), [this, project, id, restore] {
    askPath(
        PathKind::Save, guiText("Main", "Export conversation…") + "  ·  .md",
        {},
        [this, project, id, restore](const QString &path) {
          if (!path.isEmpty() && Client.exportToPath(project, id, {}, path))
            restore();
          return false;
        },
        field(project, "directory"));
    Back = restore;
  });
}

void WorkspaceScreen::renameChat(QString name) {
  auto apply = [this, project = ProjectId, session = SessionId,
                target = SideId](const QString &title) {
    if (title.size() > Client.chatNameLimit()) {
      Feedback = guiText("Main", "Rename conversation") + "   " +
                 QString::number(title.size()) + " / " +
                 QString::number(Client.chatNameLimit());
      return false;
    }
    return Client.renameSession(project, session, target, title);
  };
  if (!name.isEmpty()) {
    if (apply(name))
      chat();
    return;
  }
  ask(guiText("Main", "Rename conversation"),
      isSide() ? side()->title()
               : field(Client.activeProject(), "sessionTitle"),
      apply);
}

void WorkspaceScreen::togglePin() {
  if (Client.setSessionPinned(
          ProjectId, SessionId,
          !Client.activeProject().value("sessionPinned").toBool()))
    chat();
}

void WorkspaceScreen::exportChat(QString fileName) {
  auto apply = [this](const QString &name) {
    if (name.isEmpty()) {
      Feedback = TerminalText::tr("Enter a file path.");
      return false;
    }
    return Client.exportCurrentSession(name, isSide());
  };
  if (!fileName.isEmpty()) {
    if (apply(fileName))
      chat();
    return;
  }
  picker(guiText("ChatComposer", "Export conversation · clipboard or [file]"));
  choose(guiText("Main", "Export conversation…") + "  ·  .md", [this, apply] {
    askPath(PathKind::Save,
            guiText("Main", "Export conversation…") + "  ·  .md", {}, apply);
  });
  choose(guiText("ChatTranscript", "Copy") + "  ·  Markdown", [this] {
    const auto text = Client.sessionMarkdown(ProjectId, SessionId, SideId);
    if (!text.isEmpty())
      copyText(text);
  });
}

void WorkspaceScreen::deleteSession(QVariantMap project, QVariantMap session) {
  const auto name = conversationName(session);
  const auto projectId = field(project, "id"), id = field(session, "id");
  confirm(
      guiText("Main", "Delete “%1”?").arg(name),
      field(project, "directory") + "\n" + id + "\n\n" +
          guiText(
              "Main",
              "This permanently deletes the conversation and its side chats, "
              "including drafts, context, plans and goals. Project files, "
              "analysis objects, memory, evidence and run logs are kept."),
      [this, projectId, id] {
        const bool current = ProjectId == projectId && SessionId == id;
        if (Client.deleteSession(projectId, id) && current)
          switchChat(false);
        else
          chat();
      });
}

void WorkspaceScreen::archive() {
  picker(guiText("WorkspaceSettings", "Archived conversations"));
  for (const auto &p : Client.projects()) {
    const auto project = p.toMap();
    for (const auto &item : project.value("archived").toList()) {
      const auto row = item.toMap();
      const auto name =
          conversationName(row) + "  ·  " + field(project, "name");
      const auto id = field(row, "id"), pid = field(project, "id");
      choose(name, [this, project, row, id, pid, name] {
        picker(name);
        Back = [this] { archive(); };
        choose(guiText("WorkspaceSettings", "Restore conversation"),
               [this, id, pid] {
                 if (Client.restoreSession(pid, id))
                   openSession(pid, id);
               });
        choose(guiText("Main", "Export conversation…"), [this, project, id] {
          askPath(
              PathKind::Save,
              guiText("Main", "Export conversation…") + "  ·  .md", {},
              [this, project, id](const QString &path) {
                return !path.isEmpty() &&
                       Client.exportToPath(project, id, {}, path);
              },
              field(project, "directory"));
        });
        choose(guiText("Main", "Delete conversation…"),
               [this, project, row] { deleteSession(project, row); });
      });
    }
  }
  if (Choices.empty())
    reader(Title, guiText("WorkspaceSettings", "No archived conversations"));
}

void WorkspaceScreen::sideChats() {
  picker(guiText("SideChatView", "Side chat history"));
  if (isSide())
    choose("← " + guiText("ResearchView", "Main conversation"),
           [this] { switchChat(false); });
  for (const auto &item : Client.sideChats()) {
    const auto row = item.toMap();
    const auto id = field(row, "id");
    auto title = field(row, "title");
    if (title.isEmpty())
      title = guiText("Main", "Side chat") + "  ·  " + id.left(8);
    auto caption = (id == SideId ? "• " : "  ") + title;
    const auto titleEnd = caption.size();
    if (row.value("running").toBool())
      caption += "  ·  " + guiText("ConversationPicker", "Running");
    choose(std::move(caption), [this, id] {
      if (Client.selectSideChat(id))
        switchChat(true);
    });
    Choices.back().ChatTitleEnd = titleEnd;
  }
  choose("+ " + guiText("SideChatView",
                        "New side chat from the main conversation"),
         [this] {
           if (Client.createSideChat())
             switchChat(true);
         });
}

void WorkspaceScreen::swapDraft() {
  const auto restore = stashed();
  if (restore < 0 && Draft.empty() && attachments().isEmpty()) {
    chat();
    return;
  }
  saveDraft();
  // The runtime and the GUI store UTF-16 offsets. FTXUI addresses UTF-8 bytes.
  const auto position = QString::fromUtf8(Draft.data(), DraftCursor).size();
  if (!Client.swapDraft(isSide(), static_cast<int>(position)))
    return;
  restoreDraft();
  if (restore >= 0)
    DraftCursor = static_cast<int>(
        QString::fromStdString(Draft).left(restore).toUtf8().size());
  chat();
}

void WorkspaceScreen::insertPrompt(const QString &value) {
  const auto insert = (Draft.empty() ? value : "\n\n" + value).toStdString();
  Draft.insert(static_cast<size_t>(DraftCursor), insert);
  DraftCursor += static_cast<int>(insert.size());
  saveDraft();
  chat();
}

void WorkspaceScreen::prompts(QString filter) {
  picker(guiText("PromptHistory", "Search prompts in this chat"));
  Filter = std::move(filter);
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto &row = *it;
    const auto prompt = row["text"].toString();
    if (row["role"] != "user" || !row["goalId"].toString().isEmpty() ||
        row.value("inherited").toBool() || prompt.trimmed().isEmpty())
      continue;
    choose(prompt.simplified(), [this, prompt] { insertPrompt(prompt); });
  }
  if (Choices.empty())
    reader(Title, guiText("PromptHistory", "No previous prompts"));
}

void WorkspaceScreen::queue(QString selected) {
  const auto inputs = pending();
  picker(TerminalText::tr("Activity") + "  ·  " +
         (paused() ? guiText("InputQueue", "Queued: %1 · Paused")
                   : guiText("InputQueue", "Queued: %1"))
             .arg(inputs.size()));
  if (inputs.isEmpty()) {
    reader(Title, TerminalText::tr("No active tasks or queued messages."));
    return;
  }
  Current = Page::Queue;
  const auto run = usage().value("run").toMap();
  for (const auto &item : inputs) {
    const auto row = item.toMap();
    if (field(row, "id") == selected)
      Selected = static_cast<int>(Choices.size());
    choose(QString::number(Choices.size() + 1) + "  " +
               inputSummary(row).simplified(),
           [this, row] { queueItem(row); });
    Choices.back().Details = promoteQueued(row, run);
  }
  if (paused())
    chooseResume(guiText("InputQueue", "Resume queue"));
  else
    choose(guiText("InputQueue", "Pause queue"),
           [this, id = field(inputs.first().toMap(), "id")] {
             if (Client.updateQueuedInput(id, "pause", {}, isSide()))
               queue();
           });
}

WorkspaceScreen::Action WorkspaceScreen::promoteQueued(const QVariantMap &row,
                                                       const QVariantMap &run) {
  if (!run.value("canSteer").toBool() || row.value("textRecovery").toBool() ||
      imageCount(row.value("context").toList()) ||
      field(row, "objectId") != field(run, "objectId"))
    return {};
  // The list can outlive both the row and the turn. Use the identities
  // shown to the user; never redirect a replacement run or send the draft.
  return [this, id = field(row, "id"), target = field(run, "id")] {
    if (Client.steerQueuedInput(id, target, isSide()))
      chat();
    else
      queue(id);
  };
}

void WorkspaceScreen::queueItem(QVariantMap row) {
  const auto id = field(row, "id");
  const auto inputs = pending();
  const auto index = inputs.indexOf(row);
  if (index < 0) {
    queue();
    return;
  }
  picker(inputSummary(row).simplified());
  Back = [this, id] { queue(id); };
  const auto body = field(row, "text");
  choose(paused() ? guiText("InputQueue", "Edit queued message")
                  : guiText("InputQueue", "Pause queue and edit"),
         [this, id, body] {
           if (!Client.updateQueuedInput(id, "pause", {}, isSide())) {
             queue();
             return;
           }
           edit(guiText("InputQueue", "Edit queued message"), body,
                [this, id](const QString &text) {
                  if (Client.updateQueuedInput(id, "edit", text, isSide())) {
                    queue(id);
                    Feedback = guiText("InputQueue",
                                       "Queue paused. Resume when ready.");
                  }
                  return false;
                });
           Back = [this, id] { queue(id); };
         });
  const auto context = row.value("context").toList();
  for (const auto &item : context) {
    const auto ref = item.toMap();
    if (field(ref, "kind") == "image")
      choose(guiText("ImageStrip", "View image") + "  ·  " +
                 field(ref, "title"),
             [this, ref, row] {
               viewImage(ref, false, [this, row] { queueItem(row); }, true);
             });
  }
  if (auto promote = promoteQueued(row, usage().value("run").toMap()))
    choose(guiText("Conversation", "Add to the current task"),
           std::move(promote));
  if (index > 0)
    choose(guiText("InputQueue", "Move up"), [this, id] {
      if (Client.updateQueuedInput(id, "up", {}, isSide()))
        queue(id);
    });
  if (index + 1 < inputs.size())
    choose(guiText("InputQueue", "Move down"), [this, id] {
      if (Client.updateQueuedInput(id, "down", {}, isSide()))
        queue(id);
    });
  choose(guiText("InputQueue", "Remove from queue"),
         [this, id, body = inputSummary(row)] {
           confirm(
               guiText("InputQueue", "Remove from queue"), body,
               [this, id] {
                 if (auto *target = side())
                   target->discardQueuedInput(id);
                 else
                   Client.discardQueuedInput(id);
                 queue();
               },
               [this, id] { queue(id); });
         });
}
} // namespace neverd::harness::terminal
