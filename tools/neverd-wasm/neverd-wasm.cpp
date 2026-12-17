//===- neverd-wasm.cpp - C of a WebAssembly module ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// neverd-wasm: the C of a WebAssembly module, with a note for each
/// function it leaves out.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Limits.h"
#include "neverd/pipeline/WasmRecovery.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

namespace {
llvm::cl::opt<std::string> Input(llvm::cl::Positional, llvm::cl::Required,
                                 llvm::cl::desc("<module.wasm>"));
llvm::cl::opt<std::string> Output("o", llvm::cl::init("-"),
                                  llvm::cl::desc("C output path"));

/// \p Text with the comment terminator it might hold broken.
std::string commented(std::string Text) {
  for (size_t At = Text.find("*/"); At != std::string::npos;
       At = Text.find("*/", At))
    Text.replace(At, 2, "* /");
  return Text;
}
} // namespace

int main(int argc, char **argv) {
  llvm::InitLLVM X(argc, argv);
  llvm::cl::ParseCommandLineOptions(
      argc, argv, "neverd-wasm: decompile a WebAssembly module to C\n");
  auto Buffer = llvm::MemoryBuffer::getFile(Input, /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer) {
    llvm::errs() << "neverd-wasm: " << Input << ": "
                 << Buffer.getError().message() << "\n";
    return 1;
  }
  if ((*Buffer)->getBufferSize() >
      neverd::limits::loader::kMaxWasmModuleBytes) {
    llvm::errs() << "neverd-wasm: " << Input
                 << ": larger than the module size neverd-wasm reads\n";
    return 1;
  }
  auto Result = neverd::recoverWasmSource(
      llvm::arrayRefFromStringRef((*Buffer)->getBuffer()));
  if (!Result) {
    llvm::errs() << "neverd-wasm: " << Input << ": "
                 << llvm::toString(Result.takeError()) << "\n";
    return 1;
  }
  // Each function the C leaves out, and why, at the unit's head.
  std::string Notes;
  for (const auto &F : Result->Functions)
    if (!F.Refusal.empty())
      Notes += "/* neverd.not-decompiled: " + commented(F.Name) +
               " (function " + std::to_string(F.Index) +
               ", code at file offset 0x" + llvm::utohexstr(F.CodeOffset) +
               "): " + commented(F.Refusal) + " */\n";
  if (!Notes.empty())
    Notes += "\n";
  std::error_code Error;
  llvm::raw_fd_ostream Out(Output, Error, llvm::sys::fs::OF_None);
  if (Error) {
    llvm::errs() << "neverd-wasm: " << Output << ": " << Error.message()
                 << "\n";
    return 1;
  }
  Out << Notes << Result->Source;
  return 0;
}
