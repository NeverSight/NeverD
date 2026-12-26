//===- Terminal.h - Interactive Harness terminal front end ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Run a terminal workspace for an initialized Harness client.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H

namespace neverd::harness {
class WorkspaceClient;
int runTerminal(WorkspaceClient &client);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINAL_H
