//===- TerminalText.h - Terminal interface translations ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALTEXT_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALTEXT_H

#include <QCoreApplication>

namespace neverd::harness {
struct TerminalText {
  static void installLanguage(const QString &code);
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::TerminalText)
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALTEXT_H
