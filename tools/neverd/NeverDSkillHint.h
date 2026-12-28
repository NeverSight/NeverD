//===- NeverDSkillHint.h - Where an update put the AI skill -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The line that tells a user, once after an update, where the command line's
/// AI skill is, and what decides whether a person reads the terminal.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERDSKILLHINT_H
#define NEVERD_TOOLS_NEVERDSKILLHINT_H

namespace neverd::cli {

/// Whether nobody reads standard output, or NEVERD_UPDATE_HEADLESS says so.
bool headless();

/// Whether a person at a terminal gives the input and reads the output.
bool interactiveTerminal();

/// Names the installed skill on standard error in the first interactive run
/// after an update.
void maybeShowUpdatedSkill();

} // namespace neverd::cli

#endif // NEVERD_TOOLS_NEVERDSKILLHINT_H
