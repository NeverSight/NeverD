//===- TerminalEditor.h - Visible file rows --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lay out only the part of a project document that fits on screen.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALEDITOR_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALEDITOR_H

#include <deque>
#include <string>
#include <string_view>

namespace neverd::harness::terminal {

struct EditorPosition {
  size_t LineStart;
  int Line, Column;
};

// Use one-based Unicode character positions for both Go to line and Copy.
EditorPosition editorPosition(std::string_view content, size_t cursor);

struct EditorRow {
  int Number;
  bool Continuation = false;
  std::string Before, Cursor, After;
  // Original byte offset of the logical line; byte offset in that line
  // after expanding tabs and clipping or wrapping the left edge.
  size_t LineStart = 0;
  size_t Offset = 0;
};

// Cursor and start are UTF-8 offsets into the same string. Start is the
// beginning of the logical line that contains the cursor.
std::deque<EditorRow> editorWindow(std::string_view content, size_t start,
                                   size_t cursor, int line, int width,
                                   int height, bool wrap);

} // namespace neverd::harness::terminal

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALEDITOR_H
