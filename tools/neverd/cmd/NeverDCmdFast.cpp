//===- NeverDCmdFast.cpp - Fast decompile command -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Handler of `fast-decompile`: the fast route's pseudocode of one
/// function or the whole image, to standard output or the file `-o` names.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/sdk/capi/FastSessionLoad.h"
#include "../NeverDCLI.h"
#include "../NeverDRunText.h"

#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

namespace neverd::cli {
namespace {

/// The whole image's text, written as the route gives it rather than
/// through one string of the whole text. Nothing reads the session after
/// it, so its image gives up its copy of the file first.
int writeWholeImage(neverd_session_t Sess) {
  FastTextOutput Text(OutputFile.getValue());
  if (sdk::writeFastDecompile(Sess, FastTextOutput::write, &Text,
                              /*ReleaseFileBytes=*/true) < 0) {
    WithColor::error() << "fast decompile failed: " << takeLastError(Sess)
                       << "\n";
    return 1;
  }
  return Text.finish();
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
  const int Status =
      FastTextOutput(OutputFile.getValue()).writeFunction(Source);
  neverd_free_string(Source);
  return Status;
}

} // namespace neverd::cli
