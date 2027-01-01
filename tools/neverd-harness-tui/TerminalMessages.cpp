//===- TerminalMessages.cpp - Message actions and transcript navigati ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preview revisions before changing chat history. Use the runtime's immutable
/// IDs.

#include "TerminalScreen.h"

#include <algorithm>
#include <cstdio>

namespace neverd::harness::terminal {
namespace {
QString branchTitle(const QString &mode) {
  if (mode == "fork")
    return guiText("ChatTranscript", "Fork into a new chat");
  if (mode == "rewind")
    return guiText("ChatComposer", "Rewind to a question");
  return guiText("ChatTranscript", "Branch from this message");
}
QString messageSummary(const QString &role, const QString &text) {
  if (role != "assistant" || (!text.contains("```") && !text.contains("~~~")))
    return text.simplified();
  MarkdownBlocks blocks;
  QString summary;
  for (const auto &line : QStringView(text).split('\n')) {
    if (blocks.consume(line) != LineKind::Fence)
      summary += line;
    summary += ' ';
  }
  return summary.simplified();
}

struct ReplyCode {
  QString Language, Text;
  qsizetype Start;
};

QList<ReplyCode> codeBlocks(const QString &text) {
  QList<ReplyCode> result;
  MarkdownBlocks blocks;
  qsizetype offset = 0, start = 0;
  QString language;
  for (const auto &part : QStringView(text).split('\n')) {
    if (blocks.consume(part) == LineKind::Fence) {
      if (blocks.inCode()) {
        start = offset + part.size() + 1;
        language = blocks.language();
      } else if (start < offset) {
        auto end = offset - 1;
        if (end > start && text.at(end - 1) == '\r')
          --end;
        if (end > start)
          result.append({language, text.sliced(start, end - start), start});
      }
    }
    offset += part.size() + 1;
  }
  return result;
}
} // namespace

void WorkspaceScreen::messagePicker(QString mode, QString query) {
  picker(mode.isEmpty()      ? guiText("ChatTranscript", "Message actions")
         : mode == "edit"    ? guiText("ChatTranscript", "Edit message")
         : mode == "outline" ? guiText("ChatTranscript", "Reply outline")
                             : branchTitle(mode));
  Filter = std::move(query);
  const auto speakerWidth = std::max(columns(speakerLabel("user")),
                                     columns(speakerLabel("assistant")));
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto row = it->toVariantMap();
    const auto role = field(row, "role");
    const auto state = field(row, "status");
    if (field(row, "id").isEmpty() || (role != "user" && role != "assistant"))
      continue;
    if ((mode == "fork" && (role != "assistant" || state != "succeeded")) ||
        (mode == "outline" && role != "assistant") ||
        (mode == "rewind" && (role != "user" || state != "saved" ||
                              !field(row, "goalId").isEmpty())))
      continue;
    if (mode == "edit" &&
        (running() || Client.reviewBusy() || !field(row, "goalId").isEmpty() ||
         row.value("inherited").toBool() ||
         (state != "saved" && state != "succeeded")))
      continue;
    if (Located && field(row, "id") == Located->Id)
      Selected = static_cast<int>(Choices.size());
    const auto name = speakerLabel(role);
    choose(name + QString(speakerWidth - columns(name) + 3, ' ') +
               messageSummary(role, inputSummary(row)),
           [this, row, mode] {
             if (mode.isEmpty())
               messageActions(row);
             else if (mode == "edit")
               editMessage(row);
             else if (mode == "outline")
               outline(row);
             else
               branch(row, mode);
           });
    Choices.back().Summary = localStamp(field(row, "createdAt"));
    if (mode.isEmpty() && !field(row, "text").isEmpty())
      Choices.back().Details = [this, row] {
        const auto query = Filter;
        const int index = Selected;
        messageDetails(row);
        Back = [this, query, index] {
          messagePicker({}, query);
          Selected = index;
        };
      };
    if (field(row, "inputKind") == "steer" && state == "saved")
      Choices.back().Summary +=
          "  ·  " + guiText("ChatTranscript", "Added to the current task");
  }
  if (!Filter.isEmpty())
    Selected = 0;
}

void WorkspaceScreen::jumpTo(const QVariantMap &message, qsizetype position,
                             qsizetype length) {
  const auto id = field(message, "id");
  for (qsizetype i = 0; i < Messages.size(); ++i) {
    const auto &current = Messages.at(i);
    if (current["id"] != id)
      continue;
    jumpToRow(i, position, length);
    return;
  }
  Feedback = guiText("neverd::harness::HarnessController",
                     "The conversation changed. Preview the branch again.");
}

void WorkspaceScreen::jumpToRow(qsizetype row, qsizetype position,
                                qsizetype length) {
  const auto &current = Messages.at(row);
  const auto text = plain(current["text"].toString(), true);
  const auto begin = text.left(position).toUtf8().size();
  SearchedFor.clear();
  Located = LocatedPassage{row,
                           current["id"].toString(),
                           messageRun(row),
                           begin,
                           begin + text.mid(position, length).toUtf8().size(),
                           true};
  Follow = false;
  chat();
}

void WorkspaceScreen::messageDetails(const QVariantMap &row) {
  const auto role = field(row, "role");
  showMessageText(
      row, speakerLabel(role) + "  ·  " + localStamp(field(row, "createdAt")),
      field(row, "text"), role == "assistant" ? "markdown" : QString{});
}

void WorkspaceScreen::messageActions(QVariantMap row) {
  const auto role = field(row, "role"), id = field(row, "id"),
             text = field(row, "text"), status = field(row, "status"),
             run = field(row, "runId");
  const bool reply = role == "assistant";
  const auto context = row.value("context").toList();
  const bool photoOnly = text.isEmpty() && imageCount(context) > 0;
  picker(speakerLabel(role) + "  ·  " +
         messageSummary(role, inputSummary(row)));
  Back = [this] { messagePicker(); };
  if (!photoOnly) {
    choose(guiText("ExecutionView", "Details"),
           [this, row] { messageDetails(row); });
    choose(TerminalText::tr("Links and file locations"),
           [this, row] { messageSource(row); });
  }
  choose(reply ? guiText("ChatTranscript", "Start of reply")
               : guiText("PromptHistory", "Go to question"),
         [this, row] { jumpTo(row); });
  if (reply)
    choose(guiText("ChatTranscript", "Reply outline"),
           [this, row] { outline(row); });
  if (!run.isEmpty()) {
    choose(TerminalText::tr("Evidence from this reply"),
           [this, run] { evidence(run); });
    choose(guiText("ExecutionView", "Execution"),
           [this, run] { execution(run); });
  }
  replyActions(row);
  if (!isSide() && Client.supportsPassageThreads())
    followUpEntry(QJsonObject::fromVariantMap(row));
  for (const auto &item : context) {
    const auto value = item.toMap();
    if (photoOnly && !Selected && field(value, "kind") == "image")
      Selected = static_cast<int>(Choices.size());
    choose("↳  " + field(value, "title") + "  ·  " +
               (field(value, "kind") == "image"
                    ? guiText("ImageStrip", "View image")
                    : field(value, "kind")),
           [this, value, row] {
             reference(value, false, [this, row] { messageActions(row); });
           });
  }
  if (!text.isEmpty()) {
    choose(guiText("ChatTranscript", "Add to draft"), [this, text] {
      confirm(guiText("ChatTranscript", "Add to draft"), text,
              [this, text] { insertPrompt(text); });
    });
    choose(guiText("SelectionActions", "Quote"),
           [this, row] { quoteSelection(row); });
    if (canAskSeparately(row))
      choose(guiText("SelectionActions", "Ask separately"),
             [this, row, text] { askSeparately(row, 0, text); });
    choose(guiText("ChatTranscript", "Copy"), [this, text] { copyText(text); });
    if (reply) {
      int index = 0;
      for (const auto &block : codeBlocks(text)) {
        const auto title = guiText("ReplyPicker", "Code") + " " +
                           QString::number(++index) + "  " + block.Language;
        choose(title + "  ·  " + block.Text.simplified().left(70),
               [this, block, title, row] {
                 picker(title);
                 Back = [this, row] { messageActions(row); };
                 choose(guiText("ExecutionView", "Details"), [this, block,
                                                              title, row] {
                   showMessageText(row, title, block.Text,
                                   syntax::fence(block.Language), block.Start);
                 });
                 choose(guiText("MarkdownView", "Copy code block"),
                        [this, block] { copyText(block.Text); });
                 choose(guiText("MarkdownView", "Attach as reference"),
                        [this, block, title, row] {
                          confirm(title, block.Text, [this, block, title, row] {
                            attachQuote(row, title, block.Text, block.Start);
                          });
                        });
                 choose(guiText("ChatTranscript", "Add to draft"),
                        [this, block, title] {
                          confirm(title, block.Text,
                                  [this, block] { insertPrompt(block.Text); });
                        });
               });
      }
    }
    if (isSide() && reply && status == "succeeded")
      choose(guiText("ChatTranscript", "Quote in the main conversation draft"),
             [this, id, text] {
               confirm(guiText("ChatTranscript",
                               "Quote in the main conversation draft"),
                       text, [this, id] {
                         Client.quoteSideAnswer(id);
                         switchChat(false);
                       });
             });
    if (!isSide())
      choose(guiText("SelectionActions", "Ask in side chat"),
             [this, row, text] {
               askInSideChat(text, [this, row] { messageActions(row); });
             });
  }
  if (!running() && !Client.reviewBusy() && field(row, "goalId").isEmpty() &&
      !row.value("inherited").toBool() &&
      (status == "saved" || status == "succeeded"))
    choose(guiText("ChatTranscript", "Edit message"),
           [this, row] { editMessage(row); });
  if (!reply && status == "saved" && field(row, "goalId").isEmpty())
    choose(branchTitle("rewind"), [this, row] { branch(row, "rewind"); });
  if (reply && status == "succeeded")
    choose(branchTitle("fork"), [this, row] { branch(row, "fork"); });
  if (status == "saved" || status == "succeeded" || status == "partial")
    choose(branchTitle("branch"), [this, row] { branch(row, "branch"); });
  const auto turn = row.value("turnUsage").toMap();
  if (!turn.isEmpty())
    choose(guiText("TurnUsageLabel", "Timing and usage"),
           [this, turn] { usageView(turn); });
  if (reply && !Messages.isEmpty() && Messages.constLast()["id"] == id &&
      (status == "interrupted" || status == "failed")) {
    const auto recovery = field(turn, "recovery");
    for (const bool repair : {false, true}) {
      if (recovery != "prefix" && !(repair && recovery == "format"))
        continue;
      const auto label = repair
                             ? guiText("ChatTranscript", "Repair in a copy")
                             : guiText("ChatTranscript", "Draft continuation");
      choose(label, [this, label, text, id, repair] {
        confirm(label, text, [this, id, repair] {
          const bool target = repair || isSide();
          if (Client.prepareReplyRecovery(id, isSide(), repair))
            switchChat(target);
          else {
            chat();
            Feedback = guiText("Main", "Operation not completed");
          }
        });
      });
    }
  }
}

qsizetype WorkspaceScreen::replyAfter(qsizetype input) const {
  for (auto i = input + 1; i < Messages.size(); ++i) {
    const auto &row = Messages.at(i);
    const auto role = row["role"];
    if (role == "assistant")
      return i;
    if (role == "user" && row["inputKind"] != "steer")
      break;
  }
  return -1;
}

QString WorkspaceScreen::messageRun(qsizetype index) const {
  const auto &row = Messages.at(index);
  const auto run = row["runId"].toString();
  if (!run.isEmpty() || row["role"] != "user")
    return run;
  return Messages.value(replyAfter(index)).value("runId").toString();
}

void WorkspaceScreen::replyActions(const QVariantMap &row) {
  if (Ticket || running() || Client.running() || Client.reviewBusy() ||
      !pending().empty() || !Client.pendingInputs().empty())
    return;
  for (const auto &side : Client.sideChats())
    if (side.toMap().value("running").toBool())
      return;

  const auto selected = field(row, "id");
  const auto found = std::find_if(Messages.cbegin(), Messages.cend(),
                                  [&selected](const QJsonObject &entry) {
                                    return entry["id"] == selected;
                                  });
  if (found == Messages.cend())
    return;
  const auto index = found - Messages.cbegin();
  const bool answer = field(row, "role") == "assistant";
  const auto replyIndex = answer ? index : replyAfter(index);
  if (replyIndex <= 0)
    return;
  const auto &reply = Messages.at(replyIndex);
  const auto questionId = reply["replyQuestionId"].toString();
  if (questionId.isEmpty())
    return;
  auto first = replyIndex - 1;
  while (first > 0 && Messages.at(first)["inputKind"] == "steer")
    --first;
  if (index < first || Messages.at(first)["id"] != questionId)
    return;

  // Editing the question removes all updates. Editing an update retains
  // earlier inputs. From the answer, edit the last accepted input.
  ReplyInputs inputs{{Messages.at(first).toVariantMap()}};
  for (auto i = first + 1; i < replyIndex; ++i) {
    const auto input = Messages.at(i).toVariantMap();
    if (!input.value("canResend").toBool() || input.value("inherited").toBool())
      continue;
    if (i > index) {
      inputs.HasLaterUpdates = true;
      break;
    }
    inputs.Kept.append(input);
  }
  if (!answer && field(inputs.Kept.constLast().toMap(), "id") != selected)
    return;

  if (answer) {
    const int current = reply.value("replyVersion").toInt();
    const int total = reply.value("replyVersionCount").toInt();
    const auto version = [this, selected, first, total](const QString &label,
                                                        int number) {
      choose(label + "  ·  " + QString::number(number) + "/" +
                 QString::number(total),
             [this, key = chatKey(), selected, first, number] {
               if (chatKey() != key ||
                   !Client.selectReplyVersion(selected, number - 1, isSide())) {
                 Feedback = guiText("Main", "Operation not completed");
                 return;
               }
               // Versions can have different numbers of updates. Resolve the
               // new reply from the start of this turn before binding F4.
               refreshMessages();
               jumpTo(Messages.value(replyAfter(first)).toVariantMap());
             });
    };
    if (current > 1)
      version(guiText("ChatTranscript", "Previous answer"), current - 1);
    if (current > 0 && current < total)
      version(guiText("ChatTranscript", "Next answer"), current + 1);
    choose(guiText("ChatTranscript", "Regenerate answer"),
           [this, row, inputs] { reviewReply(row, inputs); });
  }
  choose(guiText("ChatTranscript", "Edit and resend"), [this, row, inputs] {
    editQuestion(row, inputs, field(inputs.Kept.constLast().toMap(), "text"));
  });
}

void WorkspaceScreen::editQuestion(QVariantMap origin, ReplyInputs inputs,
                                   QString text) {
  edit(guiText("ChatTranscript", "Edit and resend"), std::move(text),
       [this, origin, inputs](const QString &replacement) {
         if (replacement.trimmed().isEmpty()) {
           Feedback =
               guiText("ChatTranscript", "Could not resend this question.");
           return false;
         }
         reviewReply(origin, inputs, replacement);
         return false;
       });
  Back = [this, origin] { messageActions(origin); };
}

void WorkspaceScreen::reviewReply(QVariantMap origin, ReplyInputs inputs,
                                  std::optional<QString> replacement) {
  const auto title = replacement
                         ? guiText("ChatTranscript", "Edit and resend")
                         : guiText("ChatTranscript", "Regenerate answer");
  QStringList summary{
      TerminalText::tr("Send again with the original context? Your draft stays "
                       "here. Switch back "
                       "to the previous answer to see its follow-ups.")};
  if (inputs.HasLaterUpdates)
    summary << TerminalText::tr("Later updates stay with the previous answer.");
  for (qsizetype i = 0; i < inputs.Kept.size(); ++i) {
    auto preview = inputs.Kept.at(i).toMap();
    if (replacement && i + 1 == inputs.Kept.size())
      preview["text"] = *replacement;
    if (i)
      summary << "\n" + guiText("ChatTranscript", "Added to the current task");
    for (const auto &item : preview.value("context").toList()) {
      const auto name = field(item.toMap(), "title");
      if (!name.isEmpty())
        summary << "↳ " + name;
    }
    summary << "\n" + inputSummary(preview);
  }
  auto back = [this, origin, inputs, replacement] {
    if (replacement)
      editQuestion(origin, inputs, *replacement);
    else
      messageActions(origin);
  };
  confirm(
      title, summary.join('\n'),
      [this, key = chatKey(),
       target = field(inputs.Kept.constLast().toMap(), "id"),
       answerId = field(origin, "id"), replacement, back] {
        if (key != chatKey()) {
          chat();
          Feedback = guiText("Main", "Operation not completed");
          return;
        }
        const bool started =
            replacement ? Client.editAndResend(target, *replacement, isSide())
                        : Client.regenerateAnswer(answerId, isSide());
        if (!started) {
          back();
          Feedback =
              guiText("ChatTranscript", "Could not resend this question.");
          return;
        }
        Located.reset();
        Follow = true;
        refreshMessages();
        chat();
      },
      back);
}

void WorkspaceScreen::editMessage(QVariantMap row) {
  const auto id = field(row, "id");
  edit(guiText("ChatTranscript", "Edit message"), field(row, "text"),
       [this, id](const QString &text) {
         if (!Client.editMessage(id, text, isSide())) {
           Feedback = guiText("ChatTranscript", "Could not save this edit.");
           return false;
         }
         refreshMessages();
         return true;
       });
}

void WorkspaceScreen::branch(QVariantMap row, QString mode) {
  const auto id = field(row, "id");
  const bool fromSide = isSide(), fork = mode == "fork",
             rewind = mode == "rewind";
  const auto preview = fork ? Client.previewThread(id, fromSide)
                            : Client.previewBranch(id, fromSide);
  if (preview.isEmpty() || (rewind && !preview.value("canRewind").toBool())) {
    Feedback = guiText("Main", "Operation not completed");
    return;
  }
  const auto summary =
      rewind ? guiText("ChatTranscript",
                       "Earlier messages: %1 · Later messages: %2")
                   .arg(preview.value("kept").toInt() - 1)
                   .arg(field(preview, "later"))
      : fork ? guiText("ChatTranscript",
                       "Completed turns: %1 · Messages not copied: %2")
                   .arg(field(preview, "turns"), field(preview, "omitted"))
             : guiText("ChatTranscript", "Original messages: %1 · Summarized: "
                                         "%2 · Omitted: %3 (%4 later)")
                   .arg(field(preview, "kept"), field(preview, "summarized"),
                        field(preview, "omitted"), field(preview, "later"));
  const auto note =
      rewind ? guiText("ChatTranscript",
                       "Only earlier public text is copied. This question "
                       "becomes an unsent draft in a new chat. The original "
                       "chat and project files stay unchanged.")
      : fork ? guiText("ChatTranscript",
                       "Copy completed exchanges into an independent chat. No "
                       "jobs or approvals are copied. Nothing is sent.")
             : guiText("ChatTranscript",
                       "Only public text through this message is copied. No "
                       "model request is sent and no actions are undone.");
  confirm(id.isEmpty()
              ? guiText("ChatTranscript", "Branch before last compaction")
              : branchTitle(mode),
          field(preview, "excerpt") + "\n\n" + summary + "\n\n" + note,
          [this, fromSide, rewind, fork, id,
           revision = field(preview, "revision")] {
            const bool done =
                rewind ? Client.rewindSession(id, fromSide, revision)
                : fork ? Client.forkThread(id, fromSide, revision)
                       : Client.branchFromMessage(id, fromSide, revision);
            if (done)
              switchChat(rewind ? fromSide : !fork);
            else {
              chat();
              Feedback = guiText("Main", "Operation not completed");
            }
          });
}

void WorkspaceScreen::outline(QVariantMap row) {
  picker(guiText("ChatTranscript", "Reply outline"));
  const auto text = plain(field(row, "text"), true);
  choose(guiText("ChatTranscript", "Start of reply"),
         [this, row] { jumpTo(row); });
  qsizetype offset = 0;
  MarkdownBlocks blocks;
  for (const auto &line : text.split('\n')) {
    const auto trimmed = line.trimmed();
    const auto kind = blocks.consume(line);
    const bool add = kind == LineKind::Heading ||
                     (kind == LineKind::Fence && blocks.inCode());
    if (add) {
      choose(trimmed,
             [this, row, offset, n = line.size()] { jumpTo(row, offset, n); });
    }
    offset += line.size() + 1;
  }
  choose(guiText("ChatTranscript", "End of reply"),
         [this, row, n = text.size()] { jumpTo(row, n); });
  Back = [this, row] { messageActions(row); };
}

void WorkspaceScreen::quoteSelection(QVariantMap row) {
  const auto body = field(row, "text");
  const auto title = guiText("ChatTranscript", "Conversation selection");
  edit(title, body, [this, row, body](const QString &quote) {
    if (quote.trimmed().isEmpty() || !body.contains(quote)) {
      Feedback = guiText("Main", "Operation not completed");
      return false;
    }
    quoteMatches(row, quote);
    return false;
  });
  Back = [this, row] { messageActions(row); };
}

void WorkspaceScreen::quoteMatches(QVariantMap row, QString quote,
                                   qsizetype from) {
  const auto body = field(row, "text");
  const auto title = guiText("ChatTranscript", "Conversation selection");
  auto review = [this, row, title, quote, from](qsizetype start,
                                                bool multiple) {
    confirm(
        guiText("SelectionActions", "Quote"), quote,
        [this, row, quote, start, title] {
          attachQuote(row, title, quote, start);
        },
        [this, row, quote, from, multiple] {
          if (multiple)
            quoteMatches(row, quote, from);
          else
            messageActions(row);
        });
  };
  auto hit = body.indexOf(quote, from);
  if (!from && body.indexOf(quote, hit + 1) < 0) {
    review(hit, false);
    return;
  }
  // Page very common selections without allocating one action per character.
  picker(title);
  Back = [this, row] { messageActions(row); };
  qsizetype scanned = 0, line = 1;
  while (hit >= 0 && Choices.size() < 50) {
    line += QStringView(body).sliced(scanned, hit - scanned).count('\n');
    scanned = hit;
    const auto begin = std::max<qsizetype>(0, hit - 25);
    const auto excerpt = body.mid(begin, hit - begin + 55).simplified();
    const auto column = hit - QStringView(body).first(hit).lastIndexOf('\n');
    choose(guiText("EditorWorkspace", "Line %1").arg(line) + ":" +
               QString::number(column) + "   " + excerpt,
           [review, hit] { review(hit, true); });
    hit = body.indexOf(quote, hit + 1);
  }
  if (hit >= 0)
    choose("›  " + guiText("ChatFindBar", "Next match"),
           [this, row, quote, hit] { quoteMatches(row, quote, hit); });
  if (from)
    choose("↑  " + guiText("ChatTranscript", "Start of reply"),
           [this, row, quote] { quoteMatches(row, quote); });
}

void WorkspaceScreen::showMessageText(const QVariantMap &row,
                                      const QString &title, const QString &text,
                                      const QString &language,
                                      qsizetype offset) {
  reader(title, text);
  ReaderLanguage = language;
  Back = [this, row] { messageActions(row); };
  if (!text.isEmpty()) {
    Passage =
        PassageSource{guiText("ChatTranscript", "Conversation selection"),
                      [this, row, title, text, language, offset] {
                        showMessageText(row, title, text, language, offset);
                      },
                      row, offset};
  }
}

void WorkspaceScreen::askInSideChat(const QString &text, Action back) {
  confirm(
      guiText("SelectionActions", "Ask in side chat"), text,
      [this, text] {
        const auto old =
            Client.sideChat() ? Client.sideChat()->id() : QString{};
        Client.createSideChatFromSelection(text);
        if (Client.sideChat() && Client.sideChat()->id() != old)
          switchChat(true);
        else
          chat();
      },
      std::move(back));
}

void WorkspaceScreen::copyText(const QString &value, Action back) {
  // OSC 52 can only write. Never issue a clipboard query. Encode even
  // control characters in the selected text and require an explicit action.
  confirm(
      guiText("ChatTranscript", "Copy") + "  ·  OSC 52", value,
      [this, value, back] {
        const auto data =
            QByteArray("\x1b]52;c;") + value.toUtf8().toBase64() + '\a';
        std::fwrite(data.data(), 1, static_cast<size_t>(data.size()), stdout);
        std::fflush(stdout);
        if (!CheckingSubscription)
          chat();
        if (back)
          back();
        Feedback = guiText("ChatTranscript", "Copy") + "  ·  OSC 52";
      },
      back);
}

void WorkspaceScreen::copyReply(QString index) {
  int n = index.isEmpty() ? 1 : index.toInt();
  for (auto it = Messages.crbegin(); it != Messages.crend() && n > 0; ++it) {
    const auto &row = *it;
    if (row["role"] != "assistant" || row["status"] != "succeeded" || --n)
      continue;
    const auto text = row["text"].toString();
    picker(guiText("ReplyPicker", "Copy reply · %1 back")
               .arg(index.isEmpty() ? "1" : index));
    choose(guiText("ReplyPicker", "Full reply"),
           [this, text] { copyText(text); });
    int ordinal = 0;
    for (const auto &block : codeBlocks(text))
      choose(guiText("ReplyPicker", "Code") + " " + QString::number(++ordinal) +
                 "  " + block.Language + "  ·  " +
                 block.Text.simplified().left(80),
             [this, block] { copyText(block.Text); });
    return;
  }
  Feedback =
      guiText("ChatComposer", "No matching completed reply in this chat.");
}

} // namespace neverd::harness::terminal
