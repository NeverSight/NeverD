//===- X64ArgumentPushTests.cpp - Counted stack arguments ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the loop proof and run both source routes against the original
/// x86-64 object, including the surrounding loop's stack adjustment.
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
using namespace neverd;

class X64ArgumentPushesTest : public NeverDLiftTest {
protected:
  fs::path Object;
  void SetUp() override {
    NeverDLiftTest::SetUp();
    if (!hasCrossTargetClang())
      GTEST_SKIP() << "cross-target Clang is unavailable";
    Object = tmpFile("pushes.o");
    const auto S = fs::path(TEST_SOURCE_DIR) / "x86_64/test_argument_pushes.S";
    const auto Built =
        exec(NEVERD_TEST_CLANG, {"-target", "x86_64-linux-gnu", "-c",
                                 S.string(), "-o", Object.string()});
    ASSERT_TRUE(Built.ok()) << Built.err;
  }
};

TEST_F(X64ArgumentPushesTest, RequiresOneCountdownAndOneEntry) {
  auto Image = loadBinary(Object.string());
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto *Entry = Image->findSymbol("copy_words");
  ASSERT_NE(Entry, nullptr);
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Image->Arch, Image->Mode));
  CFGBuilder Builder;
  const auto Low = Builder.build(*Image, Decode, Entry->Addr, Entry->Name);
  auto Loop =
      llvm::find_if(Low.Blocks, [](const auto &B) { return B.hasSucc(B.Id); });
  ASSERT_NE(Loop, Low.Blocks.end());
  const auto Id = Loop->Id;
  auto Before = llvm::find_if(Loop->Preds, [&](int P) { return P != Id; });
  auto Exit = llvm::find_if(Loop->Succs, [&](int S) { return S != Id; });
  ASSERT_NE(Before, Loop->Preds.end());
  ASSERT_NE(Exit, Loop->Succs.end());
  ASSERT_GE(Low.Blocks[*Before].Ops.size(), 2u);
  const auto Initial = Low.Blocks[*Before].Ops.size() - 2;
  ASSERT_EQ(Low.Blocks[*Before].Ops[Initial].Opcode, NdOp::COPY);
  const auto &Counter = Low.Blocks[*Before].Ops[Initial].Output;
  auto Dec = llvm::find_if(Loop->Ops,
                           [&](const auto &O) { return O.Output == Counter; });
  ASSERT_NE(Dec, Loop->Ops.end());
  const auto Step = Dec - Loop->Ops.begin();
  ASSERT_EQ(Dec->Opcode, NdOp::INT_SUB);
  const auto Retained = [&](const LowFunc &F) {
    LowToMedConverter Convert;
    auto Med = Convert.convert(F, Arch::X64, BinaryFormat::ELF);
    EXPECT_FALSE(Med.SkippedSSA);
    return llvm::any_of(Med.Blocks, [&](const auto &B) {
      return B.StartAddr == Loop->StartAddr &&
             llvm::is_contained(B.Succs, B.Id);
    });
  };
  EXPECT_FALSE(Retained(Low));
  const auto Reject = [&](auto Change) {
    auto F = Low;
    Change(F);
    EXPECT_TRUE(Retained(F));
  };
  Reject(
      [&](LowFunc &F) { F.Blocks[*Before].Ops[Initial].Inputs[0].Offset = 0; });
  Reject([&](LowFunc &F) {
    F.Blocks[*Before].Ops[Initial].Inputs[0].Offset = limits::kMaxCallArgs + 1;
  });
  Reject([&](LowFunc &F) {
    F.Blocks[*Before].Ops[Initial].Inputs[0] = NdVar::reg(x86reg::RAX, 4);
  });
  Reject([&](LowFunc &F) {
    F.Blocks[*Before].Ops[Initial].Inputs[0] = NdVar::address(5, 4);
  });
  Reject([&](LowFunc &F) { F.Blocks[Id].Ops[Step].Inputs[1].Offset = 2; });
  Reject([&](LowFunc &F) { F.Blocks[Id].Ops[Step + 1].Inputs[1].Offset = 1; });
  Reject([&](LowFunc &F) { F.ModuleAnalysisRoots.insert(Loop->StartAddr); });
  Reject([&](LowFunc &F) {
    F.ModuleAnalysisRoots.insert(F.Blocks[*Exit].StartAddr);
  });
  Reject([&](LowFunc &F) { F.Blocks.front().Succs.push_back(*Exit); });
  Reject([&](LowFunc &F) {
    F.Blocks.front().ExceptionalSuccs.emplace_back(Id, Loop->StartAddr);
  });
  Reject([&](LowFunc &F) { F.Blocks[Id].InstructionBoundaries.clear(); });
  Reject([&](LowFunc &F) {
    for (auto &O : F.Blocks[Id].Ops)
      if (O.Opcode == NdOp::INT_SUB && O.Output == NdVar::reg(x86reg::RSP, 8))
        O.Inputs[1].Offset = 16;
  });
}

TEST_F(X64ArgumentPushesTest, EachPushedWordReachesTheCall) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "the reference object requires x86-64 Linux";
#else
  const auto Driver = tmpFile("driver.c");
  std::ofstream(Driver) << R"C(
#include <stdint.h>
#include <stdio.h>
int64_t copy_words(int64_t);
int main(void) {
  for (int64_t x=1;x<=13;++x)
    printf("%lld\n", (long long)copy_words(x));
}
)C";
  const auto Program = tmpFile("run");
  const auto Execute = [&](const fs::path &Input, const char *Level) {
    auto Built =
        exec(NEVERD_TEST_CLANG, {Level, "-fno-strict-aliasing", Input.string(),
                                 Driver.string(), "-o", Program.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    if (!Built.ok())
      return std::string{};
    const auto Ran = exec(Program.string(), {});
    EXPECT_TRUE(Ran.ok()) << Ran.err;
    return Ran.out;
  };
  const auto Expected = Execute(Object, "-O2");
  ASSERT_FALSE(Expected.empty());
  const auto Source = tmpFile("words.c");
  for (bool LLVMRoute : {false, true})
    for (bool Optimize : {false, true}) {
      SCOPED_TRACE(LLVMRoute ? "LLVM C" : "HighC");
      SCOPED_TRACE(Optimize ? "optimized" : "unoptimized");
      std::vector<std::string> Args = {"decompile", Object.string(), "-o",
                                       Source.string()};
      if (LLVMRoute)
        Args.push_back("--llvm");
      if (!Optimize)
        Args.push_back("--no-opt");
      const auto Decompiled = exec(ndBin(), Args);
      ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
      std::ifstream In(Source);
      const std::string C((std::istreambuf_iterator<char>(In)), {});
      ASSERT_EQ(C.find("neverd.not-decompiled:"), std::string::npos) << C;
      ASSERT_EQ(C.find("__builtin_trap"), std::string::npos) << C;
      for (auto Level : {"-O0", "-O2"})
        EXPECT_EQ(Execute(Source, Level), Expected) << Level << C;
    }
#endif
}
} // namespace
