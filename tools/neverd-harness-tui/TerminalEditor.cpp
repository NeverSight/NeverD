//===- TerminalEditor.cpp - Editor viewport ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use terminal cell widths when wrapping and panning a UTF-8 buffer.

#include "TerminalEditor.h"

#include <algorithm>
#include <ftxui/screen/string.hpp>

namespace neverd::harness::terminal {
namespace {

constexpr int TabWidth = 4;

// Editor input is validated UTF-8. Keep marks and variation selectors with
// their base glyph when clipping a wide line at either edge.
size_t nextScalar(std::string_view line, size_t pos) {
  ++pos;
  while (pos < line.size() && (line[pos] & 0xc0) == 0x80)
    ++pos;
  return pos;
}

size_t nextGlyph(std::string_view line, size_t pos) {
  auto next = nextScalar(line, pos);
  while (next < line.size() && static_cast<unsigned char>(line[next]) >= 0x80) {
    const auto end = nextScalar(line, next);
    if (ftxui::string_width(line.substr(next, end - next)) != 0)
      break;
    next = end;
  }
  return next;
}

int columns(std::string_view prefix) {
  // The fork gives a tab one editable position. The editor displays four.
  return ftxui::string_width(prefix) +
         (TabWidth - 1) *
             static_cast<int>(std::count(prefix.begin(), prefix.end(), '\t'));
}

enum class Layout { Pan, Wrap, Input };

} // namespace

EditorPosition editorPosition(std::string_view content, size_t cursor) {
  const auto before = content.substr(0, cursor);
  const auto newline = before.rfind('\n');
  const auto start = newline == std::string_view::npos ? 0 : newline + 1;
  const auto row = before.substr(start);
  const auto lines = std::count(before.begin(), before.end(), '\n');
  // File input is valid UTF-8. Count code points, including tabs and wide
  // characters, once each regardless of the number of occupied cells.
  const auto columns =
      std::count_if(row.begin(), row.end(),
                    [](unsigned char c) { return (c & 0xc0) != 0x80; });
  return {start, static_cast<int>(lines + 1), static_cast<int>(columns + 1)};
}

static std::deque<EditorRow> window(std::string_view content, size_t start,
                                    size_t cursor, int line, int width,
                                    int height, Layout layout) {
  const bool wrap = layout != Layout::Pan;
  width = std::max(4, width);
  height = std::max(1, height);
  // Pan all visible lines together so indentation stays aligned.
  const int left =
      wrap ? 0
           : std::max(0, columns(content.substr(start, cursor - start)) -
                             width + TabWidth);
  for (int i = 1; i < height && start; ++i) {
    const auto prev =
        start < 2 ? std::string_view::npos : content.rfind('\n', start - 2);
    start = prev == std::string_view::npos ? 0 : prev + 1;
    --line;
  }

  std::deque<EditorRow> rows;
  int focused = -1;
  auto beginRow = [&](bool continuation, size_t offset) {
    if (focused < 0 && static_cast<int>(rows.size()) >= height)
      rows.pop_front();
    rows.push_back({line, continuation, {}, {}, {}, start, offset});
  };
  auto enough = [&] {
    return focused >= 0 && static_cast<int>(rows.size()) - focused >= height;
  };
  while (start <= content.size() && !enough()) {
    const auto end = content.find('\n', start);
    const auto value = content.substr(start, end - start);
    size_t expanded = 0;
    beginRow(false, 0);
    int cell = 0;
    for (size_t pos = 0; pos <= value.size();) {
      const bool last = pos == value.size();
      if (last && start + pos != cursor)
        break;
      const size_t next = last ? pos + 1 : nextGlyph(value, pos);
      auto glyph = last ? std::string_view(" ") : value.substr(pos, next - pos);
      if (glyph == "\t" && layout != Layout::Input)
        glyph = "    ";
      const int size = glyph.size() == 1 ? 1 : ftxui::string_width(glyph);
      if (wrap && cell && cell + size > width) {
        if (enough())
          break;
        beginRow(true, expanded);
        cell = 0;
      }
      if (!wrap && cell + size > left + width)
        break;
      if (cell >= left) {
        auto &row = rows.back();
        if (start + pos <= cursor && cursor < start + next) {
          focused = static_cast<int>(rows.size()) - 1;
          row.Cursor.append(glyph);
        } else if (row.Cursor.empty())
          row.Before.append(glyph);
        else
          row.After.append(glyph);
      } else {
        const auto padding = std::max(0, cell + size - left);
        rows.back().Offset = expanded + glyph.size() - padding;
        rows.back().Before.append(padding, ' ');
      }
      expanded += glyph.size();
      cell += size;
      pos = next;
    }
    if (end == std::string_view::npos)
      break;
    start = end + 1;
    ++line;
  }
  while (static_cast<int>(rows.size()) > height) {
    if (focused > height / 2) {
      rows.pop_front();
      --focused;
    } else
      rows.pop_back();
  }
  return rows;
}

std::deque<EditorRow> editorWindow(std::string_view content, size_t start,
                                   size_t cursor, int line, int width,
                                   int height, bool wrap) {
  return window(content, start, cursor, line, width, height,
                wrap ? Layout::Wrap : Layout::Pan);
}

std::deque<EditorRow> inputWindow(std::string_view text, size_t cursor,
                                  int width, int height) {
  const auto last = text.substr(0, cursor).rfind('\n');
  const auto start = last == std::string_view::npos ? 0 : last + 1;
  return window(text, start, cursor, 1, width, height, Layout::Input);
}

void moveInputCursor(std::string_view text, int &cursor, int width, bool down) {
  // Recompute the neighboring rows from the current input. A paste and
  // several arrow keys can all arrive before the next render.
  const auto rows = inputWindow(text, cursor, width, 3);
  const auto here = std::find_if(rows.begin(), rows.end(), [](const auto &row) {
    return !row.Cursor.empty();
  });
  if (here == rows.end())
    return;
  if (down ? here + 1 == rows.end() : here == rows.begin()) {
    cursor = down ? static_cast<int>(text.size()) : 0;
    return;
  }
  const auto &target = down ? here[1] : here[-1];
  const auto start = target.LineStart + target.Offset;
  const auto line = std::string_view(target.Before);
  const auto end = start + line.size();
  const bool continues = end < text.size() && text[end] != '\n';
  int column = ftxui::string_width(here->Before);
  size_t pos = 0;
  while (pos < line.size()) {
    const auto next = nextGlyph(line, pos);
    column -= ftxui::string_width(line.substr(pos, next - pos));
    // A cursor just past the end of a wrapped row belongs to the next row.
    if (column < 0 || (next == line.size() && continues))
      break;
    pos = next;
  }
  cursor = static_cast<int>(start + pos);
}

} // namespace neverd::harness::terminal
