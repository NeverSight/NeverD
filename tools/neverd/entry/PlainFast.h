//===- PlainFast.h - The fast route of a plain input -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// `fast-decompile FILE [-o OUTPUT]` of a file that has no project, without
/// a session: the image and its debug information are loaded, its functions
/// listed and the route's text written as a session does it, by the same
/// functions, with nothing made ready for another command.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_ENTRY_PLAINFAST_H
#define NEVERD_TOOLS_ENTRY_PLAINFAST_H

namespace neverd::cli {

/// Whether the arguments ask for what runPlainFast() does. Everything else is
/// the whole command line's: another command or option, an input of a format
/// that needs more to be read than its own header, an input a project
/// belongs to, and an input that cannot be read, which the whole command
/// line says. Nothing has been written, and nothing the program was given
/// has changed.
bool readsPlainly(int Argc, char *const Argv[]);

/// Runs the command of arguments that readsPlainly() took. Its output is the
/// whole command line's; so is its exit status, which it returns.
int runPlainFast(int Argc, char *Argv[]);

} // namespace neverd::cli

#endif // NEVERD_TOOLS_ENTRY_PLAINFAST_H
