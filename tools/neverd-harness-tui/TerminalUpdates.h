//===- TerminalUpdates.h - Installed updater -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALUPDATES_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALUPDATES_H

namespace neverd::harness {
struct TerminalState;
namespace terminal {
int runInstalledUpdate(const TerminalState &state);
} // namespace terminal
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALUPDATES_H
