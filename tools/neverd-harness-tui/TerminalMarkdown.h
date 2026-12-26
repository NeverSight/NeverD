//===- TerminalMarkdown.h - Reply block navigation ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identify reply blocks without changing the original text or its offsets.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALMARKDOWN_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALMARKDOWN_H

#include <QString>

namespace neverd::harness::terminal {
enum class LineKind {
  Text,
  Question,
  UserHeading,
  ReplyHeading,
  Prose,
  Heading,
  Quote,
  Fence,
  Code,
  Table
};

// Keep the delimiter across physical lines and soft wraps. A shorter fence
// inside a sample is part of the code. An unfinished streamed block stays open.
class MarkdownBlocks {
  QString Fence, Language;

public:
  const QString &language() const { return Language; }
  bool inCode() const { return !Fence.isEmpty(); }
  LineKind consume(QStringView line) {
    const auto value = line.trimmed();
    qsizetype count = 0;
    if (value.startsWith(u'\x60') || value.startsWith(u'~')) {
      while (count < value.size() && value[count] == value[0])
        ++count;
    }
    if (inCode()) {
      if (count >= Fence.size() && value.size() == count &&
          value.startsWith(Fence)) {
        Fence.clear();
        Language.clear();
        return LineKind::Fence;
      }
      return LineKind::Code;
    }
    if (count >= 3) {
      Fence = value.first(count).toString();
      Language = value.sliced(count).trimmed().toString();
      return LineKind::Fence;
    }
    if (value.startsWith(u'#')) {
      qsizetype level = 1;
      while (level < value.size() && value[level] == u'#')
        ++level;
      if (level <= 6 && level < value.size() && value[level].isSpace())
        return LineKind::Heading;
    }
    if (value.startsWith(u'>'))
      return LineKind::Quote;
    if (value.startsWith(u'|') && value.endsWith(u'|') && value.size() > 1)
      return LineKind::Table;
    if (line.startsWith(u"    ") || line.startsWith(u'\t'))
      return LineKind::Code;
    return LineKind::Prose;
  }
};

} // namespace neverd::harness::terminal
#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALMARKDOWN_H
