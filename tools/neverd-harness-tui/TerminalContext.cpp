//===- TerminalContext.cpp - Composer context and usage ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Inspect the next request, review selected excerpts, and account for a chat's
/// usage.

#include "TerminalScreen.h"
#include "client/Passage.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QLocale>
#include <algorithm>
#include <utility>

namespace neverd::harness::terminal {
namespace {
QString usageSummary(const QVariantMap &totals) {
  QStringList rows;
  if (totals.contains("input"))
    rows << guiText("ContextMeter", "Reported: %1 in / %2 out")
                .arg(field(totals, "input"), field(totals, "output"));
  if (totals.contains("requests"))
    rows
        << guiText("CostReport", "Requests: %1").arg(field(totals, "requests"));
  if (totals.contains("hit"))
    rows << guiText("CostReport", "Hit / miss / output: %1 / %2 / %3")
                .arg(field(totals, "hit"), field(totals, "miss"),
                     field(totals, "output"));
  if (totals.contains("lowerUSD"))
    rows << guiText("CostReport", "USD ≥ %1")
                .arg(QLocale().toString(totals.value("lowerUSD").toDouble(),
                                        'f', 8));
  else if (totals.contains("unknown"))
    rows << guiText("CostReport", "Cost unknown");
  if (totals.value("unknown").toInt() > 0)
    rows << guiText("CostReport", "Unknown cost: %1 of %2 requests")
                .arg(field(totals, "unknown"), field(totals, "requests"));
  return rows.join('\n');
}
QString sourceName(const QVariantMap &item) {
  const auto kind = field(item, "kind");
  const auto state =
      kind == "full" || kind == "request"
          ? guiText("ContextMeter", "Retained text")
      : kind == "excerpt" ? guiText("ContextMeter", "Partial request")
      : kind == "range"   ? guiText("ContextMeter", "In summary range")
      : kind == "unknown" ? guiText("ContextMeter", "Source unknown")
                          : guiText("ContextMeter", "Transcript only");
  return "#" + field(item, "number") + "  " +
         speakerLabel(field(item, "role")) + "  ·  " +
         (field(item, "protectedText").isEmpty()
              ? state
              : guiText("CompactSelection", "Protected")) +
         "  ·  " + field(item, "excerpt").simplified();
}
QString referenceSummary(const QVariantMap &row) {
  const auto kind = field(row, "kind");
  auto title = field(row, "title");
  QStringList lines;
  if (kind == "evidence") {
    // The text of an evidence reference can be an instruction to the model.
    // Identify the snapshot here. Its full reference remains available as JSON.
    QStringList location{field(row, "address")};
    const auto revision = field(row, "revision");
    if (!revision.isEmpty())
      location << TerminalText::tr("Revision %1").arg(revision);
    location.removeAll({});
    lines << TerminalText::tr("Evidence") + "  " + title
          << location.join("  ·  ") << "ID  " + field(row, "evidenceId");
  } else {
    if (kind == "selection") {
      const auto label =
          guiText("neverd::harness::HarnessController", "Selected text");
      if (title != label)
        title = label + "  " + title;
    }
    lines << title;
    if (const auto path = field(row, "path"); path != title)
      lines << path;
    lines << field(row, "text");
  }
  lines.removeAll({});
  return lines.join("\n");
}
QString messageText(const QList<QJsonObject> &messages, const QString &id) {
  for (const auto &row : messages) {
    if (row["id"] == id)
      return row["text"].toString();
  }
  return {};
}
} // namespace

void WorkspaceScreen::contextCommands() {
  command(
      "context", guiText("ContextPicker", "Add analysis context"),
      [this] { contextMenu(); }, "attach @");
  if (Client.activeProject().contains("imageRoot"))
    command(
        "image", guiText("AttachmentButton", "Add images…"),
        [this] { addImages(Argument, [this] { chat(); }, true); }, "images");
  command("preview", guiText("ContextMeter", "Next message context"),
          [this] { nextContext(); });
  command("compact", guiText("ChatComposer", "Compact conversation"),
          [this] { compact(); });
  command("transfer", guiText("ContextMeter", "Quote in a new chat"),
          [this] { publicDraft(Client.previewPublicDraft(isSide())); });
  command(
      "usage", guiText("ContextMeter", "Session costs and alerts"),
      [this] { costReport(); }, "cost tokens");
  command(
      "execution", guiText("ExecutionView", "Execution"),
      [this] {
        const auto run = usage().value("run").toMap();
        if (!field(run, "id").isEmpty())
          execution(field(run, "id"));
        else
          messagePicker();
      },
      "tools");
}

void WorkspaceScreen::contextMenu() {
  picker(guiText("ContextPicker", "Add analysis context"));
  choose(guiText("ContextPicker", "Add object or function reference"),
         [this] { attachObject(); });
  choose(guiText("Main", "Project files"), [this] { files(); });
  choose(TerminalText::tr("Evidence"), [this] { evidence(); });
  if (!field(Client.evidence(), "id").isEmpty())
    choose(guiText("ContextPicker", "Attach the evidence being viewed"),
           [this, id = field(Client.evidence(), "id")] {
             Client.attachEvidence(id, isSide());
             chat();
           });
  if (!Client.previewPath().isEmpty())
    choose(guiText("ContextPicker", "Attach the current file: %1")
               .arg(Client.previewTitle()),
           [this] {
             Client.attachPreview(isSide());
             chat();
           });
  choose(guiText("neverd::harness::HarnessController", "Selected text"),
         [this] { attachText(); });
  choose(guiText("ChatTranscript", "Conversation selection"),
         [this] { messagePicker(); });
  if (Client.activeProject().contains("imageRoot"))
    choose(guiText("AttachmentButton", "Add images…"),
           [this] { addImages({}, [this] { contextMenu(); }); });
  choose(guiText("ContextMeter", "Next message context"),
         [this] { nextContext(); });
  for (const auto &item : attachments()) {
    const auto row = item.toMap();
    const auto title = field(row, "title");
    choose("✓  " + title,
           [this, row] { reference(row, true, [this] { contextMenu(); }); });
  }
}

void WorkspaceScreen::draftAttachments(Action back,
                                       const QVariantMap &selected) {
  const auto items = attachments();
  if (items.isEmpty()) {
    back();
    return;
  }
  const auto title = TerminalText::tr("Draft attachments");
  // Keep notes searchable as one document. Several evidence records, like
  // images, need individual rows so the user can choose a specific snapshot.
  const auto records =
      std::count_if(items.cbegin(), items.cend(), [](const auto &value) {
        return field(value.toMap(), "kind") == "evidence";
      });
  if (!imageCount(items) && records <= 1) {
    referenceDetails(title, items, true, std::move(back));
    return;
  }
  picker(title);
  Back = back;
  for (const auto &item : items) {
    const auto row = item.toMap();
    const auto kind = field(row, "kind");
    auto name = field(row, "title");
    if (name.isEmpty())
      name = field(row, "evidenceId");
    if (name.isEmpty())
      name = kind;
    if (kind == "image")
      name = guiText("ImageStrip", "View image") + "  ·  " + name + "  ·  " +
             field(row, "width") + "×" + field(row, "height");
    if (row == selected)
      Selected = static_cast<int>(Choices.size());
    auto restore = [this, row, back] { draftAttachments(back, row); };
    if (kind == "evidence") {
      const auto id = field(row, "evidenceId");
      choose(id + "  ·  " + field(row, "title"),
             [this, id, restore] { readEvidence(id, 0, restore); });
    } else {
      choose(name, [this, row, restore] { reference(row, true, restore); });
    }
  }
}

void WorkspaceScreen::referenceDetails(QString title, QVariantList items,
                                       bool draft, Action back) {
  QStringList entries;
  QString evidence;
  for (const auto &item : items) {
    const auto row = item.toMap();
    entries << referenceSummary(row);
    if (field(row, "kind") == "evidence")
      evidence = field(row, "evidenceId");
  }
  // The caller has already split multiple records into a picker. Enter opens
  // the original evidence. R inspects only the saved attachment metadata.
  // Long excerpts wrap differently if the terminal changes size while
  // reading the record. Keep the source offset of the first visible line.
  auto bookmark = [this, title, items, draft, back] {
    auto first = ReaderAnchor.value_or(0);
    if (ReaderWidth && static_cast<size_t>(ReaderTop) < ReaderLines.size())
      first = ReaderLines[ReaderTop].SourceOffset;
    return [this, title, items, draft, back, first] {
      referenceDetails(title, items, draft, back);
      ReaderAnchor = first;
    };
  };
  const auto body = entries.join("\n\n");
  if (draft && !evidence.isEmpty())
    details(
        title, body, TerminalText::tr("Evidence"),
        [this, evidence, bookmark] { readEvidence(evidence, 0, bookmark()); });
  else
    reader(title, body);
  Back = std::move(back);
  ReaderKeys.push_back(
      {Event::r, "R JSON", [this, title, items, bookmark] {
         auto restore = bookmark();
         const auto raw = QJsonDocument::fromVariant(
             items.size() == 1 ? items.front() : QVariant(items));
         reader(title + "  ·  JSON", QString::fromUtf8(raw.toJson()));
         Back = std::move(restore);
         ReaderKeys.push_back(
             {Event::r, "R " + guiText("ExecutionView", "Details"), Back});
       }});
}

void WorkspaceScreen::attachQuote(const QVariantMap &message,
                                  const QString &title, const QString &text,
                                  qsizetype start) {
  const auto id = field(message, "id");
  if (Client.supportsPassageThreads()) {
    const auto anchor =
        passage::select(id, message.value("replyVersion", 1).toInt(),
                        field(message, "text"), start, text);
    if (anchor.isEmpty()) {
      Feedback = guiText("Main", "Operation not completed");
      return;
    }
    Client.attachAnchoredPassage(anchor, title, isSide());
  } else {
    Client.attachPassage(text, title, isSide(), id, static_cast<int>(start));
  }
  chat();
}

void WorkspaceScreen::locateQuote(QVariantMap anchor, const QString &title,
                                  Action back) {
  const auto id = field(anchor, "messageId");
  for (const auto &message : std::as_const(Messages)) {
    if (id.isEmpty() || message["id"] != id)
      continue;
    if (anchor.contains("version") &&
        anchor.value("version").toInt() != message["replyVersion"].toInt(1))
      break;
    const auto source = message["text"].toString();
    // The GUI selects rendered text. A saved offset alone cannot distinguish
    // identical excerpts after the Markdown or a reply version has changed.
    const auto range = passage::locate(source, anchor);
    if (range.isEmpty())
      break;
    const auto start = range.value("start").toLongLong();
    const auto end = range.value("end").toLongLong();
    jumpTo(message.toVariantMap(), plain(source.left(start), true).size(),
           plain(source.sliced(start, end - start), true).size());
    return;
  }
  reader(title,
         guiText("ContextChips", "The original passage has changed or is "
                                 "unavailable. Showing the saved quote.") +
             "\n\n" + field(anchor, "text"));
  Back = std::move(back);
}

void WorkspaceScreen::reference(QVariantMap row, bool draft, Action back) {
  if (field(row, "kind") == "image") {
    viewImage(row, draft, std::move(back));
    return;
  }
  const auto title = field(row, "title");
  const auto text = field(row, "text");
  const auto evidence = field(row, "evidenceId");
  const auto path = field(row, "path");
  auto anchor = row.value("passage").toMap();
  auto reopen = [this, row, draft, back] { reference(row, draft, back); };
  picker(title);
  Back = std::move(back);
  choose(guiText("ExecutionView", "Details"),
         [this, title, row, draft, reopen] {
           referenceDetails(title, {row}, draft, reopen);
         });
  if (!evidence.isEmpty())
    choose(TerminalText::tr("Evidence"), [this, evidence, draft, reopen] {
      readEvidence(evidence, 0, draft ? Action(reopen) : Action{});
    });
  if (field(row, "kind") == "file" && !path.isEmpty())
    choose(guiText("EditorWorkspace", "Open file"),
           [this, path] { openLocation(path, false); });
  if (!anchor.empty() && !text.isEmpty()) {
    anchor.insert("text", text);
    choose(TerminalText::tr("Go to source"), [this, anchor, title, reopen] {
      locateQuote(anchor, title, reopen);
    });
  }
  if (!text.isEmpty())
    choose(guiText("ChatTranscript", "Copy"), [this, text] { copyText(text); });
  if (draft)
    choose(guiText("ContextChips", "Remove reference"), [this, row] {
      const auto index = attachments().indexOf(row);
      if (index >= 0)
        Client.removeContext(static_cast<int>(index), isSide());
      contextMenu();
    });
  else if (!evidence.isEmpty() || field(row, "kind") == "selection")
    choose(guiText("EvidenceView", "Attach as reference"),
           [this, title, text, evidence, anchor, reopen] {
             confirm(
                 title, evidence.isEmpty() ? text : evidence,
                 [this, title, text, evidence, anchor] {
                   const auto id = field(anchor, "messageId");
                   const int start = anchor.value("start", -1).toInt();
                   if (!evidence.isEmpty())
                     Client.attachEvidence(evidence, isSide());
                   else if (anchor.contains("version") &&
                            Client.supportsPassageThreads())
                     Client.attachAnchoredPassage(anchor, title, isSide());
                   else if (!id.isEmpty() && start >= 0)
                     Client.attachPassage(text, title, isSide(), id, start);
                   else
                     Client.attachSelection(text, title, isSide());
                   chat();
                 },
                 reopen);
           });
}

void WorkspaceScreen::attachText() {
  const auto title =
      guiText("neverd::harness::HarnessController", "Selected text");
  edit(title, {}, [this, title](const QString &text) {
    if (text.trimmed().isEmpty())
      return false;
    confirm(guiText("SelectionActions", "Quote"), text, [this, text, title] {
      Client.attachSelection(text, title, isSide());
      chat();
    });
    return false;
  });
  Back = [this] { contextMenu(); };
}

void WorkspaceScreen::attachObject() {
  picker(guiText("ContextPicker", "Add object or function reference"));
  Back = [this] { contextMenu(); };
  for (const auto &item : Client.activeProject().value("objects").toList()) {
    const auto row = item.toMap();
    choose(field(row, "name") + "  ·  " + field(row, "path"), [this, row] {
      ask(guiText(
              "ContextPicker",
              "Function name or address (leave empty for the whole object)"),
          {}, [this, id = field(row, "id")](const QString &query) {
            Client.attachObjectReference(id, query, isSide());
            return true;
          });
      Back = [this] { attachObject(); };
    });
  }
  if (Choices.empty())
    Feedback = guiText("ProjectSidebar", "No analysis objects yet");
}

void WorkspaceScreen::nextContext(bool selectAttachments) {
  const auto snapshot = Client.previewNextContext(isSide());
  const auto context = usage();
  auto summary = guiText("ContextMeter", "Measured after the first request");
  if (context.contains("tokens") && context.value("trigger").toLongLong() > 0) {
    const auto format =
        context.value("estimated").toBool()
            ? guiText("ContextMeter", "%1 / %2 tokens · Estimated")
            : guiText("ContextMeter", "%1 / %2 tokens");
    summary = format.arg(field(context, "tokens"), field(context, "trigger"));
  }
  picker(guiText("ContextMeter", "Next message context") + "  ·  " + summary);
  choose(guiText("ContextMeter",
                 "Context timeline · Sending does not prove recall."),
         [this, snapshot] { previewReport(snapshot); });
  if (const auto count = attachments().size()) {
    if (selectAttachments)
      Selected = static_cast<int>(Choices.size());
    choose(TerminalText::tr("Draft attachments") + "  ·  " +
               QString::number(count),
           [this] { draftAttachments([this] { nextContext(true); }); });
  }
  choose(guiText("ChatComposer", "Compact conversation"),
         [this] { compact(); });
  if (context.value("textOnlyHistory").toBool())
    choose(guiText("ContextMeter", "Quote in a new chat"),
           [this] { publicDraft(Client.previewPublicDraft(isSide())); });
  for (const auto &value : snapshot.value("sources").toList()) {
    const auto source = value.toMap();
    choose(sourceName(source),
           [this, snapshot, source] { reviewProtection(snapshot, source); });
  }
}

void WorkspaceScreen::previewReport(QVariantMap snapshot) {
  const auto data = usage();
  QStringList rows;
  if (data.contains("tokens"))
    rows << guiText("ContextMeter",
                    "Context: %1 tokens, %2 left before compaction")
                .arg(field(data, "tokens"),
                     field(data, "remainingToCompaction"));
  else
    rows << guiText("ContextMeter", "Context · Not measured yet");
  const auto projection = snapshot.value("projection").toMap();
  if (projection.contains("tokens"))
    rows << guiText("ContextMeter", "Next input estimate: %1 tokens")
                .arg(field(projection, "tokens"));
  if (data.value("imageTokenEstimate").toLongLong() > 0)
    rows << guiText("ContextMeter", "Images · About %1 tokens")
                .arg(field(data, "imageTokenEstimate"));
  if (data.contains("compactions"))
    rows << guiText("ContextMeter", "Compactions: %1")
                .arg(field(data, "compactions"));
  if (!snapshot.isEmpty()) {
    if (!snapshot.value("summary").toBool())
      rows << guiText("ContextMeter", "No summary");
    else
      rows << guiText("ContextMeter", "Summary through message %1")
                  .arg(field(snapshot, "through"));
    const auto resume = snapshot.value("resume").toMap();
    rows << guiText("ContextMeter", "Verified outputs: %1 · Review originals: "
                                    "%2 · Removable pins: %3")
                .arg(field(resume, "verified"), field(resume, "needsOriginal"),
                     field(resume, "protectedCount"));
  }
  rows << usageSummary(data.value("sessionTotals").toMap()) << "";
  for (const auto &item : snapshot.value("entries").toList()) {
    const auto row = item.toMap();
    const auto kind = field(row, "kind");
    const auto label =
        kind == "request" ? guiText("ContextMeter", "Earlier request")
        : kind == "edit"  ? guiText("ContextMeter", "Active edit")
                          : guiText("ContextMeter", "Transcript only");
    rows << "#" + field(row, "number") + "  ·  " + label + "\n" +
                field(row, "excerpt");
  }
  details(guiText("ContextMeter", "Next message context"), rows.join("\n"),
          guiText("ExecutionView", "Details"), [this, snapshot] {
            reader(guiText("ContextMeter",
                           "Context timeline · Sending does not prove recall."),
                   QString::fromUtf8(
                       QJsonDocument::fromVariant(snapshot).toJson()));
            Back = [this] { nextContext(); };
          });
  Back = [this] { nextContext(); };
}

void WorkspaceScreen::reviewProtection(QVariantMap snapshot,
                                       QVariantMap source) {
  const auto id = field(source, "id");
  const auto original = messageText(Messages, id);
  const auto existing = field(source, "protectedText");
  const auto title = sourceName(source);
  picker(title);
  Back = [this] { nextContext(); };
  choose(
      guiText("ContextMeter", "Saved text"), [this, original, source, title] {
        reader(title, original.isEmpty() ? field(source, "excerpt") : original);
        Back = [this] { nextContext(); };
      });
  if (!original.isEmpty()) {
    choose(guiText("ContextMeter", "Show message"),
           [this, source] { jumpTo(source); });
    choose(guiText("ContextMeter", "Quote in draft"), [this, original] {
      confirm(guiText("ContextMeter", "Quote in draft"), original,
              [this, original] { insertPrompt(original); });
    });
  }
  if (source.value("branchable").toBool())
    choose(guiText("ContextMeter", "Preview branch"),
           [this, source] { branch(source, "branch"); });
  if (!existing.isEmpty() ||
      (!original.isEmpty() && !field(source, "pinKey").isEmpty())) {
    const auto label =
        existing.isEmpty()
            ? guiText("CompactSelection", "Protect message in this chat")
            : guiText("CompactSelection", "Remove protection");
    auto apply = [this, snapshot, id](const QString &text) {
      const QVariantMap change{{"session", snapshot.value("session")},
                               {"revision", snapshot.value("revision")},
                               {"id", id},
                               {"text", text}};
      const bool ok = Client.setContextProtection(isSide(), change);
      nextContext();
      if (!ok)
        Feedback = guiText("Main", "Operation not completed");
    };
    choose(label, [this, label, apply, existing, original] {
      confirm(label, existing.isEmpty() ? original : existing,
              [apply, existing, original] {
                apply(existing.isEmpty() ? original : QString{});
              });
    });
    if (existing.isEmpty())
      choose(
          guiText("CompactSelection", "Protect selection in this chat"),
          [this, original, apply] {
            edit(guiText("CompactSelection", "Protect selection in this chat"),
                 original, [this, original, apply](const QString &text) {
                   if (text.trimmed().isEmpty() || !original.contains(text)) {
                     Feedback = guiText("Main", "Operation not completed");
                     return false;
                   }
                   apply(text);
                   return false;
                 });
          });
  }
}

void WorkspaceScreen::compact() {
  const auto current = usage();
  const auto run = field(current.value("run").toMap(), "id"),
             intent = field(current, "compactionIntent");
  const auto title = guiText("ChatComposer", "Compact conversation");
  if (intent == "waiting") {
    confirm(guiText("ChatComposer", "Cancel request"), title, [this, run] {
      Client.manageCompaction(isSide(), run, "cancel");
      chat();
    });
    return;
  }
  if (running() && intent.isEmpty()) {
    if (Client.manageCompaction(isSide(), run, "defer")) {
      chat();
      Feedback =
          guiText("ChatComposer",
                  "We’ll ask after this reply. Use /compact again to cancel. "
                  "Switching chats or closing the app clears the request.");
    }
    return;
  }
  const auto snapshot = Client.previewNextContext(isSide());
  compactionSources(snapshot,
                    {{"revision", snapshot.value("revision")},
                     {"session", snapshot.value("session")},
                     {"confirm", intent == "confirm" ? run : QString{}},
                     {"focus", QString{}},
                     {"pins", QVariantMap{}}});
}

void WorkspaceScreen::compactionSources(QVariantMap snapshot,
                                        QVariantMap changes) {
  const auto title = guiText("ChatComposer", "Compact conversation");
  const auto note = guiText(
      "ChatComposer", "Summarize earlier messages with the model? This uses "
                      "tokens. The original conversation stays intact.");
  const auto run = field(changes, "confirm");
  const auto pins = changes.value("pins").toMap();
  const auto focus = field(changes, "focus");
  picker(title + "  ·  " + guiText("CompactSelection", "Keep message") + "  " +
         QString::number(pins.size()));
  choose(title, [this, title, note, run, changes, focus, pins] {
    confirm(
        title, note + "\n\n" + focus,
        [this, changes, run, focus, pins] {
          const bool ok =
              (!pins.isEmpty() || !focus.isEmpty())
                  ? Client.compactSelected(isSide(), changes)
              : run.isEmpty()
                  ? Client.compactSession(isSide())
                  : Client.manageCompaction(isSide(), run, "confirm");
          chat();
          if (!ok)
            Feedback = guiText("Main", "Operation not completed");
        },
        [this] { compact(); });
  });
  if (!run.isEmpty())
    choose(guiText("ChatComposer", "Cancel request"), [this, run] {
      Client.manageCompaction(isSide(), run, "cancel");
      chat();
    });
  if (usage().value("canPrepare").toBool()) {
    const auto id = field(usage().value("run").toMap(), "id");
    const auto label =
        guiText("ChatComposer", "Prepare in background (experimental)");
    choose(label, [this, label, note, id] {
      confirm(label, note, [this, id] {
        Client.manageCompaction(isSide(), id, "prepare");
        chat();
      });
    });
  }
  if (!field(usage(), "beforeTurnId").isEmpty())
    choose(guiText("ChatTranscript", "Branch before last compaction"),
           [this] { branch({}, "branch"); });
  choose(guiText("CompactSelection", "Summary focus (optional)") + "  " + focus,
         [this, snapshot, changes, focus] {
           edit(guiText("CompactSelection", "Summary focus (optional)"), focus,
                [this, snapshot, changes](const QString &text) mutable {
                  if (text.trimmed().size() >
                      snapshot.value("focusLimit").toInt()) {
                    Feedback = guiText("Main", "Operation not completed");
                    return false;
                  }
                  changes["focus"] = text.trimmed();
                  compactionSources(snapshot, changes);
                  return false;
                });
           Back = [this, snapshot, changes] {
             compactionSources(snapshot, changes);
           };
         });
  for (const auto &value : snapshot.value("sources").toList()) {
    const auto row = value.toMap();
    const auto key = field(row, "pinKey");
    if (key.isEmpty())
      continue;
    const auto original = messageText(Messages, field(row, "id"));
    if (original.isEmpty())
      continue;
    choose((pins.contains(key) ? "[✓] " : "[ ] ") + sourceName(row),
           [this, key, snapshot, changes, original]() mutable {
             auto selected = changes.value("pins").toMap();
             if (selected.contains(key))
               selected.remove(key);
             else
               selected[key] = original;
             changes["pins"] = selected;
             const int index = Selected;
             compactionSources(snapshot, changes);
             Selected = index;
           });
  }
}

void WorkspaceScreen::publicDraft(QVariantMap preview, QStringList ids,
                                  int selected) {
  const auto choices = preview.value("choices").toList();
  const auto title = guiText("ContextMeter", "Quote in a new chat");
  picker(title + "  ·  " + QString::number(ids.size()));
  Back = [this] { nextContext(); };
  if (choices.empty()) {
    Feedback =
        guiText("ContextMeter",
                "No draft created. Reopen the preview when the chat is idle.");
    return;
  }
  QStringList quotes;
  for (const auto &value : choices) {
    const auto row = value.toMap();
    const auto id = field(row, "id");
    const bool checked = ids.contains(id);
    if (checked)
      quotes << field(row, "quote");
    choose((checked ? "[✓] " : "[ ] ") + speakerLabel(field(row, "role")) +
               "  " + field(row, "quote").simplified(),
           [this, id, ids, preview, checked]() mutable {
             if (checked)
               ids.removeAll(id);
             else
               ids.append(id);
             publicDraft(preview, ids, Selected);
           });
  }
  if (!ids.empty())
    choose(guiText("ContextMeter", "Create draft"), [this, preview, ids,
                                                     quotes] {
      const bool target = isSide();
      confirm(
          guiText("ContextMeter", "Draft preview · %1 messages omitted")
              .arg(preview.value("total").toInt() - ids.size()),
          quotes.join("\n\n"),
          [this, preview, ids, target] {
            if (Client.createPublicDraft(
                    target,
                    {{"revision", preview.value("revision")}, {"ids", ids}}))
              switchChat(target);
            else {
              chat();
              Feedback =
                  guiText("ContextMeter", "No draft created. Reopen the "
                                          "preview when the chat is idle.");
            }
          },
          [this, preview, ids] { publicDraft(preview, ids); });
    });
  Selected = std::clamp(selected, 0, static_cast<int>(Choices.size()) - 1);
}

void WorkspaceScreen::costReport(QVariantMap tariff) {
  const auto report = Client.usageReport(isSide(), tariff);
  if (report.value("invalidTariff").toBool()) {
    Feedback =
        guiText("CostReport", "Check the date, prices and alert threshold.");
    return;
  }
  const auto active = report.value("active").toMap();
  const auto totals = report.value("session").toMap();
  const auto title = guiText("ContextMeter", "Session costs and alerts");
  picker(title + "  ·  " + field(active, "model"));
  if (totals.isEmpty()) {
    Feedback = guiText("ContextMeter", "Session usage unavailable");
    return;
  }
  choose(guiText("CostReport", "Session total") + "  ·  " +
             guiText("ContextMeter", "Reported: %1 in / %2 out")
                 .arg(field(totals, "input"), field(totals, "output")),
         [this, title, report, totals, tariff] {
           QStringList lines{usageSummary(totals)};
           for (const auto &item : report.value("posts").toList()) {
             const auto post = item.toMap();
             lines << localStamp(field(post, "utc")) + "  ·  " +
                          field(post, "model") + "  ·  " +
                          field(post, "phase") + "\n" + usageSummary(post);
           }
           reader(title, lines.join("\n\n"));
           Back = [this, tariff] { costReport(tariff); };
         });
  const auto pricing =
      guiText("CostReport", "USD per million tokens · Blank = unknown");
  choose(pricing, [this, active, pricing, tariff] {
    QVariantMap data = tariff;
    data["route"] = active.value("route");
    if (!data.contains("from"))
      data["from"] =
          QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate);
    options({pricing,
             data,
             {{"from", guiText("CostReport", "From (UTC)")},
              {"hit", guiText("CostReport", "Hit")},
              {"miss", guiText("CostReport", "Miss")},
              {"output", guiText("CostReport", "Output")}},
             guiText("Main", "OK"),
             [this](const QVariantMap &data) { costReport(data); },
             [this, tariff] { costReport(tariff); }});
  });
  choose(
      guiText("CostReport",
              "Alert at reported tokens in this chat (this window only)") +
          "  ·  " + QString::number(Alerts.value(chatKey())),
      [this, tariff] {
        ask(guiText("CostReport",
                    "Alert at reported tokens in this chat (this window only)"),
            QString::number(Alerts.value(chatKey())),
            [this, tariff](const QString &text) {
              bool valid = false;
              const auto n = text.toLongLong(&valid);
              if (!valid || n < 0) {
                Feedback =
                    guiText("CostReport",
                            "Check the date, prices and alert threshold.");
                return false;
              }
              Alerts[chatKey()] = n;
              costReport(tariff);
              return false;
            });
      });
  for (const auto &item : report.value("turns").toList()) {
    const auto turn = item.toMap();
    const auto stamp = localStamp(field(turn, "utc"));
    const auto totalsLine =
        guiText("ContextMeter", "Reported: %1 in / %2 out")
            .arg(field(turn, "input"), field(turn, "output"));
    choose(stamp + "  ·  " + totalsLine, [this, turn, tariff] {
      reader(localStamp(field(turn, "utc")),
             usageSummary(turn) + "\n\n" + field(turn, "run"));
      Back = [this, tariff] { costReport(tariff); };
    });
    Choices.back().Summary = usageSummary(turn).section('\n', 1).simplified();
  }
}

void WorkspaceScreen::usageAlert() {
  const auto limit = Alerts.value(chatKey());
  if (limit <= 0)
    return;
  const auto totals = usage().value("sessionTotals").toMap();
  if (totals.value("input").toLongLong() +
          totals.value("output").toLongLong() >=
      limit) {
    Alerts.remove(chatKey());
    Feedback =
        guiText("ContextMeter", "Reported usage reached %1 tokens.").arg(limit);
  }
}
} // namespace neverd::harness::terminal
