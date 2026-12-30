//===- VitaModulePipelineTests.cpp - PlayStation Vita modules to C, LLVM --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C and the LLVM IR of a PlayStation Vita module's functions: a call of
/// a stub, from either instruction set, is a call of what the module imports,
/// and no import has a body. The text does not depend on how the file is
/// stored or on where its linker thought the module would be.
//===----------------------------------------------------------------------===//

#include "../loader/VitaModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/loader/Vita/VitaLoader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <utility>

using namespace neverd;
using namespace neverd::vita_test;

namespace {

BinaryImage load(const Bytes &File) {
  llvm::Expected<BinaryImage> Img = VitaLoader().loadBuffer(
      {llvm::StringRef(reinterpret_cast<const char *>(File.data()),
                       File.size()),
       "eboot.bin"});
  if (Img)
    return std::move(*Img);
  ADD_FAILURE() << llvm::toString(Img.takeError());
  return {};
}

/// Run \p Img through the pipeline to C, or to LLVM IR, with every
/// instruction of every function lifted.
PipelineResult run(const BinaryImage &Img, llvm::LLVMContext &Context,
                   bool ToLLVM) {
  PipelineOptions Options;
  Options.LiftMode = ToLLVM;
  Options.EmitDumpOutput = false;
  PipelineResult Result = Pipeline().run(Img, Context, Options);
  EXPECT_TRUE(Result.Success) << Result.Error;
  for (const auto &Audit : Result.FunctionAudits) {
    EXPECT_TRUE(Audit.UnsupportedInstructions.empty());
    EXPECT_TRUE(Audit.TruncatedPaths.empty());
  }
  return Result;
}

std::string source(const BinaryImage &Img) {
  llvm::LLVMContext Context;
  const PipelineResult Result = run(Img, Context, /*ToLLVM=*/false);
  CEmitterOptions Emit;
  Emit.TheArch = Img.Arch;
  Emit.Format = Img.abiFormat();
  Emit.Image = &Img;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
  return Text;
}

/// The body in \p Text of the function at the address \p At spells.
llvm::StringRef bodyOf(llvm::StringRef Text, llvm::StringRef At) {
  const llvm::StringRef Body =
      Text.split(("/* neverd.entry: " + At + " */\n").str()).second;
  return Body.take_front(Body.find("\n}\n"));
}

TEST(VitaPipeline, CallsWhatTheModuleImports) {
  const std::string Text = source(load(program().file()));
  // The four functions, and none of the stubs or the records behind them.
  EXPECT_EQ(llvm::StringRef(Text).count("neverd.entry: "), 4u) << Text;
  const llvm::StringRef Start = bodyOf(Text, "0x81000000");
  EXPECT_NE(Start.find("sceClibPrintf(\"total %d\\n\", arg0)"),
            llvm::StringRef::npos)
      << Text;
  EXPECT_NE(Start.find("return sample_000000A5(arg0);"), llvm::StringRef::npos)
      << Text;
  const llvm::StringRef Scale = bodyOf(Text, "0x81000030");
  EXPECT_NE(Scale.find("SceKernelStackChkGuard"), llvm::StringRef::npos)
      << Text;
  EXPECT_NE(Scale.find("SceLibKernel_0000ABBA((uint32_t)arg0 * "),
            llvm::StringRef::npos)
      << Text;
  EXPECT_FALSE(bodyOf(Text, "0x8100002C").empty()) << Text;

  EXPECT_EQ(source(load(program().signedFile())), Text);
  EXPECT_EQ(source(load(program().signedFile(/*IsCompressed=*/true))), Text);
}

TEST(VitaPipeline, AStubNameAloneDoesNotProveAFormatString) {
  auto Module = program();
  auto &Imports = Module.Imports.front().Functions;
  std::swap(Imports[0].NID, Imports[1].NID);
  auto Img = load(Module.file());
  ASSERT_EQ(Img.Imports.size(), 2u);
  ASSERT_EQ(Img.findImportStubAt(kPrint), &Img.Imports[0]);
  ASSERT_FALSE(Img.Imports[0].NarrowFormatArgument);
  ASSERT_EQ(Img.Imports[1].NarrowFormatArgument, 0);
  // Give the unknown import the same display name a linker symbol
  // could provide. Only the other stub has a published interface.
  std::swap(Img.Imports[0].Name, Img.Imports[1].Name);
  const std::string Text = source(Img);
  const llvm::StringRef Start = bodyOf(Text, "0x81000000");
  EXPECT_NE(Start.find("sceClibPrintf("), llvm::StringRef::npos) << Text;
  EXPECT_EQ(Start.find("sceClibPrintf(\""), llvm::StringRef::npos) << Text;
  EXPECT_NE(Start.find("&g_81000044_bytes["), llvm::StringRef::npos) << Text;
}

TEST(VitaPipeline, DeclaresTheImportsInLLVM) {
  llvm::LLVMContext Context;
  const PipelineResult Result =
      run(load(program().file()), Context, /*ToLLVM=*/true);
  ASSERT_NE(Result.LlvmModule, nullptr);
  EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
  for (const char *Name : {"sceClibPrintf", "SceLibKernel_0000ABBA"}) {
    const llvm::Function *F = Result.LlvmModule->getFunction(Name);
    ASSERT_NE(F, nullptr) << Name;
    EXPECT_TRUE(F->isDeclaration()) << Name;
    EXPECT_FALSE(F->use_empty()) << Name;
  }
  EXPECT_NE(Result.LlvmModule->getNamedValue("SceKernelStackChkGuard"),
            nullptr);
}

} // namespace
