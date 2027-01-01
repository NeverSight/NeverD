//===- TerminalMap.cpp - Navigate a conversation and its sources ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Build a searchable snapshot only when the reader opens the map.

#include "TerminalScreen.h"
#include "platform/Translation.h"

#include <QJsonArray>
#include <algorithm>

namespace neverd::harness::terminal {

void WorkspaceScreen::conversationMap(QString query) {
  picker(guiText("ChatTranscript", "Conversation map"));
  Filter = std::move(query);
  const auto plan = Client.researchPlan(isSide());
  const auto language = interfaceLanguage();
  if (!MapIndex || MapIndex->Language != language || MapIndex->Plan != plan) {
    MapIndex = ConversationIndex{};
    MapIndex->Language = language;
    MapIndex->Plan = plan;
    buildConversationMap();
  } else {
    Choices = std::move(MapIndex->Entries);
  }
  MapIndex->Showing = true;
  if (!Filter.isEmpty())
    return;
  if (!Located) {
    if (Follow)
      Selected = MapIndex->LastPrompt;
    return;
  }
  const auto row = Located->Message;
  if (row < 0 || row >= Messages.size() ||
      Messages.at(row)["id"] != Located->Id)
    return;
  // The transcript tracks byte offsets. Map entries use UTF-16 offsets.
  const auto bytes = plain(Messages.at(row)["text"].toString(), true).toUtf8();
  const auto focus =
      QString::fromUtf8(bytes.constData(), qMin(bytes.size(), Located->Begin))
          .size();
  for (const auto &position : MapIndex->Positions) {
    if (position.Message > row ||
        (position.Message == row && position.Offset > focus))
      break;
    Selected = position.Row;
  }
}

void WorkspaceScreen::buildConversationMap() {
  const auto steps = MapIndex->Plan.value("steps").toList();
  QHash<QString, QStringList> titles;
  for (const auto &step : steps) {
    const auto data = step.toMap();
    const auto ids = data.value("evidence_ids").toStringList();
    for (const auto &id : ids)
      titles[id].append(field(data, "title"));
  }

  const bool threads = !isSide() && Client.supportsPassageThreads();
  int number = 0;
  Choices.reserve(Messages.size());
  MapIndex->Positions.reserve(Messages.size());
  for (qsizetype i = 0; i < Messages.size(); ++i) {
    const auto &message = Messages.at(i);
    const auto id = message["id"].toString();
    if (id.isEmpty())
      continue;
    const bool prompt = message["role"] == "user";
    const bool update = message["inputKind"] == "steer";
    if (prompt && !update)
      ++number;
    const auto turn = number ? "#" + QString::number(number) + "  " : QString{};
    const auto references = message["context"].toArray();
    if (prompt) {
      MapIndex->LastPrompt = static_cast<int>(Choices.size());
      MapIndex->Positions.push_back({i, 0, MapIndex->LastPrompt});
      // Avoid expanding the entire message, including quote anchors and
      // tool metadata, just to get a text-only question.
      const bool images = std::any_of(
          references.cbegin(), references.cend(),
          [](const auto &ref) { return ref.toObject()["kind"] == "image"; });
      const auto title = (images ? inputSummary(message.toVariantMap())
                                 : message["text"].toString())
                             .simplified();
      choose(turn + (update ? "↳  " : "") + title,
             [this, id] { jumpTo({{"id", id}}); });
      Choices.back().FullTitle = title;
      if (update)
        Choices.back().Summary =
            guiText("ChatTranscript", "Added to the current task");
    }
    for (const auto &entry : references) {
      const auto ref = entry.toObject();
      if (ref["kind"] == "selection" && ref["passage"].isObject()) {
        auto anchor = ref["passage"].toObject().toVariantMap();
        const auto title = guiText("SelectionActions", "Quote");
        const auto text = ref["text"].toString();
        anchor.insert("text", text);
        choose(
            turn + title + "  ·  " + text.simplified(), [this, anchor, title] {
              locateQuote(anchor, title,
                          [this, query = Filter] { conversationMap(query); });
            });
      } else if (ref["kind"] == "evidence") {
        const auto key = ref["evidenceId"].toString();
        choose(turn + TerminalText::tr("Evidence") + "  ·  " +
                   ref["title"].toString(),
               [this, key] { readEvidence(key); });
        Choices.back().Aliases = key;
        Choices.back().Summary = key;
      }
    }
    if (message["role"] == "assistant" && message["status"] != "running")
      mapReply(i, turn, titles);
    if (threads && message.contains("followUpCount"))
      followUpEntry(message, turn);
  }

  for (const auto &step : steps) {
    const auto data = step.toMap();
    const auto title = field(data, "title");
    const auto ids = data.value("evidence_ids").toStringList();
    if (ids.isEmpty())
      choose(guiText("ResearchView", "Research steps") + "  ·  " + title,
             [this] { research(); });
    for (const auto &id : ids) {
      choose(guiText("ResearchView", "Evidence · %1").arg(title),
             [this, id] { readEvidence(id); });
      Choices.back().Summary = id;
      Choices.back().Aliases = id;
    }
  }
  const auto questions = MapIndex->Plan.value("questions").toStringList();
  for (const auto &question : questions)
    choose(guiText("ResearchView", "Open questions") + "  ·  " + question,
           [this] { research(); });
}

void WorkspaceScreen::mapReply(qsizetype row, const QString &turn,
                               const QHash<QString, QStringList> &steps) {
  const auto &message = Messages.at(row);
  const auto source = message["text"].toString();
  if (!source.contains('#') && !source.contains(u"nd-evidence://"))
    return;
  const auto text = plain(source, true);
  // Do not follow an old offset into an edited answer or another version.
  auto go = [this, message, row](qsizetype start, qsizetype length,
                                 const QString &record = {}) {
    const auto valid = [&] {
      const auto current = Messages.value(row);
      if (current["id"] == message["id"] &&
          current["text"] == message["text"] &&
          current["replyVersion"] == message["replyVersion"])
        return true;
      Feedback = guiText("Main", "Operation not completed");
      return false;
    };
    if (!valid())
      return;
    // Opening a record can deliver a new workspace snapshot.
    if (!record.isEmpty() && (!Client.openEvidence(record, 0) || !valid()))
      return;
    jumpToRow(row, start, length);
    if (!record.isEmpty())
      showEvidencePage();
  };
  MarkdownBlocks blocks;
  qsizetype offset = 0;
  for (const auto &line : QStringView(text).split('\n')) {
    const auto kind = blocks.consume(line);
    if (kind == LineKind::Heading) {
      MapIndex->Positions.push_back(
          {row, offset, static_cast<int>(Choices.size())});
      auto heading = line.trimmed();
      while (heading.startsWith(u'#'))
        heading = heading.sliced(1);
      choose(turn + "·  " + heading.trimmed().toString(),
             [go, offset, length = line.size()] { go(offset, length); });
      Choices.back().Aliases = line.trimmed().toString();
    }
    // Use exactly the numbered links that the transcript renders. A code
    // example, escaped bracket or unfinished citation is not a destination.
    if (line.contains(u"nd-evidence://")) {
      const auto raw = line.toString();
      const auto bytes = raw.toStdString();
      size_t previous = 0;
      qsizetype position = offset;
      QString context;
      for (const auto &range : proseRanges(raw, kind, true)) {
        if (range.Style != Face::Citation)
          continue;
        // Walk the line once. Neighbouring references can share a caption,
        // but each destination keeps its own UTF-16 position in the source.
        const auto segment =
            QString::fromUtf8(bytes.data() + previous, range.Begin - previous);
        position += segment.size();
        if (!segment.trimmed().isEmpty())
          context = segment.simplified();
        const auto link = citation(std::string_view(bytes).substr(
            range.Begin, range.End - range.Begin));
        const auto label =
            QString::fromLatin1(link.Label.data(), link.Label.size());
        const auto url =
            QString::fromLatin1(link.Target.data(), link.Target.size());
        const auto key = url.sliced(QStringLiteral("nd-evidence://").size());
        const auto names = steps.value(key);
        MapIndex->Positions.push_back(
            {row, position, static_cast<int>(Choices.size())});
        choose(turn + label + "  " + context,
               [go, position, n = label.size(), key] { go(position, n, key); });
        Choices.back().Summary =
            guiText("ResearchView", "Evidence · %1").arg(names.value(0, key));
        Choices.back().Aliases =
            Choices.back().Summary + " " + key + " " + names.join(' ');
        position += range.End - range.Begin; // Numbered citation is ASCII.
        previous = range.End;
      }
    }
    offset += line.size() + 1;
  }
}

} // namespace neverd::harness::terminal
