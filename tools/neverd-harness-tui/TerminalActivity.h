//===- TerminalActivity.h - Run and goal summaries -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share the current goal's status and budget between chat and details.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALACTIVITY_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALACTIVITY_H

#include <QVariantMap>

namespace neverd::harness::terminal {
QString goalStatus(const QVariantMap &goal);
QString goalProgress(const QVariantMap &goal);
} // namespace neverd::harness::terminal

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALACTIVITY_H
