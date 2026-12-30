//===- NeverDRunText.cpp - What a command says of its run -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDRunText.h"

#include "neverd/Common.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/Twine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/WithColor.h"

#include <cstdlib>

using namespace llvm;

namespace neverd::cli {
namespace {

/// Standard error has no buffer: a line given to it whole is one write.
void writeLine(const Twine &Line) {
  errs() << Line.str();
  errs().flush();
}

// LLVM's default reaction to a failed allocation is "LLVM ERROR: out of memory"
// plus a symbol-less stack trace, which reads like an LLVM bug and tells the
// user nothing about what to do.  Name the levers that lower lift memory.  LLVM
// requires a bad-allocation handler not to allocate and not to return, so keep
// this to raw diagnostic writes and terminate immediately afterwards.
void reportOutOfMemory(void *, const char *Reason, bool) {
  errs()
      << "error: out of memory: " << (Reason ? Reason : "allocation failed")
      << "\n"
         "  Large binaries retain more IR, and concurrent LLVM emission\n"
         "  adds one working set per worker thread.  To lower the peak:\n"
         "    * NEVERD_THREADS=1 (or 2) to shrink the concurrent working set\n"
         "    * --max-func=N to lift only the first N functions\n"
         "    * --no-opt to skip the LLVM optimization pipeline\n";
  if constexpr (sizeof(void *) == 4)
    errs() << "  This is a 32-bit build; its address space caps usable memory\n"
              "  at 2-4 GB regardless of how much RAM the machine has.  A\n"
              "  64-bit build is the real fix for multi-megabyte inputs.\n";
  errs().flush();
  std::_Exit(1);
}

} // namespace

void sayLoading(const std::filesystem::path &Input) {
  writeLine("Loading " + pathToUTF8(Input.filename()) + "...\n");
}

void showLoadProgress(void *Context, const char *Phase, unsigned long long Done,
                      unsigned long long Total, const char *Detail) {
  if (!Phase)
    return;
  const auto Write = [&](const Twine &Text) {
    if (Context)
      static_cast<std::string *>(Context)->append(Text.str());
    else
      writeLine(Text);
  };
  const StringRef Name(Phase);
  if (Name == "debug" && Total > 0) {
    std::string Line =
        ("\rLoading debug symbols " + Twine(Done) + "/" + Twine(Total)).str();
    if (Detail && Detail[0])
      Line += (" (" + Twine(Detail) + ")").str();
    // Covers what a longer line before it leaves.
    Write(Line + "                    ");
  } else if (Name == "ready") {
    Write("\rLoaded                          \n");
  } else if (Name == "image" && Done == 0) {
    Write("Reading image...\n");
  }
}

void printRunHeading(StringRef Command, const std::filesystem::path &Input,
                     StringRef Arch, ArrayRef<NamesSource> Names) {
  raw_ostream &OS = outs();
  OS << "=== " << ProjectName << " v" << VersionString << " (" << Command
     << ") ===\n";
  OS << "File:  " << pathToUTF8(Input.filename()) << "\n";
  OS << "Arch:  " << Arch << "\n";
  // A MAP read beside a PDB or DWARF follows it.
  for (const NamesSource &Source : Names)
    OS << (&Source == Names.begin() ? "Debug: " : ", ") << Source.Kind << " ("
       << Source.FileName << ")";
  if (!Names.empty())
    OS << "\n";
}

void installOutOfMemoryReport() {
  install_bad_alloc_error_handler(reportOutOfMemory);
}

void FastTextOutput::open() {
  if (OS || Failure)
    return;
  OS.emplace(Path, Failure);
  if (Failure)
    OS.reset();
}

void FastTextOutput::write(void *Text, const char *Bytes, std::size_t Size) {
  FastTextOutput &To = *static_cast<FastTextOutput *>(Text);
  if (To.Path.empty()) {
    outs().write(Bytes, Size);
    return;
  }
  To.open();
  if (To.OS)
    To.OS->write(Bytes, Size);
}

int FastTextOutput::writeFunction(StringRef Page) {
  write(this, Page.data(), Page.size());
  return finish();
}

int FastTextOutput::finish() {
  if (Path.empty())
    return 0;
  open();
  if (Failure) {
    WithColor::error() << "cannot open: " << Failure.message() << "\n";
    return 1;
  }
  OS->close();
  if (const std::error_code Written = OS->error()) {
    OS->clear_error();
    WithColor::error() << "cannot write: " << Written.message() << "\n";
    return 1;
  }
  outs() << "Pseudocode written to " << Path << "\n";
  return 0;
}

} // namespace neverd::cli
