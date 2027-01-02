//===- TerminalEvidence.cpp - Saved evidence -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep saved byte ranges, display options and verified evidence IDs together.

#include "TerminalDocument.h"
#include "TerminalScreen.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <memory>
#include <utility>

namespace neverd::harness::terminal {
namespace {
// Only fold a first line that describes this exact, complete source
// snapshot. Keep unknown formats and errors visible as the stored page.
std::optional<QString> sourceListing(const QVariantMap &record,
                                     const QString &page) {
  const auto kind = field(record, "representation");
  if ((kind != "disasm" && kind != "c") || !field(record, "issue").isEmpty() ||
      record.value("offset").toLongLong() != 0 ||
      record.value("nextOffset", -1).toLongLong() >= 0)
    return {};
  const auto split = page.indexOf('\n');
  if (split <= 0 || split + 1 >= page.size())
    return {};
  const auto header =
      QJsonDocument::fromJson(page.left(split).toUtf8()).object();
  const auto revision = field(record, "revision");
  const auto address = field(record, "address");
  if (revision.isEmpty() || address.isEmpty() ||
      header.value("revision") !=
          QJsonValue::fromVariant(record.value("revision")) ||
      header.value("address").toString() != address ||
      (header.contains("representation") &&
       header.value("representation").toString() != kind) ||
      !header.value("complete").toBool() ||
      (header.contains("next_address") &&
       !header.value("next_address").isNull()))
    return {};
  static const QSet<QString> fields{
      "revision",     "address",       "representation", "complete",
      "next_address", "prelude_lines", "offset",         "total_lines"};
  for (auto it = header.begin(); it != header.end(); ++it)
    if (!fields.contains(it.key()))
      return {};
  return page.mid(split + 1);
}

StyledText renderSource(const QString &prefix, const QString &source,
                        const QString &language) {
  StyledText result;
  result.append(plain(prefix, true));
  const auto body = plain(source, true);
  size_t offset = static_cast<size_t>(result.Text.toUtf8().size());
  syntax::State state;
  for (const auto &line : body.split('\n')) {
    for (auto token : codeRanges(line, language, state)) {
      token.Begin += offset;
      token.End += offset;
      result.Colors.push_back(token);
    }
    offset += static_cast<size_t>(line.toUtf8().size()) + 1;
  }
  result.append(body);
  return result;
}

void appendMatch(StyledText &text, const QString &value,
                 const QString &filter) {
  const auto at =
      filter.isEmpty() ? -1 : value.indexOf(filter, 0, Qt::CaseInsensitive);
  if (at < 0) {
    text.append(value);
    return;
  }
  text.append(value.left(at));
  text.append(value.mid(at, filter.size()), "keyword", Face::Strong);
  text.append(value.mid(at + filter.size()));
}

StyledText renderDocumentList(const QString &prefix, const DocumentPage &page,
                              int width, std::vector<qsizetype> &anchors) {
  StyledText text;
  anchors.clear();
  text.append(plain(prefix, true));
  const auto &rows = page.Rows;
  if (rows.isEmpty())
    text.append(guiText("EvidenceView", "No results."), "comment");
  for (qsizetype i = 0; i < rows.size(); ++i) {
    if (i)
      text.append("\n");
    anchors.push_back(text.byteLength());
    const auto &row = rows[i];
    const auto id = QString::number(row.Id);
    if (page.Matches) {
      text.append(row.location(), "number", Face::Strong);
      if (page.Target.Language != "web") {
        text.append("  " + id + "  " + row.Name, "comment");
        text.append("\n");
      }
      text.append("  ");
      appendMatch(text, row.Excerpt, page.Filter);
      continue;
    }
    text.append(id, "number");
    text.append("  ");
    appendMatch(text, row.Name, page.Filter);
    // Wrap between fields so a count stays with its translated label,
    // including when resizing into the side-by-side evidence pane.
    int used = columns(id) + 2 + columns(row.Name);
    for (const auto &item : row.Details) {
      const int cells = columns(item);
      if (used + 3 + cells <= width) {
        text.append(" · ", "comment");
        used += 3;
      } else {
        const int indent = cells + 2 <= width ? 2 : 0;
        text.append(indent ? "\n  " : "\n");
        used = indent;
      }
      text.append(item, "comment");
      used += cells;
    }
  }
  return text;
}

struct Reference {
  QString Address, Kind, Location;
};

struct ReferenceIndex {
  // UTF-8 offsets after fitting columns and before line wrapping.
  std::vector<qsizetype> Groups, Anchors;

  // One-based, including group headings. Zero keeps the reader in the
  // metadata before the first row.
  size_t rowAt(qsizetype byte) const {
    return std::upper_bound(Anchors.begin(), Anchors.end(), byte) -
           Anchors.begin();
  }
};

struct CrossReferences {
  bool Incoming;
  qint64 Total;
  QList<Reference> Rows;
  int AddressWidth = 0;
  int KindWidth = 0;

  static constexpr qsizetype PageSize = 24;

  StyledText render(int width, const QString &metadata,
                    ReferenceIndex &index) const {
    index.Groups = {0};
    index.Anchors.clear();
    QString count = QString::number(Rows.size());
    if (Total > Rows.size())
      count += " / " + QString::number(Total);
    const auto title = Incoming
                           ? guiText("EvidenceView", "Incoming references")
                           : guiText("EvidenceView", "Outgoing references");
    StyledText page;
    page.append(plain(metadata, true));
    page.append(title + "  ·  " + count, "keyword");
    if (Rows.isEmpty())
      page.append("\n" + guiText("EvidenceView", "No references found."),
                  "comment");
    const bool wide = AddressWidth + KindWidth + 14 <= width;
    for (qsizetype i = 0; i < Rows.size(); ++i) {
      const auto &row = Rows[i];
      if (Rows.size() > PageSize && i % PageSize == 0) {
        page.append("\n");
        if (i > 0)
          index.Groups.push_back(page.byteLength());
        index.Anchors.push_back(page.byteLength());
        page.append(QString("%1–%2 / %3")
                        .arg(i + 1)
                        .arg(std::min(i + PageSize, Rows.size()))
                        .arg(Rows.size()),
                    "comment");
      }
      page.append("\n");
      index.Anchors.push_back(page.byteLength());
      page.append(row.Address, "number");
      page.append(wide ? QString(AddressWidth + 2 - columns(row.Address), ' ')
                       : "  ·  ");
      page.append(row.Kind, "type");
      if (row.Location.isEmpty())
        continue;
      const bool fits =
          wide && AddressWidth + KindWidth + 4 + columns(row.Location) <= width;
      page.append(fits ? QString(KindWidth + 2 - columns(row.Kind), ' ')
                       : "\n  ");
      page.append(row.Location);
    }
    return page;
  }
};

// Match the desktop evidence reader. Cells are plain text, never commands,
// paths or navigation targets. Invalid or paged snapshots stay readable.
std::optional<CrossReferences> references(const QVariantMap &record,
                                          const QString &page) {
  if (field(record, "representation") != "xrefs" ||
      !field(record, "issue").isEmpty() ||
      record.value("offset").toLongLong() != 0 ||
      record.value("nextOffset", -1).toLongLong() >= 0)
    return {};
  const auto revision = QJsonValue::fromVariant(record.value("revision"));
  auto bytes = page.toUtf8();
  if (const auto end = bytes.indexOf('\n'); end > 0) {
    const auto header = QJsonDocument::fromJson(bytes.first(end)).object();
    if (header.value("revision") == revision &&
        (header.contains("representation") || header.contains("address")))
      bytes.remove(0, end + 1);
  }
  const auto data = QJsonDocument::fromJson(bytes).object();
  if (!data.value("rows").isArray() ||
      (data.contains("revision") && data.value("revision") != revision))
    return {};
  const auto fields = data.value("columns").toArray();
  if (fields.size() != 3)
    return {};
  QStringList names;
  for (const auto &field : fields)
    names << field.toString();
  const bool incoming = names.contains("from");
  const auto address = names.indexOf(incoming ? "from" : "to");
  const auto kind = names.indexOf("kind");
  const auto location = names.indexOf("location");
  if (address < 0 || kind < 0 || location < 0)
    return {};
  const auto rows = data.value("rows").toArray();
  const auto number = data.value("total");
  const auto total = number.isNull() || number.isUndefined()
                         ? rows.size()
                         : number.toInteger(-1);
  if (total < rows.size() || total > 9007199254740991LL)
    return {};

  CrossReferences result{incoming, total, {}};
  for (const auto &value : rows) {
    const auto row = value.toArray();
    if (row.size() != 3 || !row.at(address).isString() ||
        !row.at(kind).isString() || !row.at(location).isString())
      return {};
    auto cell = [&row](qsizetype index) {
      return plain(row.at(index).toString());
    };
    auto &item = result.Rows.emplaceBack(
        Reference{cell(address), cell(kind), cell(location)});
    result.AddressWidth = std::max(result.AddressWidth, columns(item.Address));
    result.KindWidth = std::max(result.KindWidth, columns(item.Kind));
  }
  return result;
}
} // namespace

void WorkspaceScreen::evidenceTurns() {
  picker(TerminalText::tr("Choose an earlier reply"));
  QString question;
  QSet<QString> seen;
  int turn = 0;
  for (const auto &row : std::as_const(Messages)) {
    if (row["role"] == "user" && row["inputKind"] != "steer") {
      question = row["text"].toString().simplified();
      ++turn;
    }
    const auto run = row["runId"].toString();
    if (row["role"] != "assistant" || run.isEmpty() || seen.contains(run))
      continue;
    seen.insert(run);
    const auto excerpt =
        question.isEmpty() ? row["text"].toString().simplified() : question;
    choose(TerminalText::tr("Turn %1  ·  %2")
               .arg(turn)
               .arg(excerpt.isEmpty() ? run : excerpt),
           [this, run] { evidence(run); });
  }
  std::reverse(Choices.begin(), Choices.end());
}

void WorkspaceScreen::evidence(const QString &run) {
  picker(run.isEmpty() ? TerminalText::tr("Evidence")
                       : TerminalText::tr("Evidence from this reply"));
  QStringList order;
  QHash<QString, QStringList> descriptions;
  // Preserve citation order and enrich the same row when the runtime has
  // a tool name or attached object for an ID already cited in prose.
  auto add = [&](const QString &id, const QString &description = {}) {
    if (id.isEmpty())
      return;
    if (!descriptions.contains(id))
      order.append(id);
    auto &names = descriptions[id];
    if (!description.isEmpty() && !names.contains(description))
      names.append(description);
  };
  QString latest;
  QSet<QString> runs;
  static const QRegularExpression reference(
      R"((?:\[([^\]\r\n]+)\]\()?nd-evidence://([A-Za-z0-9_-]+))");
  // A question and its updates share the following reply's run. Walking
  // backwards, only the original question closes that group.
  QString nextReply;
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto &row = *it;
    const auto role = row["role"];
    const auto id = row["runId"].toString();
    if (role == "assistant") {
      nextReply = id;
      if (!id.isEmpty()) {
        runs.insert(id);
        if (latest.isEmpty())
          latest = id;
      }
    }
    const bool belongs = id == run || (role == "user" && nextReply == run);
    if (role == "user" && row["inputKind"] != "steer")
      nextReply.clear();
    if (!run.isEmpty() && !belongs)
      continue;
    auto links = reference.globalMatch(row["text"].toString());
    while (links.hasNext()) {
      const auto match = links.next();
      const auto citation = match.captured(1);
      add(match.captured(2),
          citation.isEmpty() ? QString{} : "[" + citation + "]");
    }
    for (const auto &item : row["context"].toArray()) {
      const auto attachment = item.toObject();
      add(attachment["evidenceId"].toString(), attachment["title"].toString());
    }
  }
  if (run.isEmpty()) {
    const auto current = Client.evidence();
    add(field(current, "id"), field(current, "objectName"));
  }
  const QString target = run.isEmpty() ? latest : run;
  if (!target.isEmpty())
    for (const auto &item : Client.execution(target)) {
      const auto record = item.toMap();
      add(field(record, "evidenceId"), field(record, "name"));
    }
  for (const auto &id : order) {
    const auto names = descriptions.value(id);
    choose(names.isEmpty() ? id : names.join(" · ") + "  " + id,
           [this, id] { readEvidence(id); });
  }
  if (!run.isEmpty()) {
    if (order.isEmpty())
      Feedback = TerminalText::tr("This reply has no saved evidence.");
    choose(TerminalText::tr("Choose another reply…"), [this] {
      Feedback.clear();
      evidenceTurns();
    });
    return;
  }
  if (runs.size() > 1)
    choose(TerminalText::tr("Evidence from an earlier reply…"),
           [this] { evidenceTurns(); });
  choose(TerminalText::tr("Open evidence by ID…"), [this] {
    ask(TerminalText::tr("Evidence ID or nd-evidence URL"), {},
        [this](const QString &id) {
          readEvidence(id);
          return false;
        });
  });
}

void WorkspaceScreen::readEvidence(const QString &id, qint64 offset,
                                   Action draftBack) {
  if (!Client.openEvidence(id, offset))
    return;
  EvidencePosition position;
  position.DraftBack = std::move(draftBack);
  showEvidencePage(false, std::move(position));
}

// Inspection has already loaded the record by the time evidenceOpened fires.
// Present that page directly. Opening it again would reset the byte cursor.
void WorkspaceScreen::showEvidencePage(bool raw, EvidencePosition position) {
  const auto record = Client.evidence();
  const QString opened = field(record, "id");
  const auto start = record.value("offset").toLongLong();
  EvidenceNext = record.value("nextOffset").toLongLong();
  // Only remember the saved ID and the picked row. Returning to a list
  // neither runs another search nor keeps a second copy of its contents.
  if (opened != EvidenceHistoryId) {
    if (!PendingParent.Id.isEmpty() && PendingParent.Id == EvidenceHistoryId) {
      DocumentHistory.append(PendingParent);
    } else if (!DocumentHistory.isEmpty() &&
               DocumentHistory.last().Id == opened) {
      position.Choice = DocumentHistory.takeLast().Choice;
      if (position.Choice > 2)
        position.Row = position.Choice;
    } else {
      DocumentHistory.clear();
    }
  }
  // The runtime may extend a page past the nominal size to complete UTF-8.
  // Only its returned cursors identify a previous page's start.
  if (opened != EvidenceHistoryId || start == 0) {
    EvidenceOffsets.clear();
    DocumentHeader.clear();
  }
  while (!EvidenceOffsets.isEmpty() && EvidenceOffsets.last() >= start)
    EvidenceOffsets.removeLast();
  EvidenceOffsets.append(start);
  EvidenceHistoryId = opened;
  const QString page = field(record, "text");
  const auto document = documentPage(
      record, Client.activeProject().value("objects").toList(), DocumentHeader);
  if (document && !document->list() && start == 0 && EvidenceNext >= 0)
    DocumentHeader = page.left(page.indexOf('\n'));
  QStringList source{field(record, "objectName"), field(record, "address")};
  if (document)
    source << document->Title;
  const auto revision = field(record, "revision");
  const auto revisionLabel =
      revision.isEmpty() ? QString{}
                         : TerminalText::tr("Revision %1").arg(revision);
  source << revisionLabel;
  source.removeAll({});
  QStringList metadata{source.join(document ? " · " : "  ·  ")};
  if (document) {
    // In a split pane each ID needs to stay with its label. Keep the same
    // identifiers when quoting a selection from the formatted view.
    metadata << document->Locations;
    source << document->Locations;
  }
  metadata << "ID  " + opened << field(record, "issue");
  metadata.removeAll({});
  const auto end =
      EvidenceNext >= 0 ? EvidenceNext : start + page.toUtf8().size();
  QString range = page.isEmpty()
                      ? TerminalText::tr("Empty record")
                      : TerminalText::tr("Bytes %1–%2").arg(start + 1).arg(end);
  if (EvidenceNext < 0 && (!document || document->Next < 0))
    range = TerminalText::tr("Last page") + " · " + range;
  const auto prefix = metadata.join('\n') + "\n\n";
  const auto listing = sourceListing(record, page);
  auto table = references(record, page);
  const bool rows = table || (document && document->list());
  auto index = !raw && rows ? std::make_shared<ReferenceIndex>() : nullptr;
  // A narrow pane can put a label or excerpt on its own line. Carry the
  // same row across reflow, independently of the byte lengths of its cells.
  const auto indexedLayout = [this, index,
                              initial = position.Row](auto render) {
    ReaderLayout = [this, index, initial,
                    render = std::move(render)](int width) {
      const auto &anchors = index->Anchors;
      size_t row = anchors.empty() ? initial : 0;
      if (!ReaderFinding && !anchors.empty() &&
          static_cast<size_t>(ReaderTop) < ReaderLines.size())
        row = index->rowAt(ReaderLines[ReaderTop].SourceOffset);
      auto page = render(width, *index);
      if (row && row <= anchors.size())
        ReaderAnchor = anchors[row - 1];
      return page;
    };
  };
  const auto bookmark = [this, raw, index, position] {
    auto result = position;
    if (static_cast<size_t>(ReaderTop) < ReaderLines.size()) {
      const auto byte = ReaderLines[ReaderTop].SourceOffset;
      if (raw) {
        result.Raw = byte;
      } else {
        result.Formatted = byte;
        if (index) {
          result.Row = index->rowAt(byte);
          const auto last =
              std::min(ReaderLines.size() - 1,
                       static_cast<size_t>(ReaderTop + PageRows - 1));
          const auto end = index->rowAt(ReaderLines[last].SourceOffset);
          if (result.Choice < 0 ||
              static_cast<size_t>(result.Choice + 1) < result.Row ||
              static_cast<size_t>(result.Choice) >= end)
            result.Choice = static_cast<int>(result.Row) - 1;
        }
      }
    }
    return result;
  };
  const auto action = !document ? guiText("Main", "Function evidence")
                      : !document->Rows.isEmpty()
                          ? guiText("ProjectSidebar", "Open")
                          : guiText("ExecutionView", "Details");
  // Copy the current presentation after reflow, without the synthetic
  // evidence ID and status lines. The raw view retains the stored envelope.
  const auto preview = [this, prefix] {
    const auto header = ReaderLayout ? plain(prefix, true) : prefix;
    return Body.startsWith(header) ? Body.mid(header.size()) : QString{};
  };
  details(TerminalText::tr("Evidence") + " · " + range, prefix + page, action,
          [this, raw, bookmark, preview] {
            evidenceOptions(raw, bookmark(), preview());
          });
  Back = position.DraftBack;
  EvidenceId = opened;
  // Line::Number counts original lines, independent of pane width and wraps.
  EvidenceHeaderLines = prefix.count('\n');
  EvidenceRevisionWidth = columns(revisionLabel);
  ReaderAnchor = raw ? position.Raw : position.Formatted;
  const auto addCopy = [this, raw, bookmark, preview, opened, start, &page] {
    if (page.isEmpty())
      return;
    ReaderKeys.push_back(
        {Event::CtrlY, "Ctrl-Y " + guiText("ChatTranscript", "Copy"),
         [this, raw, bookmark, preview, opened, start] {
           const auto text = preview();
           if (!text.isEmpty())
             copyText(text, [this, opened, start, raw, position = bookmark()] {
               if (Client.openEvidence(opened, start))
                 showEvidencePage(raw, position);
             });
         }});
  };
  // The formatted table has synthetic padding and headings. Its exact
  // stored text can be selected in the raw view.
  if ((raw || (!table && (!document || !document->list()))) && !page.isEmpty())
    Passage = PassageSource{source.join(" · "), [this, opened, raw, position] {
                              if (field(Client.evidence(), "id") == opened)
                                showEvidencePage(raw, position);
                              else
                                chat();
                            }};
  if (!DocumentHistory.isEmpty() && EvidenceOffsets.size() == 1)
    ReaderKeys.push_back(
        {Event::p, TerminalText::tr("P Prev"),
         [this, id = DocumentHistory.last().Id] { readEvidence(id); }});
  if (document) {
    if (!raw && document->list()) {
      indexedLayout(
          [prefix, page = *document](int width, ReferenceIndex &index) {
            return renderDocumentList(prefix, page, width, index.Anchors);
          });
    } else if (!raw) {
      auto text = renderSource(prefix, document->Text, document->Syntax);
      ReaderLayout = [text = std::move(text)](int) { return text; };
    }
    // N consumes local bytes first. Only the last saved page can advance
    // the worker's line cursor. P and R retain their byte-page meanings.
    if (document->Next >= 0)
      ReaderKeys.push_back(
          {Event::n, TerminalText::tr("N Next"),
           [this, target = document->Target, view = document->View,
            offset = document->Next, filter = document->Filter] {
             requestDocument(target, view, offset, filter);
           }});
    if (EvidenceOffsets.size() == 1) {
      const auto mode =
          raw ? document->Title : guiText("EvidenceView", "Show raw data");
      ReaderKeys.push_back(
          {Event::r, "R " + mode, [this, raw, opened, bookmark] {
             if (field(Client.evidence(), "id") == opened)
               showEvidencePage(!raw, bookmark());
           }});
    }
    ReaderKeys.push_back(
        {Event::f, "F " + guiText("ChatFindBar", "Find in file"),
         [this, target = document->Target, view = document->View,
          filter = document->Filter, raw, bookmark, opened] {
           documentSearch(target, view, filter,
                          [this, raw, opened, position = bookmark()] {
                            if (field(Client.evidence(), "id") == opened)
                              showEvidencePage(raw, position);
                            else
                              chat();
                          });
         }});
    addCopy();
    return;
  }
  if (!table && !listing) {
    addCopy();
    return;
  }
  const bool assembly = field(record, "representation") == "disasm";
  if (!raw && table) {
    // Keep the whole table searchable. N and P land on the same groups
    // as the desktop pager, even after reflow in a narrow terminal.
    if (table->Rows.size() > CrossReferences::PageSize) {
      auto move = [this, index](bool next) {
        const auto &starts = index->Groups;
        if (ReaderLines.empty() ||
            static_cast<size_t>(ReaderTop) >= ReaderLines.size())
          return;
        const auto offset = ReaderLines[ReaderTop].SourceOffset;
        auto target =
            next ? std::upper_bound(starts.begin(), starts.end(), offset)
                 : std::lower_bound(starts.begin(), starts.end(), offset);
        if (next ? target == starts.end() : target == starts.begin())
          return;
        if (!next)
          --target;
        const auto line =
            std::lower_bound(ReaderLines.begin(), ReaderLines.end(), *target,
                             [](const Line &line, qsizetype byte) {
                               return line.SourceOffset < byte;
                             });
        ReaderTop = static_cast<int>(line - ReaderLines.begin());
      };
      ReaderKeys.push_back(
          {Event::n, TerminalText::tr("N Next"), [move] { move(true); }});
      ReaderKeys.push_back(
          {Event::p, TerminalText::tr("P Prev"), [move] { move(false); }});
    }
    indexedLayout(
        [prefix, rows = std::move(*table)](int width, ReferenceIndex &index) {
          return rows.render(width, prefix, index);
        });
  } else if (!raw) {
    auto text = renderSource(prefix, *listing, assembly ? "asm" : "c");
    ReaderLayout = [text = std::move(text)](int) { return text; };
  }
  const auto mode = !raw       ? guiText("EvidenceView", "Show raw data")
                    : table    ? guiText("EvidenceView", "Cross references")
                    : assembly ? guiText("EvidenceView", "Disassembly")
                               : guiText("EvidenceView", "Pseudocode");
  ReaderKeys.push_back({Event::r, "R " + mode, [this, raw, opened, bookmark] {
                          if (field(Client.evidence(), "id") == opened)
                            showEvidencePage(!raw, bookmark());
                        }});
  addCopy();
}

void WorkspaceScreen::evidenceOptions(bool raw, EvidencePosition position,
                                      QString preview) {
  const auto record = Client.evidence();
  const auto id = field(record, "id");
  const auto offset = record.value("offset").toLongLong();
  if (id.isEmpty() || id != EvidenceId)
    return;
  picker(guiText("Main", "Function evidence") + "  ·  " + id);
  Back = [this, id, offset, raw, position] {
    if (Client.openEvidence(id, offset))
      showEvidencePage(raw, position);
  };
  const auto document = documentPage(
      record, Client.activeProject().value("objects").toList(), DocumentHeader);
  if (document)
    documentActions(*document, position.Choice);
  if (!position.DraftBack)
    choose(guiText("EvidenceView", "Attach as reference"), [this, id] {
      Client.attachEvidence(id, isSide());
      chat();
    });
  if (!preview.isEmpty())
    choose(guiText("ChatTranscript", "Copy"),
           [this, preview = std::move(preview), back = Back] {
             copyText(preview, back);
           });
  const bool native = record.value("hasWorkbenchLocation").toBool() &&
                      !field(record, "representation").startsWith("script-");
  if (native || (document && !document->list() &&
                 record.value("hasDocumentLocation").toBool())) {
    auto open = [this, id, restore = Back](int choice) {
      Client.openEvidenceInGui(id, choice);
      const auto options =
          Client.evidence().value("workbenches").toStringList();
      if (options.isEmpty() || choice >= 0) {
        chat();
        return;
      }
      picker(guiText("EvidenceView",
                     "Choose the workbench project for this build. The saved "
                     "evidence stays in its original project."));
      for (int i = 0; i < options.size(); ++i)
        choose(options.at(i), [this, id, i] {
          Client.openEvidenceInGui(id, i);
          chat();
        });
      Back = restore;
    };
    const auto label =
        field(record, "representation") == "xrefs"
            ? guiText("EvidenceView", "Open references in NeverD")
            : guiText("EvidenceView", "Open in the NeverD workbench");
    choose(label, [open] { open(-1); });
  }
  if (native) {
    choose(guiText("EvidenceView", "Propose rename"), [this, id] {
      ask(guiText("EvidenceView", "New function name"), {},
          [this, id](const QString &name) {
            if (name.isEmpty())
              return false;
            Client.proposeRename(id, name);
            review();
            return false;
          });
    });
  }
  choose(guiText("Main", "Function evidence"), [this] { inspect(); });
  choose(guiText("Main", "Change review"), [this] { review(); });
}

} // namespace neverd::harness::terminal
