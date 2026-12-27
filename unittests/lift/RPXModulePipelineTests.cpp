//===- RPXModulePipelineTests.cpp - Wii U modules to C and LLVM IR --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C and the LLVM IR of a Wii U module's functions: a call by the
/// linker's stub, one straight to an import and one through a jump the
/// loader writes are each a call of the import, and no import has a body.
//===----------------------------------------------------------------------===//

#include "../loader/RPXModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/loader/RPX/RPXLoader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <string>

using namespace neverd;
using namespace neverd::rpx_test;

namespace {

llvm::Expected<BinaryImage> load(const TestModule &M) {
  const Bytes File = M.file();
  return RPXLoader().loadBuffer(
      {llvm::StringRef(reinterpret_cast<const char *>(File.data()),
                       File.size()),
       "app.rpx"});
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

/// The LLVM IR of \p Img is valid, and declares what the module imports.
void checkLLVM(const BinaryImage &Img) {
  llvm::LLVMContext Context;
  const PipelineResult Result = run(Img, Context, /*ToLLVM=*/true);
  ASSERT_NE(Result.LlvmModule, nullptr);
  EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
  EXPECT_TRUE(Result.LlvmModule->getDataLayout().isBigEndian());
  for (const char *Name : {"report", "finish"}) {
    const llvm::Function *F = Result.LlvmModule->getFunction(Name);
    ASSERT_NE(F, nullptr) << Name;
    EXPECT_TRUE(F->isDeclaration()) << Name;
    EXPECT_FALSE(F->use_empty()) << Name;
  }
}

/// The body in \p Text of the function at the address \p At spells.
llvm::StringRef bodyOf(llvm::StringRef Text, llvm::StringRef At) {
  const llvm::StringRef Body =
      Text.split(("/* neverd.entry: " + At + " */\n").str()).second;
  return Body.take_front(Body.find("\n}\n"));
}

size_t bodies(llvm::StringRef Text) { return Text.count("neverd.entry: "); }

TEST(RPXPipeline, CallsWhatTheModuleImports) {
  llvm::Expected<BinaryImage> Img = load(program());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const std::string Text = source(*Img);
  // The entry, a function it calls and the linker's stub.
  EXPECT_EQ(bodies(Text), 3u) << Text;
  const llvm::StringRef Start = bodyOf(Text, "0x2000000");
  EXPECT_NE(Start.find("= twice(arg0);"), llvm::StringRef::npos) << Text;
  EXPECT_NE(Start.find("report("), llvm::StringRef::npos) << Text;
  EXPECT_NE(Start.find("return (int32_t)finish("), llvm::StringRef::npos)
      << Text;
  EXPECT_NE(Start.find("neverd_data_counter"), llvm::StringRef::npos) << Text;
  EXPECT_NE(bodyOf(Text, "0x2000038").find("return (int32_t)report();"),
            llvm::StringRef::npos)
      << Text;
  checkLLVM(*Img);
}

TEST(RPXPipeline, CallsWhatIsFar) {
  llvm::Expected<BinaryImage> Img = load(farProgram());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const std::string Text = source(*Img);
  // Those three, the section far behind them, and three jumps: two before
  // the code, to the import and to that section, and one behind it.
  EXPECT_EQ(bodies(Text), 7u) << Text;
  const llvm::StringRef Start = bodyOf(Text, "0x2000000");
  EXPECT_NE(Start.find("sub_1FFFFF0(arg0);"), llvm::StringRef::npos) << Text;
  EXPECT_NE(Start.find("return (int32_t)finish("), llvm::StringRef::npos)
      << Text;
  EXPECT_NE(bodyOf(Text, "0x1FFFFF0").find("return far(arg0);"),
            llvm::StringRef::npos)
      << Text;
  EXPECT_NE(bodyOf(Text, "0x4800000").find("return (int32_t)finish("),
            llvm::StringRef::npos)
      << Text;
  EXPECT_NE(bodyOf(Text, "0x4800140").find("return twice(arg0);"),
            llvm::StringRef::npos)
      << Text;
  checkLLVM(*Img);
}

} // namespace
