//===- PlainFast.h - The fast route of a plain input -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Handles `fast-decompile FILE [-o OUTPUT]` for a file without a project.
/// An ELF input can also select a listed address with `--func 0xADDRESS`.
/// The entry shares a session's image loading, debug information, function
/// discovery and text output without preparing for another command.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_ENTRY_PLAINFAST_H
#define NEVERD_TOOLS_ENTRY_PLAINFAST_H

#include <optional>

namespace neverd::cli {

/// Whether the arguments ask for what runPlainFast() does. Everything else is
/// the whole command line's: another command or option, an input of a format
/// that needs more to be read than its own header, an input a project
/// belongs to, and an input that cannot be read, which the whole command
/// line says. Nothing has been written, and nothing the program was given
/// has changed.
bool readsPlainly(int Argc, char *const Argv[]);

/// A selected address may still need a session to create an entry or
/// diagnose a selection. Return nothing without writing any output then.
std::optional<int> runPlainFast(int Argc, char *Argv[]);

} // namespace neverd::cli

#endif // NEVERD_TOOLS_ENTRY_PLAINFAST_H
