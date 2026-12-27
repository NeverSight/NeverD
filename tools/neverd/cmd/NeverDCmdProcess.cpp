//===- NeverDCmdProcess.cpp - Explicit process workload routing ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "../NeverDCLI.h"

#include "neverd/emulation/ProcessCLIStrings.h"
#include "neverd/emulation/ProcessReportFields.h"

#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>

namespace neverd::cli {
int runEmulateProcess() {
  namespace field = emulation::process_report;
  const char *Options = ProcessOptions.c_str();
  std::unique_ptr<llvm::MemoryBuffer> File;
  if (ProcessOptionsFile.getNumOccurrences()) {
    if (ProcessOptions.getNumOccurrences()) {
      llvm::WithColor::error() << "choose either --options or --options-file\n";
      return process_cli::Error;
    }
    auto Buffer = llvm::MemoryBuffer::getFile(ProcessOptionsFile);
    if (!Buffer) {
      llvm::WithColor::error()
          << ProcessOptionsFile << ": " << Buffer.getError().message() << '\n';
      return process_cli::Error;
    }
    File = std::move(*Buffer);
    // The C API receives a NUL-terminated string, not a counted buffer.
    if (File->getBufferSize() > field::JSONLimit) {
      llvm::WithColor::error() << field::TooLarge << '\n';
      return process_cli::Error;
    }
    if (File->getBuffer().contains('\0')) {
      llvm::WithColor::error() << "embedded NUL in --options-file\n";
      return process_cli::Error;
    }
    Options = File->getBufferStart();
  }
  auto Session = neverd_session_create();
  if (!Session) {
    llvm::WithColor::error() << field::SessionFailed << '\n';
    return process_cli::Error;
  }
  SessionGuard Guard(Session);
  using Owned = std::unique_ptr<const char, decltype(&neverd_free_string)>;
  Owned Report(neverd_emulate_process_json(Session, ProcessInput.c_str(),
                                           ProcessProfile.c_str(), Options),
               neverd_free_string);
  if (!Report) {
    llvm::WithColor::error() << takeLastError(Session) << '\n';
    return process_cli::Error;
  }
  auto Parsed = llvm::json::parse(Report.get());
  if (!Parsed) {
    llvm::WithColor::error() << field::InvalidReport << ": "
                             << llvm::toString(Parsed.takeError()) << '\n';
    return process_cli::Error;
  }
  const auto *Root = Parsed->getAsObject();
  if (!Root || !Root->getString(field::Stop)) {
    llvm::WithColor::error() << field::InvalidReport << '\n';
    return process_cli::Error;
  }
  int Result = process_cli::Incomplete;
  if (Root->getString(field::Stop) == emulation::process_outcome::Returned)
    Result = process_cli::Success;
  else if (Root->getString(field::Stop) == emulation::process_outcome::Exited) {
    auto Status = Root->getInteger(field::ExitStatus);
    if (!Status) {
      llvm::WithColor::error() << field::InvalidReport << '\n';
      return process_cli::Error;
    }
    Result = *Status == 0 ? process_cli::Success : process_cli::GuestFailure;
  }
  const bool Written =
      writeCommandOutput(OutputFile, [&](llvm::raw_ostream &Out) {
        Out << Report.get() << '\n';
        return true;
      });
  return Written ? Result : process_cli::Error;
}
} // namespace neverd::cli
