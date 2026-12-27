//===- NeverDCLIOutput.cpp - Command output publication -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Publish a complete CLI result without truncating a previous result.
//===----------------------------------------------------------------------===//

#include "NeverDCLI.h"

#include "neverd/support/AtomicOutput.h"

#include "llvm/Support/Program.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

namespace neverd::cli {

bool writeCommandOutput(StringRef Path,
                        function_ref<bool(raw_ostream &)> Emit) {
  auto Write = [&](raw_fd_ostream &Stream) {
    const bool Complete = Emit(Stream);
    Stream.flush();
    if (!Stream.has_error())
      return Complete;
    WithColor::error() << "cannot write " << (Path.empty() ? "-" : Path) << ": "
                       << Stream.error().message() << '\n';
    Stream.clear_error();
    return false;
  };
  if (Path.empty() || Path == "-") {
    sys::ChangeStdoutToBinary();
    return Write(outs());
  }
  auto File = sys::fs::TempFile::create(Path + ".%%%%%%.tmp");
  if (!File) {
    WithColor::error() << Path << ": " << toString(File.takeError()) << '\n';
    return false;
  }
  bool Complete;
  {
    raw_fd_ostream Stream(File->FD, /*shouldClose=*/false);
    Complete = Write(Stream);
  }
  using namespace neverd::support::atomic_output;
  if (Error E = Complete ? closeAndCommitTemporaryOutput(*File, Path)
                         : discardTemporaryOutput(*File)) {
    WithColor::error() << Path << ": " << toString(std::move(E)) << '\n';
    return false;
  }
  return Complete;
}

bool writeCommandOutput(StringRef Path, StringRef Text) {
  return writeCommandOutput(Path, [&](raw_ostream &OS) {
    OS << Text;
    return true;
  });
}

} // namespace neverd::cli
