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
Element visualLine(std::string_view value, std::size_t begin, std::size_t end) {
  if (value.size() > std::numeric_limits<FriBidiStrIndex>::max() ||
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
  if (begin < end)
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
  if (count < 0)
    return {};
  const auto span = [&](int start, int stop) {
    return text(QString::fromStdU32String(
                    {visual.cbegin() + start, visual.cbegin() + stop})
                    .toStdString());
  };
  if (!map)
    return span(0, count);

  const auto first = QString::fromUtf8(value.data(), begin).toUcs4().size();
  const auto last = QString::fromUtf8(value.data(), end).toUcs4().size();
  const auto matched = [&](int i) { return first <= map[i] && map[i] < last; };
  Elements parts;
  for (int i = 0; i < count;) {
    const int start = i++;
    while (i < count && matched(i) == matched(start))
      ++i;
    auto piece = span(start, i);
    if (matched(start))
      piece |= inverted;
    parts.push_back(std::move(piece));
  }
  return hbox(std::move(parts));
}
#endif
} // namespace

ftxui::Element terminalLine(std::string_view value, std::size_t begin,
                            std::size_t end) {
#ifdef NEVERD_TUI_FRIBIDI
  static const bool visual = visualOrder();
  if (visual)
    if (auto line = visualLine(value, begin, end))
      return line;
#endif
  return sourceLine(value, begin, end);
}

ftxui::Element sourceLine(std::string_view value, std::size_t begin,
                          std::size_t end) {
  if (begin >= end)
    return text(value);
  return hbox({text(value.substr(0, begin)),
               text(value.substr(begin, end - begin)) | inverted,
               text(value.substr(end))});
}

} // namespace neverd::harness
