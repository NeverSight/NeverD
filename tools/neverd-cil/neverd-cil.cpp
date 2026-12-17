//===- neverd-cil.cpp - C of a CLI assembly -------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// neverd-cil: the C of the methods a CLI assembly (a .NET DLL or EXE)
/// defines, with a note for each method it leaves out.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Limits.h"
#include "neverd/pipeline/CILRecovery.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

namespace {
llvm::cl::opt<std::string> Input(llvm::cl::Positional, llvm::cl::Required,
                                 llvm::cl::desc("<assembly.dll>"));
llvm::cl::opt<std::string> Output("o", llvm::cl::init("-"),
                                  llvm::cl::desc("C output path"));
llvm::cl::list<std::string> ReferenceDirectories(
    "reference",
    llvm::cl::desc("A directory of the assemblies the input references, as "
                   "Name.dll: they say what another assembly's enums and "
                   "classes are (repeatable)"),
    llvm::cl::value_desc("dir"));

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
      argc, argv, "neverd-cil: decompile the methods of a CLI assembly to C\n");
  auto Buffer = llvm::MemoryBuffer::getFile(Input, /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer) {
    llvm::errs() << "neverd-cil: " << Input << ": "
                 << Buffer.getError().message() << "\n";
    return 1;
  }
  if ((*Buffer)->getBufferSize() >
      neverd::limits::loader::kMaxCILAssemblyBytes) {
    llvm::errs() << "neverd-cil: " << Input
                 << ": larger than the assembly size neverd-cil reads\n";
    return 1;
  }
  const std::vector<std::filesystem::path> Directories(
      ReferenceDirectories.begin(), ReferenceDirectories.end());
  auto Result = neverd::recoverCILSource(
      llvm::arrayRefFromStringRef((*Buffer)->getBuffer()), Directories);
  if (!Result) {
    llvm::errs() << "neverd-cil: " << Input << ": "
                 << llvm::toString(Result.takeError()) << "\n";
    return 1;
  }
  // Each method with CIL the C leaves out, and why, at the unit's head.
  std::string Notes;
  for (const auto &M : Result->Methods)
    if (!M.Refusal.empty())
      Notes += "/* neverd.not-decompiled: " + commented(M.Name) + " (" +
               commented(M.FullName) + ", token 0x" +
               llvm::utohexstr(0x06000000u | M.Row, false, 8) +
               "): " + commented(M.Refusal) + " */\n";
  if (!Notes.empty())
    Notes += "\n";
  std::error_code Error;
  llvm::raw_fd_ostream Out(Output, Error, llvm::sys::fs::OF_None);
  if (Error) {
    llvm::errs() << "neverd-cil: " << Output << ": " << Error.message() << "\n";
    return 1;
  }
  Out << Notes << Result->Source;
  return 0;
}
