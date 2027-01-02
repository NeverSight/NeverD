//===- NeverDEntry.cpp - The command line's light entry -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The `neverd` program where programs are ELF files. It reads a plain input
/// for `fast-decompile` and simple native tables for `objdump`. For other
/// commands it becomes the whole command line beside it.
///
/// The whole command line starts the engine library, for which the dynamic
/// linker relocates and initializes megabytes before a command begins. That
/// takes longer than the fast route takes for a small program, and the route
/// needs little of it.
///
//===----------------------------------------------------------------------===//

#include "PlainFast.h"
#include "PlainObject.h"

#include "neverd/support/Parallel.h"
#include "neverd/support/StackSizeMain.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/auxv.h>
#include <unistd.h>

using namespace neverd::cli;

namespace {

/// This program's file, its links resolved. Empty when the system does not
/// say.
std::string ownPath() {
  char Path[PATH_MAX];
  // Without /proc, the path the program was started by names it.
  const char *Named = reinterpret_cast<const char *>(getauxval(AT_EXECFN));
  if (realpath("/proc/self/exe", Path) || (Named && realpath(Named, Path)))
    return Path;
  return {};
}

/// Becomes the whole command line, with the arguments, the environment and
/// the open files this program was given. Returns only when that fails.
int runWholeCommandLine(char *Argv[]) {
  std::string Program = ownPath();
  if (Program.empty()) {
    std::fputs("error: cannot find the directory of this program\n", stderr);
    return EXIT_FAILURE;
  }
  Program.resize(Program.rfind('/') + 1);
  Program += NEVERD_WHOLE_CLI;
  execv(Program.c_str(), Argv);
  std::fprintf(stderr, "error: cannot run %s: %s\n", Program.c_str(),
               std::strerror(errno));
  return EXIT_FAILURE;
}

int runPlainCommand(int Argc, char *Argv[]) {
  const auto Status = isObjectDump(Argc, Argv) ? runPlainObject(Argc, Argv)
                                               : runPlainFast(Argc, Argv);
  if (Status)
    return *Status;
  return runWholeCommandLine(Argv);
}

} // namespace

int main(int Argc, char *Argv[]) {
  if (!isObjectDump(Argc, Argv) && !readsPlainly(Argc, Argv))
    return runWholeCommandLine(Argv);
  // The program's first thread runs it where it can: a thread in its place
  // would start on another core, which knows nothing yet.
  struct Arguments {
    int Count;
    char **Values;
    int Status = 1;
  } Given{Argc, Argv};
  const auto Run = [](void *Context) {
    Arguments &Given = *static_cast<Arguments *>(Context);
    Given.Status = runPlainCommand(Given.Count, Given.Values);
  };
  if (neverd::runOnNewStack(neverd::kDecompilerMainStackSize, Run, &Given))
    return Given.Status;
  return neverd::runWithLargeStack(runPlainCommand, Argc, Argv);
}
