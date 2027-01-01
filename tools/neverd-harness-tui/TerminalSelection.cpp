//===- TerminalSelection.cpp - Select and reuse a passage ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep a reader selection local until the user reviews its destination.

#include "TerminalLine.h"
#include "TerminalScreen.h"

#include <QTextBoundaryFinder>
#include <ftxui/screen/string.hpp>

namespace neverd::harness::terminal {
namespace {
using Span = std::pair<qsizetype, qsizetype>;

struct Glyph {
  Span Bytes;
  int Column;
};

// Only the row under the pointer or cursor needs a cell map. Long files
// keep their existing wrap cache, with no second per-character index.
std::vector<Glyph> glyphs(const Line &row) {
  const auto text = QString::fromStdString(row.Text);
  QTextBoundaryFinder scan(QTextBoundaryFinder::Grapheme, text);
  std::vector<Glyph> result;
  qsizetype first = 0, offset = row.SourceOffset;
  int column = 0;
  while (first < text.size()) {
    const auto end = scan.toNextBoundary();
    if (end <= first)
      break;
    const auto cell = QStringView(text).sliced(first, end - first).toUtf8();
    result.push_back({{offset, offset + cell.size()}, column});
    column += ftxui::string_width(
        std::string_view(cell.constData(), static_cast<size_t>(cell.size())));
    offset += cell.size();
    first = end;
  }
  if (result.empty())
    result.push_back({{offset, offset}, 0});
  return result;
}

Span cellAt(const Line &line, int column) {
  auto cells = glyphs(line);
  const auto end = std::upper_bound(
      cells.begin(), cells.end(), column,
      [](int x, const Glyph &glyph) { return x < glyph.Column; });
  return (end == cells.begin() ? cells.front() : *std::prev(end)).Bytes;
}

int lineAt(const std::vector<Line> &lines, qsizetype byte) {
  const auto end = std::upper_bound(
      lines.begin(), lines.end(), byte,
      [](qsizetype at, const Line &line) { return at < line.SourceOffset; });
  return std::max(0, static_cast<int>(end - lines.begin()) - 1);
}

size_t glyphAt(const std::vector<Glyph> &cells, qsizetype byte) {
  const auto end = std::upper_bound(
      cells.begin(), cells.end(), byte,
      [](qsizetype at, const Glyph &cell) { return at < cell.Bytes.first; });
  return end == cells.begin() ? 0
                              : static_cast<size_t>(end - cells.begin() - 1);
}

// Wrapped offsets refer to plain() in UTF-8. Chat passages refer to UTF-16
// in the stored text. Keep CRLF and tabs intact, including a selection
// that starts or ends part way through an expanded tab.
Span sourceRange(const QString &source, Span range) {
  const auto rendered = plain(source, true).toUtf8();
  auto resolve = [&](qsizetype byte, bool right) {
    auto remaining = QString::fromUtf8(rendered.constData(), byte).size();
    qsizetype pos = 0;
    while (pos < source.size() && remaining > 0) {
      if (source[pos] == '\t') {
        if (remaining < 4 && !right)
          break;
        remaining -= 4;
      } else {
        if (source[pos] == '\r' && pos + 1 < source.size() &&
            source[pos + 1] == '\n')
          ++pos;
        --remaining;
      }
      ++pos;
    }
    return pos;
  };
  return {resolve(range.first, false), resolve(range.second, true)};
}
} // namespace

QString WorkspaceScreen::previewLocation() const {
  const auto top = std::clamp(
      ReaderTop, 0, std::max(0, static_cast<int>(ReaderLines.size()) - 1));
  QString location = Preview->Location;
  if (location.isEmpty() ||
      (ReaderSelection &&
       (lineAt(ReaderLines, ReaderSelection->first) < top ||
        lineAt(ReaderLines, ReaderSelection->first) >= top + PageRows)))
    location =
        QString::number(ReaderLines.empty() ? 1 : ReaderLines[top].Number);
  return Preview->Path + ":" + location;
}

void WorkspaceScreen::togglePreviewWrap() {
  if (!ReaderLines.empty() && WrappedReaderBody == Body) {
    const auto top =
        std::clamp(ReaderTop, 0, static_cast<int>(ReaderLines.size()) - 1);
    const auto &line = ReaderLines[top];
    if (WrapPreview)
      Preview->Reveal = line.SourceOffset;
    else
      ReaderAnchor = cellAt(line, Preview->Left).first;
  }
  WrapPreview = !WrapPreview;
  ReaderWidth = 0;
}

void WorkspaceScreen::positionPreview(int width) {
  auto &pane = *Preview;
  auto reveal = std::exchange(pane.Reveal, std::nullopt);
  if (WrapPreview || ReaderLines.empty()) {
    pane.Left = 0;
    return;
  }
  if (ReaderFinding && ReaderMatch >= 0 && ReaderMatch < ReaderHits.size())
    reveal = ReaderHits[ReaderMatch].first;
  if (Mark)
    reveal = Mark->Cursor.first;
  if (reveal) {
    const auto &line = ReaderLines[lineAt(ReaderLines, *reveal)];
    const auto x = ftxui::string_width(std::string_view(line.Text).substr(
        0, static_cast<size_t>(*reveal - line.SourceOffset)));
    if (x < pane.Left || x + 2 > pane.Left + width)
      pane.Left = std::max(0, x - width / 3);
  }
  pane.Left = std::clamp(pane.Left, 0, std::max(0, pane.Longest - width));
}

void WorkspaceScreen::passageAction(const Event &event) {
  const auto [start, end] = sourceRange(Body, Mark->range());
  const auto quote = Body.sliced(start, end - start);
  if (quote.trimmed().isEmpty())
    return;
  auto source = *Passage;
  if (Preview) {
    const auto [first, last] = Mark->range();
    const auto from = ReaderLines[lineAt(ReaderLines, first)].Number;
    const auto to = ReaderLines[lineAt(ReaderLines, last - 1)].Number;
    source.Title += ":" + QString::number(from);
    if (to != from)
      source.Title += "-" + QString::number(to);
  }
  const auto top =
      ReaderLines[std::clamp(ReaderTop, 0,
                             static_cast<int>(ReaderLines.size()) - 1)]
          .SourceOffset;
  auto resume = [this, reopen = source.Reopen, mark = *Mark, top] {
    reopen();
    if (Current == Page::Reader && Passage) {
      Mark = mark;
      ReaderAnchor = top;
    }
  };
  if (event == Event::CtrlY) {
    copyText(quote, resume);
  } else if (event == Event::F5) {
    if (canAskSeparately(source.Message))
      askSeparately(source.Message, source.Offset + start, quote);
  } else if (event == Event::CtrlB) {
    if (!isSide())
      askInSideChat(quote, resume);
  } else {
    confirm(
        guiText("SelectionActions", "Quote"), quote,
        [this, source, quote, start] {
          if (source.Message.isEmpty()) {
            Client.attachSelection(quote, source.Title, isSide());
            chat();
          } else {
            attachQuote(source.Message, source.Title, quote,
                        source.Offset + start);
          }
        },
        resume);
  }
}

bool WorkspaceScreen::handlePassage(const Event &event) {
  if (Preview && event == Event::AltZ) {
    togglePreviewWrap();
    return true;
  }
  if (Preview && !Mark && !ReaderFinding) {
    if (event == Event::CtrlY && Client.connected()) {
      const auto top = ReaderTop, left = Preview->Left;
      auto reopen = Passage ? Passage->Reopen : Back;
      copyText(previewLocation(), [this, reopen, top, left] {
        if (reopen)
          reopen();
        if (Preview) {
          ReaderTop = top;
          Preview->Left = left;
          Preview->Reveal.reset();
          ReaderAnchor.reset();
        }
      });
      return true;
    }
    if (!WrapPreview &&
        (event == Event::ArrowLeft || event == Event::ArrowRight)) {
      const int step = std::max(1, ReaderWidth / 2);
      Preview->Left += event == Event::ArrowLeft ? -step : step;
      Preview->Left = std::clamp(Preview->Left, 0,
                                 std::max(0, Preview->Longest - ReaderWidth));
      return true;
    }
  }
  if (!Passage || ReaderLines.empty() || ReaderWidth == 0)
    return false;
  if (!Mark) {
    if (event != Event::F6)
      return false;
    auto initial = ReaderSelection;
    if (ReaderFinding) {
      if (ReaderMatch < 0 || ReaderMatch >= ReaderHits.size())
        return true;
      initial = ReaderHits[ReaderMatch];
      handleReaderSearch(Event::Escape);
    }
    const auto top =
        std::clamp(ReaderTop, 0, static_cast<int>(ReaderLines.size()) - 1);
    auto first = cellAt(ReaderLines[top], Preview ? Preview->Left : 0);
    auto last = first;
    if (initial && initial->second > initial->first &&
        lineAt(ReaderLines, initial->first) >= top &&
        lineAt(ReaderLines, initial->first) < top + PageRows) {
      auto at = [this](qsizetype byte) {
        const auto cells = glyphs(ReaderLines[lineAt(ReaderLines, byte)]);
        return cells[glyphAt(cells, byte)].Bytes;
      };
      first = at(initial->first);
      last = at(initial->second - 1);
    }
    Mark = PassageMark{first, last, Body};
    return true;
  }
  if (event == Event::F1) {
    Mark->Dragging = false;
    return false;
  }
  if (event == Event::Escape || event == Event::F6 || event == Event::CtrlF) {
    Mark.reset();
    if (event == Event::CtrlF)
      readerSearch();
    return true;
  }
  if (event == Event::Return || event == Event::CtrlB || event == Event::F5 ||
      event == Event::CtrlY) {
    if (Client.connected() && !Mark->Dragging)
      passageAction(event);
    return true;
  }
  if (event == Event::Character(" ")) {
    Mark->Anchor = Mark->Cursor;
    Mark->Column = -1;
    return true;
  }

  int row = lineAt(ReaderLines, Mark->Cursor.first);
  const int last = static_cast<int>(ReaderLines.size()) - 1;
  const auto cells = glyphs(ReaderLines[row]);
  const auto current = glyphAt(cells, Mark->Cursor.first);
  const bool up = event == Event::ArrowUp || event == Event::PageUp;
  const bool down = event == Event::ArrowDown || event == Event::PageDown;
  if (up || down) {
    if (Mark->Column < 0)
      Mark->Column = cells[current].Column;
    const int count =
        event == Event::PageUp || event == Event::PageDown ? PageRows : 1;
    row = std::clamp(row + (up ? -count : count), 0, last);
    Mark->Cursor = cellAt(ReaderLines[row], Mark->Column);
  } else {
    Mark->Column = -1;
    if (event == Event::Home)
      Mark->Cursor = cells.front().Bytes;
    else if (event == Event::End)
      Mark->Cursor = cells.back().Bytes;
    else if (event == Event::ArrowLeft) {
      if (current)
        Mark->Cursor = cells[current - 1].Bytes;
      else if (row > 0)
        Mark->Cursor = glyphs(ReaderLines[--row]).back().Bytes;
    } else if (event == Event::ArrowRight) {
      if (current + 1 < cells.size())
        Mark->Cursor = cells[current + 1].Bytes;
      else if (row < last)
        Mark->Cursor = glyphs(ReaderLines[++row]).front().Bytes;
    } else {
      return true;
    }
  }
  ReaderTop = std::clamp(ReaderTop, row - std::max(1, PageRows) + 1, row);
  return true;
}

bool WorkspaceScreen::dragPassage(const ftxui::Mouse &mouse) {
  using ftxui::Mouse;
  if (Current != Page::Reader || Guide || !Passage || ReaderFinding ||
      mouse.button != Mouse::Left || ReaderBoxes.empty())
    return false;
  const bool dragging = Mark && Mark->Dragging;
  if (!dragging && mouse.motion != Mouse::Pressed)
    return false;
  const auto y = dragging ? std::clamp(mouse.y, ReaderBoxes.front().y_min,
                                       ReaderBoxes.back().y_max)
                          : mouse.y;
  for (size_t i = 0; i < ReaderBoxes.size(); ++i) {
    const auto &box = ReaderBoxes[i];
    if (y < box.y_min || y > box.y_max ||
        (!dragging && !box.Contain(mouse.x, y)))
      continue;
    const auto row = static_cast<size_t>(ReaderTop) + i;
    if (row >= ReaderLines.size())
      return true;
    const auto &line = ReaderLines[row];
    const int column = mouse.x - box.x_min + (Preview ? Preview->Left : 0);
    auto point = cellAt(line, column);
    if (!readerSourceOrder(line) && line.Colors.empty()) {
      if (const auto logical = terminalByteAt(line.Text, column)) {
        const auto cells = glyphs(line);
        point = cells[glyphAt(cells, line.SourceOffset +
                                         static_cast<qsizetype>(*logical))]
                    .Bytes;
      }
    }
    if (!dragging) {
      Press.reset();
      Mark = PassageMark{point, point, Body};
      Mark->Dragging = true;
    } else {
      Mark->Cursor = point;
      Mark->Moved |= point != Mark->Anchor;
      if (mouse.motion == Mouse::Released) {
        Mark->Dragging = false;
        if (!Mark->Moved)
          Mark.reset();
      }
    }
    return true;
  }
  return false;
}
} // namespace neverd::harness::terminal
