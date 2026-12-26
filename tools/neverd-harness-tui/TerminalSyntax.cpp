//===- TerminalSyntax.cpp - Terminal source colors -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Only style logical lines. Wrapping, search and the cursor use the original
/// bytes.

#include "TerminalSyntax.h"

#include "TerminalPalette.h"

#include <QRegularExpression>
#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>

namespace neverd::harness::terminal {
namespace {
using namespace ftxui;

// Use the same warm foreground family as the conversation. Only the
// foreground changes, so the cursor and the active row retain contrast.
Color codeColor(const QString &role) {
  if (role == "comment")
    return Color::RGB(165, 166, 162);
  if (role == "string" || role == "added")
    return Color::RGB(167, 205, 164);
  if (role == "number" || role == "constant")
    return Color::RGB(236, 173, 139);
  if (role == "keyword" || role == "control")
    return palette::warm(Color::RGB(236, 182, 106));
  if (role == "removed")
    return Color::RGB(237, 149, 142);
  if (role == "type")
    return Color::RGB(218, 194, 160);
  if (role == "function")
    return Color::RGB(244, 217, 156);
  return palette::Ink;
}

// Minified files can be a single line as large as the editor limit. Keep
// rendering the full text, but bound per-line work and temporary objects.
constexpr size_t MaxStyledLine = 32768;

bool plainMode(const QString &id) {
  return id.isEmpty() || id == "plain" || id == "markdown";
}

// The editor expands each tab to four positions. Use the same rule when
// scanning off-screen lines so jumps and incremental scrolling agree.
QString editorSource(std::string_view line) {
  if (line.size() > MaxStyledLine)
    return {};
  auto source = QString::fromUtf8(line.data(), line.size());
  source.replace('\t', "    ");
  if (source.size() > static_cast<qsizetype>(MaxStyledLine))
    return {};
  return source;
}

template <typename Visit>
void visitRanges(const TextRanges &ranges, size_t offset, size_t length,
                 Visit visit) {
  auto first = std::partition_point(
      ranges.begin(), ranges.end(),
      [offset](const TextRange &range) { return range.End <= offset; });
  for (; first != ranges.end() && first->Begin < offset + length; ++first)
    visit(std::max(first->Begin, offset) - offset,
          std::min(first->End - offset, length), *first);
}

// Build display spans in source order. Keep every byte in Line::Text for
// quoting, locating a search hit, copying and raw code block selection.
class Painter {
  QStringView Source;
  qsizetype Cursor = 0;
  size_t Bytes = 0;

  size_t advance(qsizetype to) {
    if (to != Cursor) {
      Bytes += Source.sliced(Cursor, to - Cursor).toUtf8().size();
      Cursor = to;
    }
    return Bytes;
  }

public:
  TextRanges Ranges;

  explicit Painter(QStringView line) : Source(line) {}

  void add(qsizetype begin, qsizetype end, Color ink,
           Face style = Face::Normal) {
    if (begin >= end)
      return;
    const auto first = advance(begin);
    const auto last = advance(end);
    Ranges.push_back({first, last, ink, style});
  }
};

// Shaping requires the unbroken line in visual-order terminals.
bool needsShaping(QStringView line) {
  return std::any_of(line.cbegin(), line.cend(), [](QChar c) {
    return c.direction() == QChar::DirAL || c.direction() == QChar::DirR ||
           c.isMark() || c == u'\u200d';
  });
}

} // namespace

void StyledText::append(const QString &part, const QString &role, Face style) {
  if (part.isEmpty())
    return;
  const auto begin = Bytes;
  Bytes += static_cast<size_t>(part.toUtf8().size());
  if (!role.isEmpty())
    Colors.push_back({begin, Bytes, codeColor(role), style});
  Text += part;
}

TextRanges proseRanges(const QString &line, LineKind kind) {
  if ((kind != LineKind::Prose && kind != LineKind::Heading &&
       kind != LineKind::Quote && kind != LineKind::Table) ||
      line.isEmpty() || line.size() > static_cast<qsizetype>(MaxStyledLine) ||
      needsShaping(line))
    return {};
  // Unpaired marks in a streamed reply stay literal. Handle simple spans,
  // leaving ambiguous nesting and identifiers alone. Keep link destinations
  // visible; navigating to one is always an explicit action.
  static const QRegularExpression spans(
      R"rx((?<!\\)(?:(?<!\x60)\x60([^\x60]+)\x60(?!\x60))rx"
      R"rx(|(?<!\*)\*\*(?!\s)([^*]+?)(?<!\s)\*\*(?!\*))rx"
      R"rx(|(?<![\w*])\*(?!\s)([^*]+?)(?<!\s)\*(?![\w*]))rx"
      R"rx(|(?<!~)~~(?!\s)([^~]+?)(?<!\s)~~(?!~))rx"
      R"rx(|\[([^\[\]]+)\](?=\()))rx");
  Painter paint(line);
  if (kind == LineKind::Heading) {
    const auto start = line.indexOf('#');
    auto end = start;
    while (end < line.size() && line.at(end) == '#')
      ++end;
    paint.add(start, end + 1, Color::Default, Face::Marker);
  }
  auto matches = spans.globalMatch(line);
  while (matches.hasNext()) {
    const auto match = matches.next();
    const auto group = match.lastCapturedIndex();
    const auto begin = match.capturedStart(group);
    const auto end = match.capturedEnd(group);
    if (group == 5) {
      paint.add(begin, end, Color::RGB(223, 194, 151), Face::Link);
      continue;
    }
    paint.add(match.capturedStart(), begin, Color::Default, Face::Marker);
    const auto face = group == 1   ? Face::Code
                      : group == 2 ? Face::Strong
                      : group == 3 ? Face::Emphasis
                                   : Face::Deleted;
    paint.add(begin, end,
              group == 1 ? Color::RGB(236, 198, 143) : Color::Default, face);
    paint.add(end, match.capturedEnd(), Color::Default, Face::Marker);
  }
  return std::move(paint.Ranges);
}

TextRanges codeRanges(const QString &line, const QString &language,
                      syntax::State &state) {
  if (plainMode(language))
    return {};
  if (line.size() > static_cast<qsizetype>(MaxStyledLine)) {
    state = {};
    return {};
  }
  Painter paint(line);
  const bool complex = needsShaping(line);
  syntax::tokenize(line, language, state,
                   [&](qsizetype begin, qsizetype size, const QString &role) {
                     if (!complex)
                       paint.add(begin, begin + size, codeColor(role));
                   });
  return std::move(paint.Ranges);
}

TextRanges editorRanges(std::string_view line, const QString &language,
                        syntax::State &state) {
  if (plainMode(language))
    return {};
  const auto source = editorSource(line);
  if (source.isNull() && !line.empty()) {
    state = {};
    return {};
  }
  return codeRanges(source, language, state);
}

TextRanges sliceRanges(const TextRanges &ranges, size_t offset, size_t length) {
  TextRanges result;
  visitRanges(ranges, offset, length,
              [&](size_t start, size_t end, const TextRange &range) {
                result.push_back({start, end, range.Ink, range.Style});
              });
  return result;
}

ftxui::Element styledRow(std::string_view value, const TextRanges &ranges,
                         size_t offset) {
  Elements parts;
  size_t cursor = 0;
  visitRanges(ranges, offset, value.size(),
              [&](size_t start, size_t end, const TextRange &range) {
                if (start > cursor)
                  parts.push_back(text(value.substr(cursor, start - cursor)));
                cursor = end;
                if (range.Style == Face::Marker)
                  return;
                auto part = text(value.substr(start, end - start));
                if (range.Style == Face::Strong)
                  part |= bold;
                else if (range.Style == Face::Emphasis)
                  part |= italic;
                else if (range.Style == Face::Deleted)
                  part |= strikethrough;
                else {
                  part |= color(range.Ink);
                  if (range.Style == Face::Change)
                    part |= bold | bgcolor(Color::RGB(55, 55, 55));
                  else if (range.Style == Face::Link)
                    part |= underlined;
                  else if (range.Style == Face::Code)
                    part |= bgcolor(Color::RGB(42, 42, 42));
                }
                parts.push_back(std::move(part));
              });
  if (parts.empty())
    return text(value.substr(cursor));
  if (cursor < value.size())
    parts.push_back(text(value.substr(cursor)));
  return hbox(std::move(parts));
}

syntax::State EditorSyntax::at(const std::string &text, const QString &language,
                               size_t lineStart) {
  if (language != Language) {
    Checkpoints.clear();
    Language = language;
    Previous.clear();
  }
  if (plainMode(language))
    return {};
  if (text != Previous) {
    const auto mismatch = std::mismatch(text.begin(), text.end(),
                                        Previous.begin(), Previous.end());
    Checkpoints.erase(Checkpoints.upper_bound(mismatch.first - text.begin()),
                      Checkpoints.end());
    Previous = text;
  }
  size_t start = 0;
  syntax::State state;
  auto next = Checkpoints.upper_bound(lineStart);
  if (next != Checkpoints.begin())
    std::tie(start, state) = *std::prev(next);
  auto last = start;
  while (start < lineStart) {
    auto end = text.find('\n', start);
    if (end == std::string::npos || end >= lineStart)
      break;
    const auto source =
        editorSource(std::string_view(text).substr(start, end - start));
    if (source.isNull() && end != start)
      state = {};
    else if (!source.isEmpty() || !state.End.isEmpty())
      syntax::tokenize(source, language, state,
                       [](qsizetype, qsizetype, const QString &) {});
    start = end + 1;
    if (start - last >= 4096) {
      Checkpoints.emplace(start, state);
      last = start;
    }
  }
  return state;
}
} // namespace neverd::harness::terminal
