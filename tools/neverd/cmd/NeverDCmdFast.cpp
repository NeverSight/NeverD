//===- NeverDCmdFast.cpp - Fast decompile command -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Handler of `fast-decompile`: the fast route's pseudocode of the whole
/// image, to standard output or the file `-o` names.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/sdk/capi/FastSessionLoad.h"
#include "../NeverDCLI.h"

#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
#include <string>
#include <system_error>

using namespace llvm;

namespace neverd::cli {
namespace {

/// The file `-o` names, opened when the route gives its first bytes. The
/// route gives them once it has read every function, so a read that fails
/// leaves an existing file as it was.
struct OutputFileAtFirstWrite {
  std::string Path;
  std::optional<raw_fd_ostream> OS;
  std::error_code Failure;

  void open() {
    if (OS || Failure)
      return;
    OS.emplace(Path, Failure);
    if (Failure)
      OS.reset();
  }
};

void writeToOutputFile(void *Context, const char *Bytes, size_t Size) {
  auto &File = *static_cast<OutputFileAtFirstWrite *>(Context);
  File.open();
  if (File.OS)
    File.OS->write(Bytes, Size);
}

void writeToStandardOutput(void *, const char *Bytes, size_t Size) {
  outs().write(Bytes, Size);
}

/// The whole image's text, written as the route gives it rather than
/// through one string of the whole text. Nothing reads the session after
/// it, so its image gives up its copy of the file first.
int writeWholeImage(neverd_session_t Sess) {
  OutputFileAtFirstWrite File{OutputFile.getValue(), std::nullopt, {}};
  const bool ToFile = !OutputFile.empty();
  if (sdk::writeFastDecompile(
          Sess, ToFile ? writeToOutputFile : writeToStandardOutput, &File,
          /*ReleaseFileBytes=*/true) < 0) {
    WithColor::error() << "fast decompile failed: " << takeLastError(Sess)
                       << "\n";
    return 1;
  }
  if (!ToFile)
    return 0;
  File.open();
  if (File.Failure) {
    WithColor::error() << "cannot open: " << File.Failure.message() << "\n";
    return 1;
  }
  File.OS->close();
  if (const std::error_code Failure = File.OS->error()) {
    File.OS->clear_error();
    WithColor::error() << "cannot write: " << Failure.message() << "\n";
    return 1;
  }
  outs() << "Pseudocode written to " << OutputFile.getValue() << "\n";
  return 0;
}

} // namespace

int runFastDecompile(neverd_session_t Sess, const char *Source) {
  if (!Source && ExportFunc.empty())
    return writeWholeImage(Sess);
  if (!Source) {
    if (neverd_session_discover_functions(Sess) < 0) {
      WithColor::error() << "function discovery failed: " << takeLastError(Sess)
                         << "\n";
      return 1;
    }
    const auto Entry = resolveDecompileEntry(Sess, ExportFunc.getValue());
    if (!Entry) {
      WithColor::error() << "function not found: " << ExportFunc.getValue()
                         << "\n";
      return 1;
    }
    // An address the user names is an entry, listed or not, as it is for
    // `decompile`.  The route reads listed entries, so the session takes an
    // unlisted one as a function the user made; nothing saves that edit.
    if (neverd_func_find_by_addr(Sess, *Entry) < 0 &&
        neverd_func_create(Sess, *Entry) != 0) {
      WithColor::error() << "fast decompile failed: " << takeLastError(Sess)
                         << "\n";
      return 1;
    }
    Source = neverd_fast_decompile_function(Sess, *Entry);
  }
  if (!Source) {
    WithColor::error() << "fast decompile failed: " << takeLastError(Sess)
                       << "\n";
    return 1;
  }
  int Status = 0;
  if (!OutputFile.empty()) {
    std::error_code EC;
    raw_fd_ostream OS(OutputFile, EC);
    if (EC) {
      WithColor::error() << "cannot open: " << EC.message() << "\n";
      Status = 1;
    } else {
      OS << Source;
      outs() << "Pseudocode written to " << OutputFile.getValue() << "\n";
    }
  } else {
    outs() << Source;
  }
  neverd_free_string(Source);
  return Status;
}

} // namespace neverd::cli
