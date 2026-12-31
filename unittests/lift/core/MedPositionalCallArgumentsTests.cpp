//===- MedPositionalCallArgumentsTests.cpp - Shared ABI slots ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Verify scalar register positions shared by integer and floating arguments.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"

#include <map>
#include <memory>
#include <vector>

using namespace neverd;
namespace {
MedVar reg(int Id, uint64_t Offset, uint16_t Bytes) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.Id = Id;
  V.SSAVer = 1;
  V.RegOff = Offset;
  V.Size = Bytes;
  V.TheArch = Arch::X64;
  return V;
}
MedOp copy(MedVar Output, uint64_t Bits) {
  MedOp Op;
  Op.Opcode = NdOp::COPY;
  Op.Output = Output;
  Op.addInput(MedVar::makeConst(Bits, Output.Size));
  return Op;
}
MedOp call(bool Indirect) {
  MedOp Op;
  Op.Opcode = Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
  Op.Addr = 0x1008;
  Op.CallSiteId = 1;
  Op.Output = reg(100, getTargetRegInfo(Arch::X64).IntReturnReg, 8);
  if (Indirect)
    Op.addInput(reg(101, getTargetRegInfo(Arch::X64).FramePointer, 8));
  else
    Op.addInput(MedVar::makeConst(0x2000, 8));
  return Op;
}
MedFunc function() {
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "positional_arguments";
  F.CC = CallingConv::Win64;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  return F;
}
BinaryImage image(BinaryFormat Format) {
  BinaryImage I;
  I.Arch = Arch::X64;
  I.Format = Format;
  return I;
}

TEST(MedPositionalCallArguments, OnlyValidRegisterShufflesPreserveSetup) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto ExpectBarrier = [](const MedOp &Op, bool Stops = true) {
    EXPECT_EQ(endsCallArgumentSetup(Op, /*RegistersOnly=*/true), Stops);
    EXPECT_EQ(endsCallStackSetup(Op), Stops);
  };
  for (auto Id : {Intrinsic::Unpcklps, Intrinsic::Unpckhps, Intrinsic::Unpcklpd,
                  Intrinsic::Unpckhpd, Intrinsic::Pshufb, Intrinsic::Palignr,
                  Intrinsic::Permd, Intrinsic::Perm2f128, Intrinsic::Shufps}) {
    SCOPED_TRACE(intrinsicName(Id));
    const bool Immediate = Id == Intrinsic::Palignr ||
                           Id == Intrinsic::Perm2f128 ||
                           Id == Intrinsic::Shufps;
    for (unsigned Bytes : {8u, 16u, 32u, 64u}) {
      SCOPED_TRACE(Bytes);
      MedOp Shuffle;
      Shuffle.Opcode = NdOp::INTRINSIC;
      Shuffle.Output = reg(3, FP[0], Bytes);
      Shuffle.addInput(MedVar::makeConst(static_cast<uint16_t>(Id), 2));
      Shuffle.addInput(reg(1, FP[0], Bytes));
      Shuffle.addInput(reg(2, FP[1], Bytes));
      if (Immediate)
        Shuffle.addInput(MedVar::makeConst(1, 1));
      const bool Valid = Bytes >= 16 &&
                         (Id != Intrinsic::Permd || Bytes >= 32) &&
                         (Id != Intrinsic::Perm2f128 || Bytes == 32);
      ExpectBarrier(Shuffle, !Valid);
      if (!Valid)
        continue;
      // Copy propagation can replace both inputs with a temporary
      // independent of the original register bank.
      auto Forwarded = Shuffle;
      Forwarded.Inputs[1].Kind = MedVar::Temp;
      Forwarded.Inputs[1].TheArch = Arch::Unknown;
      Forwarded.Inputs[2] = Forwarded.Inputs[1];
      ExpectBarrier(Forwarded, false);
      Forwarded.Inputs[1].TheArch = Arch::AArch64;
      ExpectBarrier(Forwarded);
      auto Bad = Shuffle;
      Bad.Output.TheArch = Arch::AArch64;
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.Inputs[1].Size /= 2;
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.Inputs[0].Size = 4;
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.Inputs[2] = MedVar::makeConst(1, Bytes);
      ExpectBarrier(Bad);
      Bad = Shuffle;
      --Bad.NumInputs;
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.MemoryOrdering = NdMemoryOrdering::Acquire;
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.IntrinsicOutputs.push_back(reg(4, FP[2], Bytes));
      ExpectBarrier(Bad);
      Bad = Shuffle;
      Bad.DoesNotReturn = true;
      ExpectBarrier(Bad);
      if (Immediate) {
        Bad = Shuffle;
        Bad.Inputs[3] = MedVar::makeConst(256, 1);
        ExpectBarrier(Bad);
      }
    }
  }
}

TEST(MedPositionalCallArguments, IntegerSlotsDoNotAcquireAnotherVectorBank) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto Image = image(BinaryFormat::COFF);
  for (bool Indirect : {false, true})
    for (unsigned Count : {1u, 4u}) {
      SCOPED_TRACE(Indirect);
      SCOPED_TRACE(Count);
      auto F = function();
      std::vector<MedVar> Expected;
      for (unsigned K = 0; K < Count; ++K) {
        const auto V = reg(K, GPR[K], 8);
        F.Blocks[0].Ops.push_back(copy(V, 0x100 + K));
        Expected.push_back(MedVar::makeConst(0x100 + K, 8));
      }
      // SIMD scratch, even when every register is explicitly written, does
      // not add another four arguments after the ordinary positional run.
      for (unsigned K = 0; K < Count; ++K)
        F.Blocks[0].Ops.push_back(copy(reg(10 + K, FP[K], 16), 0xABC + K));
      F.Blocks[0].Ops.push_back(call(Indirect));
      const auto Before = F.Blocks[0].Ops;
      recoverCallAbi(F, Arch::X64, {}, &Image);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos[0].Args, Expected);
      EXPECT_EQ(F.Blocks[0].Ops.size(), Before.size());
      for (size_t K = 0; K < Before.size(); ++K) {
        EXPECT_EQ(F.Blocks[0].Ops[K].Opcode, Before[K].Opcode);
        EXPECT_EQ(F.Blocks[0].Ops[K].Output, Before[K].Output);
      }
    }
}

TEST(MedPositionalCallArguments, MixedArgumentsKeepTheirPhysicalPositions) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto Image = image(BinaryFormat::COFF);
  for (bool Indirect : {false, true})
    for (unsigned Mask = 1; Mask != 16; ++Mask) {
      SCOPED_TRACE(Indirect);
      SCOPED_TRACE(Mask);
      auto F = function();
      std::vector<MedVar> Expected;
      for (unsigned K = 0; K != 4; ++K) {
        const bool Floating = (Mask >> K) & 1;
        const auto V = reg(K, Floating ? FP[K] : GPR[K], 8);
        F.Blocks[0].Ops.push_back(copy(V, 0x100 + K));
        Expected.push_back(Floating ? V : MedVar::makeConst(0x100 + K, 8));
      }
      F.Blocks[0].Ops.push_back(call(Indirect));
      recoverCallAbi(F, Arch::X64, {}, &Image);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      EXPECT_EQ(F.CallInfos[0].Args, Expected);
    }
}

TEST(MedPositionalCallArguments, SysVRetainsIndependentRegisterBanks) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::ELF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::ELF);
  const auto Image = image(BinaryFormat::ELF);
  for (bool Indirect : {false, true}) {
    auto F = function();
    F.CC = CallingConv::SysV_AMD64;
    std::vector<MedVar> Expected;
    for (unsigned K = 0; K != 4; ++K) {
      const auto V = reg(K, GPR[K], 8);
      F.Blocks[0].Ops.push_back(copy(V, 0x100 + K));
      Expected.push_back(MedVar::makeConst(0x100 + K, 8));
    }
    const auto V = reg(10, FP[0], 8);
    F.Blocks[0].Ops.push_back(copy(V, 0x200));
    Expected.push_back(V);
    F.Blocks[0].Ops.push_back(call(Indirect));
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    EXPECT_EQ(F.CallInfos[0].Args, Expected);
    EXPECT_EQ(F.CallInfos[0].IntegerRegisterArgCount, 4);
    EXPECT_EQ(F.CallInfos[0].FloatingRegisterArgCount, 1);
  }
}

MedVar startFrame(MedFunc &F, const TargetRegInfo &TRI) {
  F.FrameSize = 0x60;
  auto EntrySP = reg(90, TRI.StackPointer, 8);
  EntrySP.SSAVer = 0;
  MedOp Adjust;
  Adjust.Opcode = NdOp::INT_SUB;
  Adjust.Output = reg(90, TRI.StackPointer, 8);
  Adjust.addInput(EntrySP);
  Adjust.addInput(MedVar::makeConst(F.FrameSize, 8));
  F.Blocks[0].Ops.push_back(Adjust);
  return Adjust.Output;
}

MedVar storeStackArgument(MedBlock &B, const MedVar &SP, unsigned K,
                          bool Tail = false) {
  auto Address = reg(200 + K, 0, 8);
  Address.Kind = MedVar::Temp;
  MedOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = Address;
  Add.addInput(SP);
  // A tail transfer keeps the return address below the four home slots.
  const unsigned Base = Tail ? 0x28 : 0x20;
  Add.addInput(MedVar::makeConst(Base + 8 * K, 8));
  B.Ops.push_back(Add);
  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Address);
  Store.addInput(MedVar::makeConst(0x200 + K, 8));
  B.Ops.push_back(Store);
  return Store.Inputs[1];
}

TEST(MedPositionalCallArguments, StackArgumentsFollowFourSharedPositions) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto Image = image(BinaryFormat::COFF);
  for (bool Indirect : {false, true}) {
    auto F = function();
    const auto SP = startFrame(F, TRI);
    auto &B = F.Blocks[0];
    std::vector<MedVar> Expected;
    for (unsigned K = 0; K != 4; ++K) {
      B.Ops.push_back(copy(reg(K, GPR[K], 8), 0x100 + K));
      B.Ops.push_back(copy(reg(10 + K, FP[K], 16), 0xABC + K));
      Expected.push_back(MedVar::makeConst(0x100 + K, 8));
    }
    for (unsigned K = 0; K != 3; ++K)
      Expected.push_back(storeStackArgument(B, SP, K));
    auto C = call(Indirect);
    C.CalleeStackArgs = 7;
    B.Ops.push_back(C);
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    EXPECT_EQ(F.CallInfos[0].Args, Expected);
  }
}

MedVar loadLane(MedBlock &B, unsigned Slot, uint16_t Bytes) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  auto Value = reg(20 + Slot, 0, Bytes);
  Value.Kind = MedVar::Temp;
  auto Wide = reg(30 + Slot, 0, TRI.FPABIRegWidth);
  Wide.Kind = MedVar::Temp;
  auto Dest = reg(40 + Slot, FP[Slot], TRI.FPABIRegWidth);
  MedOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = Value;
  Load.addInput(MedVar::makeConst(0x3000 + 16 * Slot, TRI.PointerSize));
  B.Ops.push_back(Load);
  MedOp Extend;
  Extend.Opcode = NdOp::INT_ZEXT;
  Extend.Output = Wide;
  Extend.addInput(Value);
  B.Ops.push_back(Extend);
  MedOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Output = Dest;
  Copy.addInput(Wide);
  B.Ops.push_back(Copy);
  return Dest;
}

TEST(MedPositionalCallArguments, PreserveScalarLoadsAcrossFullRegisterCopies) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  for (bool Stack : {false, true})
    for (unsigned Bytes : {2u, 4u, 8u}) {
      SCOPED_TRACE(Stack);
      SCOPED_TRACE(Bytes);
      auto F = function();
      const auto SP = startFrame(F, TRI);
      auto &B = F.Blocks.front();
      B.Ops.push_back(copy(reg(1, GPR[0], 8), 17));
      const auto First = loadLane(B, 1, Bytes);
      const auto Second = loadLane(B, 2, 4);
      if (Stack) {
        B.Ops.push_back(copy(reg(4, GPR[3], 8), 19));
        storeStackArgument(B, SP, 0);
      }
      B.Ops.push_back(call(true));
      recoverCallAbi(F, Arch::X64, {}, &Image);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Info = F.CallInfos.front();
      ASSERT_EQ(Info.Args.size(), Stack ? 5u : 3u);
      EXPECT_EQ(Info.Args[1], First);
      EXPECT_EQ(Info.Args[2], Second);
      if (Bytes == 2) {
        EXPECT_FALSE(Info.SourceCalleeType);
        EXPECT_TRUE(Info.ArgReadBytes.empty());
        continue;
      }
      ASSERT_TRUE(hasPositionalScalarProjection(Info, Arch::X64, Image.Format));
      EXPECT_EQ(Info.ArgReadBytes[1], Bytes);
      EXPECT_EQ(Info.ArgReadBytes[2], 4u);
      EXPECT_EQ(Info.SourceCalleeType->ParamTypes[1]->Size, Bytes);
      auto Altered = Info;
      Altered.Args[1].Size = 2;
      EXPECT_FALSE(
          hasPositionalScalarProjection(Altered, Arch::X64, Image.Format));
      Altered = Info;
      Altered.ArgReadBytes[1] = Bytes == 4 ? 8 : 4;
      EXPECT_FALSE(
          hasPositionalScalarProjection(Altered, Arch::X64, Image.Format));
    }
}

enum class Spill { All, None, Partial, NoReload, Swapped };

MedVar saveEntryRegisters(MedFunc &F, const TargetRegInfo &TRI, Spill Mode) {
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  auto &B = F.Blocks.front();
  for (unsigned I = 0; I < GPR.size(); ++I) {
    auto Entry = reg(10 + I, GPR[I], TRI.PointerSize);
    Entry.SSAVer = 0;
    MedOp Seed;
    Seed.Addr = F.Entry;
    Seed.Opcode = NdOp::COPY;
    Seed.Output = Entry;
    Seed.addInput(Entry);
    B.Ops.push_back(Seed);
  }
  const auto SP = startFrame(F, TRI);
  if (Mode == Spill::None)
    return SP;
  // Store the incoming words above the unused first outgoing stack slot.
  MedVar First;
  for (unsigned I = 0; I < GPR.size(); ++I) {
    if (Mode == Spill::Partial && I == 1)
      continue;
    storeStackArgument(B, SP, 1 + I);
    const auto Source = Mode == Spill::Swapped ? GPR.size() - I - 1 : I;
    B.Ops.back().Inputs[1] = B.Ops[Source].Output;
    if (I == 0)
      First = B.Ops.back().Inputs[0];
  }
  if (Mode != Spill::NoReload) {
    MedOp Load;
    Load.Opcode = NdOp::LOAD;
    Load.Output = reg(300, 0, TRI.PointerSize);
    Load.Output.Kind = MedVar::Temp;
    Load.addInput(First);
    B.Ops.push_back(Load);
  }
  return SP;
}

TEST(MedPositionalCallArguments, EntryCopiesDoNotExtendMixedCallbackArguments) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  enum Case { Unused, Third, Fourth, Stack, Restore };
  for (Case C : {Unused, Third, Fourth, Stack, Restore}) {
    SCOPED_TRACE(C);
    auto F = function();
    auto &B = F.Blocks.front();
    const auto SP = saveEntryRegisters(F, TRI, Spill::All);
    B.Ops.push_back(copy(reg(1, GPR[0], 8), 17));
    const auto Scalar = loadLane(B, 1, sizeof(float));
    if (C == Third || C == Fourth) {
      const unsigned I = C == Third ? 2 : 3;
      B.Ops.push_back(copy(reg(10 + I, GPR[I], 8), 19));
    } else if (C == Restore) {
      auto Reload = B.Ops[3];
      Reload.Addr = F.Entry + 4;
      Reload.Output.SSAVer = 1;
      B.Ops.push_back(Reload);
    } else if (C == Stack) {
      storeStackArgument(B, SP, 0);
    }
    auto Call = call(true);
    Call.IndirectVectorSetup = 0x10; // One float in the second shared slot.
    B.Ops.push_back(Call);
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Info = F.CallInfos.front();
    const unsigned Expected = C == Unused  ? 2
                              : C == Third ? 3
                              : C == Stack ? 5
                                           : 4;
    ASSERT_EQ(Info.Args.size(), Expected);
    EXPECT_EQ(Info.Args[1], Scalar);
    EXPECT_TRUE(hasPositionalScalarProjection(Info, Arch::X64, Image.Format));
  }
}

TEST(MedPositionalCallArguments, RestoreOnlyThePreparedIntegerPrefix) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  enum Contract { Open, Declared, Forwarder, Tail, Stack, TailHome, TailStack };
  struct Case {
    unsigned Prepared;
    Contract Kind;
    unsigned Expected;
  };
  const Case Cases[] = {{0, Open, 4},      {1, Open, 1},     {2, Open, 2},
                        {3, Open, 3},      {4, Open, 4},     {1, Declared, 4},
                        {1, Forwarder, 4}, {1, Tail, 4},     {1, Stack, 5},
                        {1, TailHome, 4},  {1, TailStack, 5}};
  for (auto [Prepared, C, Expected] : Cases) {
    SCOPED_TRACE(C);
    SCOPED_TRACE(Prepared);
    auto F = function();
    F.ForwardsArguments = C == Forwarder;
    auto &B = F.Blocks.front();
    // The function spills all four inputs. Only the explicit restores
    // before the callback establish which words it passes.
    const auto SP = saveEntryRegisters(F, TRI, Spill::All);
    if (C == Stack)
      storeStackArgument(B, SP, 0);
    for (unsigned I = 0; I < Prepared; ++I) {
      auto Reload = B.Ops[I];
      Reload.Addr = F.Entry + 4;
      Reload.Output.SSAVer = 1;
      B.Ops.push_back(Reload);
    }
    auto Call = call(true);
    if (C == Declared)
      Call.CalleeRegisterArgs = 4;
    Call.IsTailCall = C == Tail || C == TailHome || C == TailStack;
    MedVar Fifth;
    if (Call.IsTailCall) {
      // Return to the entry SP before jumping. Otherwise the spills in
      // this frame occupy the tail callee's incoming argument slots.
      MedOp Restore;
      Restore.Opcode = NdOp::INT_ADD;
      Restore.Output = SP;
      ++Restore.Output.SSAVer;
      Restore.addInput(SP);
      Restore.addInput(MedVar::makeConst(F.FrameSize, SP.Size));
      B.Ops.push_back(Restore);
      if (C == TailHome)
        storeStackArgument(B, Restore.Output, 0); // Last home at RSP + 32.
      if (C == TailStack)
        Fifth = storeStackArgument(B, Restore.Output, 0, /*Tail=*/true);
    }
    B.Ops.push_back(Call);
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Args = F.CallInfos.front().Args;
    ASSERT_EQ(Args.size(), Expected);
    if (C == TailStack)
      EXPECT_EQ(Args[GPR.size()], Fifth);
    for (unsigned I = 0; I < Expected && I < GPR.size(); ++I)
      EXPECT_EQ(Args[I].RegOff, GPR[I]);
  }
}

TEST(MedPositionalCallArguments, PreserveUntouchedForwardedWords) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  for (Spill Mode :
       {Spill::None, Spill::Partial, Spill::NoReload, Spill::Swapped})
    for (bool Mixed : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Mode));
      SCOPED_TRACE(Mixed);
      auto F = function();
      auto &B = F.Blocks.front();
      saveEntryRegisters(F, TRI, Mode);
      B.Ops.push_back(copy(reg(10, GPR.front(), TRI.PointerSize), 17));
      auto Call = call(true);
      if (Mixed) {
        loadLane(B, 1, sizeof(float));
        Call.IndirectVectorSetup = 0x10;
      }
      B.Ops.push_back(Call);
      recoverCallAbi(F, Arch::X64, {}, &Image);
      ASSERT_EQ(F.CallInfos.size(), 1u);
      const auto &Args = F.CallInfos.front().Args;
      ASSERT_EQ(Args.size(), GPR.size());
      EXPECT_EQ(Args.back().RegOff, GPR.back());
    }
}

TEST(MedPositionalCallArguments, ForwardWordsOnlyBeforeAProvenScalar) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  enum Case { Scalar, Missing, Whole, Unmarked, Duplicate, EarlierCall, Exact };
  for (Case C :
       {Scalar, Missing, Whole, Unmarked, Duplicate, EarlierCall, Exact}) {
    SCOPED_TRACE(C);
    auto F = function();
    F.ExactRegisterParameters = C == Exact;
    auto &B = F.Blocks.front();
    if (C == EarlierCall) {
      auto Other = call(false);
      Other.Addr = F.Entry;
      Other.CallSiteId = 2;
      Other.Output.Id = 99;
      B.Ops.push_back(Other);
    }
    B.Ops.push_back(copy(reg(1, GPR[0], TRI.PointerSize), 17));
    B.Ops.push_back(copy(reg(2, GPR[1], TRI.PointerSize), 19));
    if (C != Missing)
      loadLane(B, 3, sizeof(float));
    if (C == Duplicate)
      B.Ops.push_back(B.Ops.back());
    auto Call = call(true);
    // The fourth nibble describes the low lane in four-byte units.
    if (C != Unmarked)
      Call.IndirectVectorSetup = C == Whole ? 0x4000 : 0x1000;
    B.Ops.push_back(Call);
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_FALSE(F.CallInfos.empty());
    const auto &Info = F.CallInfos.back();
    ASSERT_TRUE(Info.IsIndirect);
    ASSERT_EQ(Info.Args.size(), C == Scalar ? 4u : 2u);
    if (C == Scalar) {
      EXPECT_EQ(Info.Args[2].RegOff, GPR[2]);
      EXPECT_TRUE(hasPositionalScalarProjection(Info, Arch::X64, Image.Format));
    }
    for (const auto &P : F.Params)
      if (C != Scalar)
        EXPECT_NE(P.RegOff, GPR[2]);
  }
}

TEST(MedPositionalCallArguments, AStackWordCannotMoveIntoARegisterGap) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  enum Case { Forward, Local, Hole, EarlierCall, Exact, Written, Unread };
  for (Case C : {Forward, Local, Hole, EarlierCall, Exact, Written, Unread}) {
    SCOPED_TRACE(C);
    auto F = function();
    F.Win64EntryWordReads = 1u << (C == Unread ? 2 : 3);
    F.ExactRegisterParameters = C == Exact;
    auto &B = F.Blocks.front();
    const auto SP = startFrame(F, TRI);
    if (C == EarlierCall) {
      auto Other = call(false);
      Other.Addr = F.Entry;
      Other.CallSiteId = 2;
      Other.Output.Id = 99;
      B.Ops.push_back(Other);
    }
    const auto Word = storeStackArgument(B, SP, C == Hole ? 1 : 0);
    const auto Address = B.Ops.back().Inputs[0];
    for (unsigned K = 0; K < (C == Written ? 4u : 3u); ++K)
      B.Ops.push_back(copy(reg(K, GPR[K], TRI.PointerSize), 0x100 + K));
    B.Ops.push_back(call(true));
    if (C == Local) {
      MedOp Reload;
      Reload.Opcode = NdOp::LOAD;
      Reload.Output = reg(300, TRI.IntReturnReg, TRI.PointerSize);
      Reload.addInput(Address);
      B.Ops.push_back(Reload);
    }
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_FALSE(F.CallInfos.empty());
    const auto &Args = F.CallInfos.back().Args;
    if (C == Forward || C == Written || C == EarlierCall) {
      ASSERT_EQ(Args.size(), 5u);
      if (C == Forward)
        EXPECT_EQ(Args[3].RegOff, GPR[3]);
      else if (C == Written)
        EXPECT_EQ(Args[3], MedVar::makeConst(0x103, TRI.PointerSize));
      else
        // The existing padding for an earlier call's clobber stays in
        // position. It must not become an incoming register.
        EXPECT_EQ(Args[3], MedVar::makeConst(0, TRI.PointerSize));
      EXPECT_EQ(Args[4], Word);
    } else {
      EXPECT_EQ(Args.size(), 3u);
    }
    if (C != Forward)
      for (const auto &P : F.Params)
        EXPECT_NE(P.RegOff, GPR[3]);
  }
}

TEST(MedPositionalCallArguments, ALocalCopyCanUseAnEarlierScalarTemporary) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto Image = image(BinaryFormat::COFF);
  enum Case { Unique, Duplicate, MismatchedWidth, EarlierRegister };
  for (Case C : {Unique, Duplicate, MismatchedWidth, EarlierRegister}) {
    SCOPED_TRACE(C);
    auto F = function();
    F.Blocks.resize(2);
    auto &Entry = F.Blocks.front();
    auto &Body = F.Blocks.back();
    Entry.Succs = {1};
    Body.Id = 1;
    Body.Preds = {0};
    const auto Lane = loadLane(Entry, 1, sizeof(float));
    if (C != EarlierRegister) {
      Body.Ops.push_back(Entry.Ops.back());
      Entry.Ops.pop_back();
    }
    if (C == Duplicate)
      Entry.Ops.push_back(Entry.Ops.front());
    if (C == MismatchedWidth)
      Entry.Ops.front().Output.Size = sizeof(double);
    Body.Ops.push_back(copy(reg(1, GPR[0], 8), 17));
    Body.Ops.push_back(call(true));
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_EQ(F.CallInfos.size(), 1u);
    const auto &Info = F.CallInfos.front();
    EXPECT_EQ(hasPositionalScalarProjection(Info, Arch::X64, Image.Format),
              C == Unique);
    if (C == Unique) {
      ASSERT_EQ(Info.Args.size(), 2u);
      EXPECT_EQ(Info.Args[1], Lane);
      ASSERT_EQ(Info.ArgReadBytes.size(), 2u);
      EXPECT_EQ(Info.ArgReadBytes[1], sizeof(float));
    }
  }
}

TEST(MedPositionalCallArguments, OnlyAnUnchangedDeclaredLaneFillsAnOpenSlot) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto Image = image(BinaryFormat::COFF);
  enum Case {
    Forward,
    Integer,
    Vector,
    EarlierCall,
    Short,
    NoWidth,
    WrongWidth
  };
  for (auto C :
       {Forward, Integer, Vector, EarlierCall, Short, NoWidth, WrongWidth}) {
    SCOPED_TRACE(C);
    auto F = function();
    const auto SP = startFrame(F, TRI);
    auto &B = F.Blocks[0];
    if (C == EarlierCall) {
      auto Other = call(false);
      Other.Addr = F.Entry;
      Other.CallSiteId = 2;
      Other.Output.Id = 99;
      B.Ops.push_back(Other);
    }
    for (unsigned K = 0; K < 4; ++K) {
      auto P = reg(-1, K == 3 ? FP[K] : GPR[K], K == 3 ? 4 : 8);
      P.Kind = MedVar::Param;
      P.SSAVer = 0;
      F.Params.push_back(P);
      if (K != 3 || C == Integer)
        B.Ops.push_back(copy(reg(K, GPR[K], 8), 0x100 + K));
    }
    if (C != NoWidth)
      F.FPParamScalarBytes[FP[3]] = C == WrongWidth ? 8 : 4;
    if (C == Vector)
      B.Ops.push_back(copy(reg(13, FP[3], 16), 0xABC));
    if (C != Short)
      storeStackArgument(B, SP, 0);
    B.Ops.push_back(call(true));
    recoverCallAbi(F, Arch::X64, {}, &Image);
    ASSERT_FALSE(F.CallInfos.empty());
    const auto &Info = F.CallInfos.back();
    ASSERT_TRUE(Info.IsIndirect);
    EXPECT_EQ(hasPositionalScalarProjection(Info, Arch::X64, Image.Format),
              C == Forward);
    if (C == Forward) {
      ASSERT_EQ(Info.Args.size(), 5u);
      EXPECT_EQ(Info.Args[3].Kind, MedVar::Param);
      EXPECT_EQ(Info.Args[3].RegOff, FP[3]);
      EXPECT_EQ(Info.ArgReadBytes, (std::vector<uint16_t>{0, 0, 0, 4, 0}));
      auto Altered = Info;
      Altered.ArgReadBytes[3] = 8;
      EXPECT_FALSE(
          hasPositionalScalarProjection(Altered, Arch::X64, Image.Format));
      Altered = Info;
      Altered.Args[3].RegOff = FP[1];
      EXPECT_FALSE(
          hasPositionalScalarProjection(Altered, Arch::X64, Image.Format));
    } else {
      for (const auto &Arg : Info.Args)
        EXPECT_FALSE(Arg.Kind == MedVar::Param && Arg.RegOff == FP[3]);
      if (C == Integer) {
        ASSERT_EQ(Info.Args.size(), 5u);
        EXPECT_EQ(Info.Args[3], MedVar::makeConst(0x103, 8));
      }
    }
  }
}

TEST(MedPositionalCallArguments, KnownFloatingRegistersUseAbsolutePositions) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto Image = image(BinaryFormat::COFF);
  auto F = function();
  std::vector<MedVar> Expected;
  for (unsigned K = 0; K != 4; ++K) {
    const bool Floating = K % 2;
    const auto V = reg(K, Floating ? FP[K] : GPR[K], 8);
    F.Blocks[0].Ops.push_back(copy(V, 0x100 + K));
    Expected.push_back(Floating ? V : MedVar::makeConst(0x100 + K, 8));
  }
  F.Blocks[0].Ops.push_back(call(false));
  const std::map<va_t, int> FloatingCount{{0x2000, 2}};
  const std::map<va_t, std::vector<uint64_t>> FloatingRegisters{
      {0x2000, {FP[1], FP[3]}}};
  recoverCallAbi(F, Arch::X64, {}, &Image, nullptr, nullptr, &FloatingCount,
                 nullptr, &FloatingRegisters);
  ASSERT_EQ(F.CallInfos.size(), 1u);
  EXPECT_EQ(F.CallInfos[0].Args, Expected);
}

TEST(MedPositionalCallArguments, ExplicitSourceOperandsRetainTheirContract) {
  const auto Image = image(BinaryFormat::COFF);
  auto F = function();
  auto C = call(false);
  auto Hint = std::make_shared<SourceCallTypeHint>();
  Hint->Signature.ReturnType = NdType::makeInt(8);
  Hint->Signature.Parameters.resize(5);
  std::vector<MedVar> Expected;
  for (unsigned K = 0; K != 5; ++K) {
    const auto V = MedVar::makeConst(0x100 + K, 8);
    Hint->Signature.Parameters[K].Type = NdType::makeInt(8);
    C.addInput(V);
    Expected.push_back(V);
  }
  C.SourceCallHint = Hint;
  F.Blocks[0].Ops.push_back(C);
  recoverCallAbi(F, Arch::X64, {}, &Image);
  ASSERT_EQ(F.CallInfos.size(), 1u);
  EXPECT_EQ(F.CallInfos[0].Args, Expected);
  EXPECT_EQ(F.CallInfos[0].SourceCallHint, Hint);
}

TEST(MedPositionalCallArguments, NonstandardCalleeOrderKeepsItsBankContract) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto GPR = TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  const auto FP = TRI.floatingParamRegs(BinaryFormat::COFF);
  const auto Image = image(BinaryFormat::COFF);
  auto F = function();
  F.Blocks[0].Ops.push_back(copy(reg(0, GPR[0], 8), 0x100));
  F.Blocks[0].Ops.push_back(copy(reg(1, GPR[1], 8), 0x101));
  const auto Vector = reg(10, FP[0], 16);
  F.Blocks[0].Ops.push_back(copy(Vector, 0xABC));
  F.Blocks[0].Ops.push_back(call(false));
  const std::map<va_t, std::vector<uint64_t>> Registers{
      {0x2000, {GPR[1], GPR[0]}}};
  recoverCallAbi(F, Arch::X64, {}, &Image, nullptr, nullptr, nullptr, nullptr,
                 nullptr, nullptr, nullptr, nullptr, nullptr, &Registers);
  ASSERT_EQ(F.CallInfos.size(), 1u);
  const std::vector<MedVar> Expected{MedVar::makeConst(0x101, 8),
                                     MedVar::makeConst(0x100, 8), Vector};
  EXPECT_EQ(F.CallInfos[0].Args, Expected);
  EXPECT_TRUE(F.CallInfos[0].ArgumentsInCalleeRegisterOrder);
}
} // namespace
