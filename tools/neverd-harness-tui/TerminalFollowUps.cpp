//===- TerminalFollowUps.cpp - Ask about one passage -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read and continue a passage thread without changing the main chat.

#include "TerminalScreen.h"
#include "client/Passage.h"

namespace neverd::harness::terminal {
namespace {
QString followUpTitle() { return guiText("ChatTranscript", "Follow-ups"); }

QString saveError(const QVariantMap &result) {
  return result
      .value("error", guiText("PassageThread", "Could not save this draft."))
      .toString();
}

QVariantMap changeThread(WorkspaceClient &client, const QVariantMap &thread,
                         const QString &action, const QString &draft = {},
                         const QVariantMap &replacement = {}) {
  const auto id = thread.value("id");
  const auto anchor =
      replacement.isEmpty() ? thread.value("anchor").toMap() : replacement;
  return client.passageThread(
      {{"action", action}, {"id", id}, {"anchor", anchor}, {"draft", draft}});
}
} // namespace

bool WorkspaceScreen::canAskSeparately(const QVariantMap &message) const {
  return Client.supportsPassageThreads() && !isSide() &&
         !field(message, "id").isEmpty() &&
         !message.value("inherited").toBool() &&
         field(message, "status") != "running";
}

void WorkspaceScreen::askSeparately(const QVariantMap &message, qsizetype start,
                                    const QString &text) {
  const auto anchor = passage::select(field(message, "id"),
                                      message.value("replyVersion", 1).toInt(),
                                      field(message, "text"), start, text);
  if (anchor.isEmpty()) {
    Feedback = guiText("Main", "Operation not completed");
    return;
  }
  openFollowUp(anchor);
}

QString WorkspaceScreen::followUpLabel(const QJsonObject &message) {
  const auto count = message["followUpCount"].toInt();
  const bool draft = message["hasFollowUpDraft"].toBool();
  if (!count && !draft)
    return {};
  QString caption = count
                        ? guiText("ChatTranscript", "Follow-ups: %1").arg(count)
                        : followUpTitle();
  if (draft)
    caption += "  ·  " + guiText("ConversationPicker", "Draft");
  return caption;
}

void WorkspaceScreen::followUpEntry(const QJsonObject &message,
                                    const QString &prefix) {
  auto caption = followUpLabel(message);
  if (caption.isEmpty())
    return;
  const auto question = message["followUpTitle"].toString().simplified();
  if (!question.isEmpty())
    caption += "  ·  " + question;
  choose(prefix + caption, [this, id = message["id"].toString(),
                            version = message["replyVersion"].toInt(1)] {
    openFollowUp({{"messageId", id}, {"version", version}});
  });
  if (!question.isEmpty())
    Choices.back().FullTitle = Choices.back().Label;
  Choices.back().Aliases = followUpTitle() + " " + message["text"].toString();
}

void WorkspaceScreen::openFollowUp(const QVariantMap &anchor) {
  const auto thread =
      Client.passageThread({{"action", "open"}, {"anchor", anchor}});
  if (field(thread, "id").isEmpty()) {
    Feedback = saveError(thread);
    return;
  }
  const auto saved = thread.value("anchor").toMap();
  // The runtime retains the original quote while a question is unfinished.
  // Changing its subject must be a separate, explicit action.
  if (!thread.value("busy").toBool() && anchor.contains("text") &&
      (anchor.value("text") != saved.value("text") ||
       anchor.value("start") != saved.value("start"))) {
    const auto draft = field(thread, "draft");
    confirm(
        guiText("PassageThread", "Use this selection"),
        field(saved, "text") + "\n\n→  " + field(anchor, "text") + "\n\n" +
            guiText("ConversationPicker", "Draft") + "\n" + draft,
        [this, thread, anchor, draft] {
          const auto result =
              changeThread(Client, thread, "save", draft, anchor);
          if (result.value("id") == thread.value("id") &&
              !result.contains("error"))
            editFollowUp(result);
          else
            Feedback = saveError(result);
        },
        [this, thread] { showFollowUp(thread); });
    return;
  }
  if (!thread.value("busy").toBool() &&
      thread.value("history").toList().isEmpty())
    editFollowUp(thread);
  else
    showFollowUp(thread);
}

bool WorkspaceScreen::saveFollowUp() {
  SaveFollowUp.stop();
  if (Current != Page::Field || FollowUp.isEmpty())
    return true;
  const auto draft = QString::fromStdString(FieldValue);
  if (draft == field(FollowUp, "draft"))
    return true;
  const auto result = changeThread(Client, FollowUp, "save", draft);
  if (result.value("id") != FollowUp.value("id") || result.contains("error") ||
      field(result, "draft") != draft) {
    Feedback = saveError(result);
    return false;
  }
  FollowUp = result;
  return true;
}

void WorkspaceScreen::rememberFollowUp() {
  // An unacknowledged passage edit must never be offered for restoration
  // to the main draft. Keep it in memory until the user reviews it.
  SaveFollowUp.stop();
  const auto draft = QString::fromStdString(FieldValue);
  const auto previous = field(FollowUp, "draft");
  if (draft.isEmpty() || draft == previous)
    return;
  auto &pending = State.interruptedFollowUps[chatKey()];
  TerminalState::PassageDraft item{field(FollowUp, "id"), draft, previous,
                                   FollowUp.value("anchor").toMap()};
  if (!pending.contains(item))
    pending.append(std::move(item));
}

void WorkspaceScreen::recoverFollowUps() {
  const auto key = chatKey();
  const auto pending = State.interruptedFollowUps.value(key);
  for (const auto &item : pending) {
    const auto title =
        TerminalText::tr("View interrupted input") + "  ·  " + followUpTitle();
    const auto suffix = pending.size() > 1
                            ? "  ·  " + item.text.simplified().left(64)
                            : QString{};
    choose(title + suffix, [this, key, item, title] {
      reader(title, field(item.anchor, "text") + "\n\n" + item.text);
      ReaderKeys.push_back({Event::CtrlY,
                            "Ctrl-Y " + guiText("ChatTranscript", "Copy"),
                            [this, item] { copyText(item.text); }});
      // The runtime checks the conversation, message and answer version.
      // A different draft written since the disconnect takes precedence.
      if (key != chatKey() || !Client.supportsPassageThreads())
        return;
      const auto thread = Client.passageThread(
          {{"action", "open"}, {"id", item.id}, {"anchor", item.anchor}});
      const auto draft = field(thread, "draft");
      if (field(thread, "id") != item.id || thread.value("busy").toBool() ||
          thread.value("anchor").toMap() != item.anchor ||
          (draft != item.saved && draft != item.text))
        return;
      MoreLabel = guiText("PassageThread", "Ask about this passage");
      More = [this, key, item, thread] {
        if (key != chatKey())
          return;
        const auto result = changeThread(Client, thread, "save", item.text);
        if (field(result, "id") != item.id ||
            field(result, "draft") != item.text) {
          Feedback = saveError(result);
          return;
        }
        auto &drafts = State.interruptedFollowUps[key];
        drafts.removeAll(item);
        if (drafts.isEmpty())
          State.interruptedFollowUps.remove(key);
        editFollowUp(result);
      };
    });
  }
}

void WorkspaceScreen::editFollowUp(QVariantMap thread) {
  edit(guiText("PassageThread", "Ask about this passage"),
       field(thread, "draft"), [this](const QString &draft) {
         if (draft.trimmed().isEmpty())
           return false;
         if (needsSetup()) {
           if (saveFollowUp()) {
             configureDraftModel();
             Feedback = TerminalText::tr(
                 "Draft kept. Save your settings, then send when ready.");
           }
           return false;
         }
         SaveFollowUp.stop();
         const auto result = changeThread(Client, FollowUp, "send", draft);
         if (result.value("id") != FollowUp.value("id")) {
           Feedback = saveError(result);
           return false;
         }
         if (result.contains("error")) {
           FollowUp = result;
           Feedback = saveError(result);
           return false;
         }
         showFollowUp(result);
         return false;
       });
  FollowUp = std::move(thread);
  Back = [this] {
    if (FollowUp.value("history").toList().isEmpty())
      chat();
    else
      showFollowUp(FollowUp);
  };
}

void WorkspaceScreen::showFollowUp(QVariantMap thread) {
  reader(followUpTitle(), {});
  ReaderLanguage = "markdown";
  updateFollowUp(thread);
}

QStringList WorkspaceScreen::followUpEditorKeys() {
  return {"F5 " + TerminalText::tr("Send"),
          TerminalText::tr("%1 New line").arg("Enter"),
          "F6 " + guiText("ExecutionView", "Details"),
          "Esc " + guiText("FunctionModesEditor", "Save")};
}

void WorkspaceScreen::updateFollowUp(const QVariantMap &thread) {
  const bool first = FollowUp.isEmpty();
  const bool busy = thread.value("busy").toBool();
  const bool wasBusy = FollowUp.value("busy").toBool();
  FollowUp = thread;
  if (first || wasBusy != busy) {
    ReaderKeys.clear();
    More = {};
    if (busy) {
      ReaderKeys.push_back(
          {Event::F7, "F7 " + guiText("PassageThread", "Stop follow-up"),
           [this] {
             const auto result = changeThread(Client, FollowUp, "cancel");
             if (result.value("id") == FollowUp.value("id"))
               showFollowUp(result);
             else
               Feedback = saveError(result);
           }});
    } else {
      MoreLabel = guiText("PassageThread", "Ask about this passage");
      More = [this] { editFollowUp(FollowUp); };
      ReaderKeys.push_back(
          {Event::F6, "F6 " + guiText("ChatTranscript", "Message actions"),
           [this] { followUpActions(); }});
    }
  }
  const auto quote = field(thread.value("anchor").toMap(), "text");
  const auto history = thread.value("history").toList();
  // Retain the roles supplied by the workspace. A name or an unfinished
  // Markdown fence in an answer cannot change the next speaker's styling.
  Body.clear();
  FollowUpSections.clear();
  auto append = [&](LineKind kind, const QString &text) {
    if (!FollowUpSections.empty()) {
      // Each section is rendered separately. Don't let its trailing CR
      // merge with our separator and shift subsequent search highlights.
      if (Body.endsWith(u'\r'))
        Body.back() = u' ';
      Body += u'\n';
    }
    Body += text;
    FollowUpSections.push_back({kind, text});
  };
  auto section = [&](LineKind kind, const QString &text) {
    if (!FollowUpSections.empty())
      append(LineKind::Text, {});
    append(kind, text);
  };
  auto exchange = [&](const QString &question, const QString &answer) {
    section(LineKind::UserHeading, speakerLabel("user"));
    append(LineKind::Question, question);
    section(LineKind::ReplyHeading, speakerLabel("assistant"));
    append(LineKind::Prose, answer);
  };
  QString previous;
  auto excerpt = [&](const QString &text) {
    if (previous != text) {
      section(LineKind::Quote, "> " + QString(text).replace("\n", "\n> "));
      previous = text;
    }
  };
  for (const auto &item : history) {
    const auto turn = item.toMap();
    excerpt(field(turn.value("anchor").toMap(), "text"));
    exchange(field(turn, "question"), field(turn, "answer"));
  }
  excerpt(quote);
  if (busy)
    exchange(field(thread, "question"), field(thread, "partial") + " …");
  else if (const auto draft = field(thread, "draft"); !draft.isEmpty()) {
    section(LineKind::UserHeading, guiText("ConversationPicker", "Draft"));
    append(LineKind::Question, draft);
  }
  Feedback = field(thread, "error");
}

void WorkspaceScreen::followUpActions() {
  const auto thread = FollowUp;
  const auto anchor = thread.value("anchor").toMap();
  const auto history = thread.value("history").toList();
  picker(followUpTitle());
  Back = [this, thread] { showFollowUp(thread); };
  choose(TerminalText::tr("Go to source"), [this, anchor, thread] {
    locateQuote(anchor, followUpTitle(),
                [this, thread] { showFollowUp(thread); });
  });
  const auto label =
      guiText("ChatTranscript", "Quote in the main conversation draft");
  for (auto n = history.size(); n > 0; --n) {
    const auto turn = history.at(n - 1).toMap();
    const auto answer = field(turn, "answer");
    choose("#" + QString::number(n) + "  " + label,
           [this, thread, label, answer] {
             confirm(
                 label, answer,
                 [this, answer] {
                   Client.attachSelection(answer, followUpTitle(), false);
                   chat();
                 },
                 [this, thread] { showFollowUp(thread); });
           });
    Choices.back().Summary = field(turn, "question").simplified();
    Choices.back().Aliases = Choices.back().Summary + " " + answer;
  }
}

} // namespace neverd::harness::terminal
