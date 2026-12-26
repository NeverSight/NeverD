//===- TerminalSyntax.h - Source colors for terminal rows -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Map shared source tokens onto the UTF-8 cells used by the terminal.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALSYNTAX_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALSYNTAX_H

#include "TerminalMarkdown.h"
#include "client/SourceTokens.h"

#include <ftxui/dom/elements.hpp>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::harness::terminal {

enum class Face {
  Normal,
  Marker,
  Code,
  Strong,
  Emphasis,
  Deleted,
  Link,
  Citation,
  Change
};
struct TextRange {
  size_t Begin, End;
  ftxui::Color Ink;
  Face Style = Face::Normal;
};
using TextRanges = std::vector<TextRange>;

// A reflowable page keeps visual ranges separate from the searchable text.
// Record UTF-8 offsets at composition time, before wrapping into terminal
// cells.
struct StyledText {
  QString Text;
  TextRanges Colors;
  qsizetype byteLength() const { return static_cast<qsizetype>(Bytes); }
  void append(const QString &part, const QString &role = {},
              Face style = Face::Normal);

private:
  size_t Bytes = 0;
};

QString codeModeName(const QString &language);
// A compact citation occupies only the cells of its bracketed number.
// Keep the original Markdown in the line so byte offsets remain stable.
struct Citation {
  std::string_view Label, Target;
};
Citation citation(std::string_view markdown);
using CitationLink =
    std::function<ftxui::Element(ftxui::Element, const QString &)>;
TextRanges proseRanges(const QString &line, LineKind kind, bool compact);
TextRanges codeRanges(const QString &line, const QString &language,
                      syntax::State &state);
TextRanges editorRanges(std::string_view line, const QString &language,
                        syntax::State &state);
TextRanges sliceRanges(const TextRanges &ranges, size_t offset, size_t length);
ftxui::Element styledRow(std::string_view value, const TextRanges &ranges,
                         size_t offset = 0, const CitationLink &link = {});

/// Remember sparse lexical states, never the formatted document. Restore
/// the state before the viewport even after a jump into a multiline token.
class EditorSyntax {
public:
  syntax::State at(const std::string &text, const QString &language,
                   size_t lineStart);

private:
  std::string Previous;
  QString Language;
  std::map<size_t, syntax::State> Checkpoints;
};

} // namespace neverd::harness::terminal

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALSYNTAX_H
