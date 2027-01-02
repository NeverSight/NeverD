#ifndef NEVERD_TEST_SOURCECALLEXECUTION_H
#define NEVERD_TEST_SOURCECALLEXECUTION_H

#include "gtest/gtest.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

namespace source_call_execution_test {

inline int
compileProgram(llvm::SmallVectorImpl<llvm::StringRef> &Arguments,
               llvm::StringRef Source, llvm::StringRef Binary,
               llvm::ArrayRef<std::optional<llvm::StringRef>> Redirects,
               unsigned Timeout, std::string &Error, bool NeedsCallerFrame) {
  auto Invoke = [&](llvm::ArrayRef<llvm::StringRef> Args) {
    return llvm::sys::ExecuteAndWait(Args.front(), Args, std::nullopt,
                                     Redirects, Timeout, 0, &Error);
  };
  if (NeedsCallerFrame)
    Arguments.push_back("-fno-omit-frame-pointer");
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
  if (NeedsCallerFrame) {
    // Clang's Win64 SEH lowering ignores the depth of __builtin_frame_address.
    // Compile the C being compared with Win64's DWARF frame-chain lowering.
    llvm::SmallString<128> Object(Binary), Driver(Binary);
    Object += ".obj";
    Driver += ".entry.c";
    llvm::FileRemover RemoveObject(Object), RemoveDriver(Driver);
    llvm::SmallVector<llvm::StringRef, 16> Compile(Arguments.begin(),
                                                   Arguments.end());
    Compile.append({"--target=x86_64-w64-windows-gnu", "-fdwarf-exceptions",
                    "-ffreestanding", "-Dmain=neverd_frame_test", "-c", Source,
                    "-o", Object});
    if (int Status = Invoke(Compile))
      return Status;
    // Link with the host's CRT and requested sanitizers. Both x64 stack
    // probe names use the same calling convention and leave RSP unchanged.
    std::error_code EC;
    {
      llvm::raw_fd_ostream Out(Driver, EC);
      if (EC) {
        Error = EC.message();
        return -1;
      }
      Out << "int neverd_frame_test(void);\n"
             "int main(void) { return neverd_frame_test(); }\n";
    }
    Compile.assign(Arguments.begin(), Arguments.end());
    Compile.append({Driver, Object, "-rtlib=compiler-rt", "-Xlinker",
                    "/alternatename:___chkstk_ms=__chkstk", "-o", Binary});
    return Invoke(Compile);
  }
#endif
  Arguments.append({Source, "-o", Binary});
  return Invoke(Arguments);
}

enum class SourceAction { Syntax, Assemble, Execute };

inline void compileSource(const std::string &Source,
                          llvm::ArrayRef<llvm::StringRef> ExtraArguments,
                          SourceAction Action, bool NeedsCallerFrame = false) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  auto Program = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Program)) << "clang is required";
  const std::string Compiler = *Program;
#endif
  llvm::SmallString<128> SourcePath, BinaryPath, ErrorPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-source-call", "c",
                                                  SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-source-call", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-source-call", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(SourcePath, EC);
    ASSERT_FALSE(EC);
    OS << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  // Decompiled C reads and writes scalars through plain pointer casts and is
  // built as it documents: without strict aliasing.
  llvm::SmallVector<llvm::StringRef, 12> Arguments{
      Compiler,
      "-std=c11",
      "-O1",
      "-fno-strict-aliasing",
      "-fno-inline",
      "-fblocks",
      "-Werror=implicit-function-declaration",
      "-Werror=return-type"};
  Arguments.append(ExtraArguments.begin(), ExtraArguments.end());
  // An oracle calls original instructions it has mapped. UBSan's function check
  // reads the eight bytes before a callee, which a fresh mapping need not have.
  if (llvm::is_contained(ExtraArguments,
                         llvm::StringRef("-fsanitize=undefined")))
    Arguments.push_back("-fno-sanitize=function");
  if (Action == SourceAction::Syntax)
    Arguments.push_back("-fsyntax-only");
  else if (Action == SourceAction::Assemble)
    Arguments.push_back("-c");
  std::string Error;
  const int Compiled = compileProgram(Arguments, SourcePath, BinaryPath,
                                      Redirects, 30, Error, NeedsCallerFrame);
  const auto ReadErrors = [&] {
    auto Buffer = llvm::MemoryBuffer::getFile(ErrorPath);
    return Buffer ? (*Buffer)->getBuffer().str() : std::string{};
  };
  ASSERT_EQ(Compiled, 0) << Error << ReadErrors() << '\n' << Source;
  if (Action != SourceAction::Execute)
    return;
  const int Ran = llvm::sys::ExecuteAndWait(
      BinaryPath, {BinaryPath}, std::nullopt, Redirects, 30, 0, &Error);
  ASSERT_EQ(Ran, 0) << Error << ReadErrors() << '\n' << Source;
}

inline void compileAndRun(const std::string &Source,
                          llvm::ArrayRef<llvm::StringRef> ExtraArguments = {},
                          bool NeedsCallerFrame = false) {
  compileSource(Source, ExtraArguments, SourceAction::Execute,
                NeedsCallerFrame);
}

/// Builds and runs \p Source, C translated from Go, with the Go routines of
/// NeverD's C support library in \p SupportDir (resources/c-support), which
/// such C calls: a call through a func value hands its callee the closure
/// context. The directory is the caller's to pass: an inline function that
/// read a macro would take whichever translation unit's spelling the linker
/// kept.
inline void compileAndRunGo(const std::string &Source,
                            llvm::StringRef SupportDir) {
  const std::string Routines = (SupportDir + "/neverd_go.c").str();
  llvm::SmallVector<llvm::StringRef, 2> Arguments{Routines};
#if !defined(_WIN32)
  Arguments.push_back("-pthread");
#endif
  compileAndRun(Source, Arguments);
}

inline void checkSyntax(const std::string &Source,
                        llvm::ArrayRef<llvm::StringRef> ExtraArguments = {}) {
  compileSource(Source, ExtraArguments, SourceAction::Syntax);
}

// -fsyntax-only does not validate the operands of extended assembly. Build
// the object without ever linking or executing the guest instructions.
inline void checkAssembly(const std::string &Source,
                          llvm::ArrayRef<llvm::StringRef> ExtraArguments) {
  compileSource(Source, ExtraArguments, SourceAction::Assemble);
}

static inline void checkPosixSyntax(const std::string &Source) {
#ifdef NEVERD_TEST_LINUX_X64_SYSROOT
  checkSyntax(Source, {"--target=x86_64-linux-gnu",
                       "--sysroot=" NEVERD_TEST_LINUX_X64_SYSROOT});
#else
  checkSyntax(Source);
#endif
}

} // namespace source_call_execution_test
#endif
