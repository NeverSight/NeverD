//===- X64GoClockTests.cpp - Go calls on a selected stack ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check vDSO slot identity, stack selection and physical CALL writes.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedCallReturnReads.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/Program.h"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

class X64GoClockTest : public NeverDLiftTest {
protected:
  BinaryImage Image;
  LowFunc Low;
  std::vector<std::pair<size_t, size_t>> Calls;

  void SetUp() override {
    NeverDLiftTest::SetUp();
    if (!hasCrossTargetClang() || !llvm::sys::findProgramByName("ld.lld"))
      GTEST_SKIP() << "x86-64 Clang and ELF LLD are required";
    const auto Input = fs::path(TEST_SOURCE_DIR) / "x86_64/test_go_clock.S";
    const auto ELF = tmpFile("clock");
    const auto Built =
        exec(NEVERD_TEST_CLANG,
             {"-target", "x86_64-linux-gnu", "-nostdlib", "-static",
              "-fuse-ld=lld", Input.string(), "-o", ELF.string()});
    ASSERT_TRUE(Built.ok()) << Built.err;
    auto Loaded = loadBinary(ELF.string());
    ASSERT_TRUE(static_cast<bool>(Loaded))
        << llvm::toString(Loaded.takeError());
    Image = std::move(*Loaded);
    const auto *Symbol = Image.findSymbol("runtime.nanotime1");
    ASSERT_NE(Symbol, nullptr);
    GoModuleInfo Module;
    Module.PclnTabMagic = 0xfffffffb;
    Module.PtrSize = 8;
    Module.StackArguments = true;
    Module.GoCode = {{Symbol->Addr, Symbol->Addr + Symbol->Size}};
    Module.FrameArguments = {{Symbol->Addr, 8}};
    Image.ExceptionMetadata.GoModule = std::move(Module);
    Decoder Decode;
    ASSERT_TRUE(Decode.init(Image));
    CFGBuilder Builder;
    Low = Builder.build(Image, Decode, Symbol->Addr, Symbol->Name);
    for (const auto &[I, B] : llvm::enumerate(Low.Blocks))
      for (const auto &[J, Op] : llvm::enumerate(B.Ops))
        if (Op.Opcode == NdOp::INDIR_CALL)
          Calls.emplace_back(I, J);
    ASSERT_EQ(Calls.size(), 2u);
  }

  bool platform(size_t Index) const {
    auto [I, J] = Calls[Index];
    return goAssemblyCallsPlatformCode(Image, Low.Entry, Low.Blocks, I, J);
  }

  MedFunc lower() {
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    return Converter.convert(Low, Image.Arch, Image.abiFormat());
  }
};

TEST_F(X64GoClockTest, AClockNameDoesNotAuthenticateAnIndirectCall) {
  for (size_t I : {0u, 1u}) {
    EXPECT_TRUE(platform(I));
    auto [B, J] = Calls[I];
    auto &Target = Low.Blocks[B].Ops[J].Inputs[0];
    const auto Saved = Target;
    Target.Size = 4;
    EXPECT_FALSE(platform(I));
    Target = Saved;
  }
  auto &Bytes = Image.ExceptionMetadata.GoModule->FrameArguments.front().Bytes;
  Bytes = 12;
  EXPECT_FALSE(platform(0));
  Bytes = 8;
  const auto *Data = Image.getDataSection();
  ASSERT_NE(Data, nullptr);
  // Swapping the two registered slots preserves two well-formed records
  // but changes which register must carry the time buffer.
  const auto Wall = Data->VA + 6 * 8;
  const auto Clock = Data->VA + 10 * 8;
  const auto SwapSlots = [&] {
    uint8_t A[8], B[8];
    ASSERT_NE(Image.readVA(Wall, 8), nullptr);
    ASSERT_NE(Image.readVA(Clock, 8), nullptr);
    std::memcpy(A, Image.readVA(Wall, 8), 8);
    std::memcpy(B, Image.readVA(Clock, 8), 8);
    ASSERT_TRUE(Image.writeVA(Clock, A, 8));
    ASSERT_TRUE(Image.writeVA(Wall, B, 8));
  };
  SwapSlots();
  EXPECT_FALSE(platform(0));
  EXPECT_FALSE(platform(1));
  SwapSlots();
  ASSERT_TRUE(platform(0));
  const uint8_t BadHash = 0;
  ASSERT_TRUE(Image.writeVA(Data->VA + 5 * 8, &BadHash, 1));
  EXPECT_FALSE(platform(0));
  EXPECT_FALSE(platform(1));
}

TEST_F(X64GoClockTest, WritesTheNextPCOnTheSelectedStack) {
  auto Func = lower();
  std::string Reason;
  auto Validate = [&] {
    return validateSourceCallReturnReads(Func, Image, Reason,
                                         sourceCallReturnReadWork(Func), &Low);
  };
  ASSERT_FALSE(Validate());
  ASSERT_TRUE(preserveSourceCallReturnWrites(
      Func, Image, Reason, sourceCallReturnReadWork(Func), &Low))
      << Reason;
  ASSERT_TRUE(Validate()) << Reason;
  EXPECT_GE(Func.FrameSize, 24 + 16 + 15 + 8);
  unsigned Count = 0;
  for (auto &Block : Func.Blocks) {
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const auto &Call = Block.Ops[I];
      if (Call.Opcode != NdOp::INDIR_CALL)
        continue;
      ++Count;
      ASSERT_GE(I, 2u);
      auto &Sub = Block.Ops[I - 2];
      auto &Store = Block.Ops[I - 1];
      ASSERT_EQ(Sub.Opcode, NdOp::INT_SUB);
      ASSERT_EQ(Sub.Inputs[0].Kind, MedVar::Reg);
      EXPECT_EQ(Sub.Inputs[0].RegOff, x86reg::RSP);
      EXPECT_EQ(Sub.Inputs[1].ConstVal, 8u);
      ASSERT_EQ(Store.Opcode, NdOp::STORE);
      ASSERT_EQ(Store.Inputs[0], Sub.Output);
      EXPECT_EQ(Store.Inputs[1].ConstVal, Call.Addr + 2);
      Store.Inputs[1].ConstVal ^= 1;
      EXPECT_FALSE(Validate());
      Store.Inputs[1].ConstVal ^= 1;
      ++Sub.Inputs[0].SSAVer;
      EXPECT_FALSE(Validate());
      --Sub.Inputs[0].SSAVer;
    }
  }
  EXPECT_EQ(Count, 2u);
  EXPECT_TRUE(Validate()) << Reason;
}

TEST_F(X64GoClockTest, UnprovedSwitchesKeepTheOriginalRefusal) {
  const auto Refuses = [&](MedFunc &Func) {
    std::string Reason;
    const auto FrameSize = Func.FrameSize;
    EXPECT_FALSE(preserveSourceCallReturnWrites(
        Func, Image, Reason, sourceCallReturnReadWork(Func), &Low));
    EXPECT_EQ(Func.FrameSize, FrameSize);
    EXPECT_NE(Reason.find("physical CALL return slot"), std::string::npos)
        << Reason;
  };
  auto Func = lower();
  unsigned Guards = 0;
  for (auto &B : Func.Blocks) {
    for (auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::INT_AND && Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == x86reg::RSP) {
        ++Guards;
        Op.Inputs[1].ConstVal ^= 8;
        Refuses(Func);
        Op.Inputs[1].ConstVal ^= 8;
      }
      if (Op.Opcode == NdOp::LOAD &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS) {
        ++Guards;
        Op.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
        Refuses(Func);
        Op.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      }
    }
    for (auto &Phi : B.Phis)
      if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == x86reg::RSP) {
        ++Guards;
        ASSERT_EQ(Phi.Args.size(), 2u);
        std::swap(Phi.Args.front().first, Phi.Args.back().first);
        Refuses(Func);
        std::swap(Phi.Args.front().first, Phi.Args.back().first);
      }
  }
  EXPECT_EQ(Guards, 3u);
  Low.ModuleAnalysisRoots.insert(Low.Entry + 1);
  Refuses(Func);
}
} // namespace
