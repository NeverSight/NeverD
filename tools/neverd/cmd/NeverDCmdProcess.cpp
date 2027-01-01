//===- NeverDCmdProcess.cpp - Explicit process workload routing ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "../../../lib/sdk/capi/ProcessReportStream.h"
#include "../NeverDCLI.h"

#include "neverd/emulation/ProcessCLIStrings.h"
#include "neverd/emulation/ProcessReportFields.h"
#include "neverd/emulation/ProcessSession.h"

#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cstdio>
#include <memory>

namespace neverd::cli {
namespace {
// Hex-encoded Linux file catalogues can exceed a host's argv limit.
// Bound the bytes before passing the NUL-terminated options to the SDK.
llvm::Expected<std::string> readProcessOptions() {
  if (auto EC = llvm::sys::ChangeStdinToBinary())
    return llvm::createStringError(EC, "cannot open process options on stdin");
  std::array<char, 8192> Buffer;
  std::string Body;
  while (const auto N = std::fread(Buffer.data(), 1, Buffer.size(), stdin)) {
    if (N > emulation::process_report::JSONLimit - Body.size())
      return llvm::createStringError("process options exceed the JSON limit");
    if (llvm::StringRef(Buffer.data(), N).contains('\0'))
      return llvm::createStringError("process options contain a NUL byte");
    Body.append(Buffer.data(), N);
  }
  if (std::ferror(stdin))
    return llvm::createStringError("cannot read process options from stdin");
  if (Body.empty())
    return llvm::createStringError("empty process options on stdin");
  return Body;
}
} // namespace

int runEmulateProcess() {
  namespace field = emulation::process_report;
  std::string Input;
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
    // The SDK receives a NUL-terminated string, not a counted buffer.
    if (File->getBufferSize() > field::JSONLimit) {
      llvm::WithColor::error() << field::TooLarge << '\n';
      return process_cli::Error;
    }
    if (File->getBuffer().contains('\0')) {
      llvm::WithColor::error() << "embedded NUL in --options-file\n";
      return process_cli::Error;
    }
    Options = File->getBufferStart();
  } else if (ProcessOptions.getValue() == "-") {
    auto Read = readProcessOptions();
    if (!Read) {
      llvm::WithColor::error() << llvm::toString(Read.takeError()) << '\n';
      return process_cli::Error;
    }
    Input = std::move(*Read);
    Options = Input.c_str();
  }
  auto Session = neverd_session_create();
  if (!Session) {
    llvm::WithColor::error() << field::SessionFailed << '\n';
    return process_cli::Error;
  }
  SessionGuard Guard(Session);
  int Result = process_cli::Error;
  auto Publish = [&](const sdk::ProcessReportView &Report) {
    using emulation::ProcessStopReason;
    int Status = process_cli::Incomplete;
    if (Report.Stop == ProcessStopReason::Returned)
      Status = process_cli::Success;
    else if (Report.Stop == ProcessStopReason::Exited) {
      if (!Report.ExitStatus) {
        llvm::WithColor::error() << field::InvalidReport << '\n';
        return;
      }
      Status = *Report.ExitStatus == 0 ? process_cli::Success
                                       : process_cli::GuestFailure;
    }
    if (writeCommandOutput(OutputFile, [&](llvm::raw_ostream &Out) {
          if (!Report.WriteJSON(Out))
            return false;
          Out << '\n';
          return true;
        }))
      Result = Status;
  };
  if (!sdk::withProcessReport(Session, ProcessInput.c_str(),
                              ProcessProfile.c_str(), Options, Publish)) {
    llvm::WithColor::error() << takeLastError(Session) << '\n';
    return process_cli::Error;
  }
  return Result;
}
} // namespace neverd::cli
