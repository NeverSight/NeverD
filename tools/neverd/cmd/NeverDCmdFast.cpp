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

#include "../NeverDCLI.h"

#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <system_error>

using namespace llvm;

namespace neverd::cli {

int runFastDecompile(neverd_session_t Sess, const char *Source) {
  if (!Source && ExportFunc.empty()) {
    Source = neverd_fast_decompile(Sess);
  } else if (!Source) {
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
