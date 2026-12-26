//===- Terminal.h - Interactive Harness terminal front end ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run a terminal workspace for an initialized Harness client.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H

#include <QMap>
#include <QStringList>

namespace neverd::harness {
class WorkspaceClient;
struct TerminalState {
  bool reconnect = false;
  QString directory, project, session;
  QMap<QPair<QString, QString>, QStringList> interruptedDrafts;
};
int runTerminal(WorkspaceClient &client, TerminalState &state);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H
