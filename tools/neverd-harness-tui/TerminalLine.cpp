//===- TerminalLine.cpp - Read-only terminal text -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "TerminalLine.h"

#ifdef NEVERD_TUI_FRIBIDI
#include <QByteArray>
#include <QList>
#include <QString>
#include <algorithm>
#include <fribidi.h>
#include <ftxui/screen/string.hpp>
#include <limits>
#include <utility>
#endif

namespace neverd::harness {
namespace {
using namespace ftxui;

#ifdef NEVERD_TUI_FRIBIDI
bool visualOrder() {
  const auto mode = qgetenv("NEVERD_TUI_BIDI");
  return mode == "visual" ||
         (mode.isEmpty() && qgetenv("TERM_PROGRAM") == "vscode");
}

// Keep the draft, match offsets and stored text in logical order. A single
// logical match can occupy several disjoint spans after reordering.
struct VisualLine {
  QList<FriBidiChar> Text;
  QList<FriBidiStrIndex> Source;
};

std::optional<VisualLine> reorder(std::string_view value, bool needMap) {
  static const bool enabled = visualOrder();
  if (!enabled || value.size() > std::numeric_limits<FriBidiStrIndex>::max() ||
      std::all_of(value.begin(), value.end(),
                  [](unsigned char byte) { return byte < 0x80; }))
    return {};
  const auto input = QString::fromUtf8(value.data(), value.size());
  if (std::none_of(input.begin(), input.end(), [](QChar c) {
        return c.direction() == QChar::DirAL || c.direction() == QChar::DirR;
      }))
    return {};

  const auto logical = input.toUcs4();
  const auto length = static_cast<FriBidiStrIndex>(logical.size());
  QList<FriBidiChar> visual(length);
  QList<FriBidiStrIndex> positions;
  if (needMap)
    positions.resize(length);
  // Rows with an explicit prefix (a menu bullet or key) keep it on the left.
  FriBidiParType base = input.front().isSpace() || input.startsWith(u'•')
                            ? FRIBIDI_PAR_LTR
                            : FRIBIDI_PAR_ON;
  auto *map = positions.empty() ? nullptr : positions.data();
  if (!fribidi_log2vis(logical.constData(), length, &base, visual.data(),
                       nullptr, map, nullptr))
    return {};
  const auto count =
      fribidi_remove_bidi_marks(visual.data(), length, nullptr, map, nullptr);
  if (count <= 0)
    return {};
  visual.resize(count);
  return VisualLine{std::move(visual), std::move(positions)};
}

Element visualLine(std::string_view value,
                   std::span<const TerminalMark> marks) {
  auto line = reorder(value, !marks.empty());
  if (!line)
    return {};
  const auto &visual = line->Text;
  const auto count = static_cast<int>(visual.size());
  const auto &map = line->Source;
  const auto span = [&](int start, int stop) {
    return text(QString::fromStdU32String(
                    {visual.cbegin() + start, visual.cbegin() + stop})
                    .toStdString());
  };
  if (map.isEmpty())
    return span(0, count);

  // FriBidi maps visual characters to logical code points. Walk the UTF-8
  // byte ranges once, even for a line with several independent citations.
  QList<const TerminalMark *> styles(map.size(), nullptr);
  std::size_t byte = 0;
  qsizetype logical = 0;
  for (const auto &mark : marks) {
    for (; byte < mark.End && byte < value.size() && logical < styles.size();
         ++byte) {
      if ((value[byte] & 0xc0) == 0x80)
        continue;
      if (byte >= mark.Begin)
        styles[logical] = &mark;
      ++logical;
    }
  }
  const auto style = [&](int i) { return styles[map[i]]; };
  Elements parts;
  for (int i = 0; i < count;) {
    const int start = i++;
    while (i < count && style(i) == style(start))
      ++i;
    auto piece = span(start, i);
    if (const auto *mark = style(start))
      piece |= mark->Highlight;
    parts.push_back(std::move(piece));
  }
  return hbox(std::move(parts));
}
#endif
} // namespace

std::optional<std::size_t> terminalByteAt(std::string_view value, int column) {
#ifdef NEVERD_TUI_FRIBIDI
  if (auto line = reorder(value, true)) {
    // FriBidi's map counts code points. FTXUI positions include empty
    // continuation cells for wide characters and exclude combining marks.
    const auto cells = Utf8ToGlyphs(
        QString::fromStdU32String({line->Text.cbegin(), line->Text.cend()})
            .toStdString());
    if (cells.empty())
      return {};
    int index = std::clamp(column, 0, static_cast<int>(cells.size()) - 1);
    while (index && cells[index].empty())
      --index;
    int point = 0;
    for (int i = 0; i < index; ++i)
      point +=
          static_cast<int>(QString::fromStdString(cells[i]).toUcs4().size());
    if (point < line->Text.size()) {
      const auto logical =
          QString::fromUtf8(value.data(), value.size()).toUcs4();
      const auto at = line->Source[point];
      if (at >= 0 && at < logical.size())
        return static_cast<std::size_t>(
            QString::fromStdU32String({logical.cbegin(), logical.cbegin() + at})
                .toUtf8()
                .size());
    }
  }
#else
  (void)value;
  (void)column;
#endif
  return {};
}

ftxui::Element markedLine(std::string_view value,
                          std::span<const TerminalMark> marks) {
#ifdef NEVERD_TUI_FRIBIDI
  if (auto line = visualLine(value, marks))
    return line;
#endif
  if (marks.empty())
    return text(value);
  Elements parts;
  std::size_t cursor = 0;
  for (const auto &mark : marks) {
    if (cursor < mark.Begin)
      parts.push_back(text(value.substr(cursor, mark.Begin - cursor)));
    parts.push_back(text(value.substr(mark.Begin, mark.End - mark.Begin)) |
                    mark.Highlight);
    cursor = mark.End;
  }
  if (cursor < value.size())
    parts.push_back(text(value.substr(cursor)));
  return hbox(std::move(parts));
}

ftxui::Element terminalLine(std::string_view value, std::size_t begin,
                            std::size_t end, const Decorator &highlight) {
  if (begin >= end)
    return markedLine(value, {});
  const TerminalMark mark{begin, end, highlight};
  return markedLine(value, {&mark, 1});
}

ftxui::Element sourceLine(std::string_view value, std::size_t begin,
                          std::size_t end, const Decorator &highlight) {
  if (begin >= end)
    return text(value);
  return hbox({text(value.substr(0, begin)),
               text(value.substr(begin, end - begin)) | highlight,
               text(value.substr(end))});
}

} // namespace neverd::harness
