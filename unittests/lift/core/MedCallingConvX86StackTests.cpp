//===- MedCallingConvX86StackTests.cpp - i386 stack parameter recovery
//-------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Stack-address forwarding and independent cyclic offset queries.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/lift/X86/X86Regs.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using med_calling_conv_detail::detectCdeclStackParams;

MedVar temp(int Id, int SSAVer, uint16_t Size, Arch TheArch) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.SSAVer = SSAVer;
  V.Size = Size;
  V.TheArch = TheArch;
  return V;
}

MedVar reg(int Id, int SSAVer, uint16_t Size, uint64_t RegOff, Arch TheArch) {
  auto V = temp(Id, SSAVer, Size, TheArch);
  V.Kind = MedVar::Reg;
  V.RegOff = RegOff;
  return V;
}

MedOp unary(NdOp Opcode, MedVar Output, MedVar Input) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  Op.addInput(Input);
  return Op;
}

MedOp binary(NdOp Opcode, MedVar Output, MedVar Left, MedVar Right) {
  auto Op = unary(Opcode, Output, Left);
  Op.addInput(Right);
  return Op;
}

TEST(MedCallingConvX86Stack, ACallbackStackIsNotTheCallersArgumentList) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  using Root = MedOp::RegistrationRootKind;
  const auto Count = [&](Root Kind, BinaryFormat Format, bool AnalysisOnly,
                         bool Renamed = false) {
    MedFunc F;
    F.Entry = 0x1000;
    F.AnalysisOnly = AnalysisOnly;
    auto &Entry = F.Blocks.emplace_back();
    Entry.StartAddr = F.Entry;
    Entry.Id = 0;
    const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
    Entry.Ops.push_back(unary(NdOp::COPY, SP, SP));
    auto &Runtime = F.Blocks.emplace_back();
    Runtime.StartAddr = 0x1100;
    Runtime.Id = 1;
    auto Base = reg(1, 1, 4, TRI.StackPointer, Arch::X86);
    auto Restore = unary(NdOp::COPY, Base, SP);
    Restore.RegistrationRoot = Kind;
    const bool Resumed = Kind == Root::RestoredStackPointer;
    if (Resumed)
      Restore.RegistrationStackOffset = -28;
    Runtime.Ops.push_back(Restore);
    if (Renamed)
      ++Base.RenameTag;
    const auto Addr = temp(2, 0, 4, Arch::X86);
    Runtime.Ops.push_back(
        binary(NdOp::INT_ADD, Addr, Base, MedVar::makeConst(36, 4)));
    Runtime.Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 4, Arch::X86), Addr));
    detectCdeclStackParams(F, Arch::X86, Format);
    return F.Params.size();
  };
  for (bool AnalysisOnly : {false, true}) {
    EXPECT_EQ(
        Count(Root::CallbackStackPointer, BinaryFormat::COFF, AnalysisOnly),
        0u);
    EXPECT_EQ(
        Count(Root::RestoredStackPointer, BinaryFormat::COFF, AnalysisOnly),
        AnalysisOnly ? 1u : 0u);
    EXPECT_EQ(
        Count(Root::RestoredStackPointer, BinaryFormat::ELF, AnalysisOnly), 0u);
    EXPECT_EQ(Count(Root::RestoredStackPointer, BinaryFormat::COFF,
                    AnalysisOnly,
                    /*Renamed=*/true),
              0u);
  }
}

TEST(MedCallingConvX86Stack, ForwardedAddressesRequireAProvenOutput) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  for (auto Opcode : {NdOp::COPY, NdOp::INT_ADD, NdOp::INT_SUB, NdOp::SUBBYTES,
                      NdOp::INT_ZEXT, NdOp::INT_SEXT, NdOp::INT_XOR})
    for (bool RegisterOutput : {false, true})
      for (bool EarlierOpaqueDefinition : {false, true}) {
        SCOPED_TRACE(testing::Message() << int(Opcode) << ':' << RegisterOutput
                                        << ':' << EarlierOpaqueDefinition);
        MedFunc F;
        F.Blocks.resize(1);
        auto &B = F.Blocks[0];
        const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
        B.Ops.push_back(unary(NdOp::COPY, SP, SP));
        const auto Address = temp(2, 0, 4, Arch::X86);
        B.Ops.push_back(
            binary(NdOp::INT_ADD, Address, SP, MedVar::makeConst(4, 4)));
        B.Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 4, Arch::X86), Address));
        const unsigned Bytes =
            Opcode == NdOp::INT_ZEXT || Opcode == NdOp::INT_SEXT ? 8 : 4;
        const auto Output = RegisterOutput
                                ? reg(4, 0, Bytes, TRI.IntReturnReg, Arch::X86)
                                : temp(4, 0, Bytes, Arch::X86);
        if (EarlierOpaqueDefinition)
          B.Ops.push_back(
              unary(NdOp::COPY, Output, MedVar::makeConst(0, Bytes)));
        auto Forward = unary(Opcode, Output, Address);
        if (Opcode == NdOp::INT_ADD || Opcode == NdOp::INT_SUB ||
            Opcode == NdOp::SUBBYTES || Opcode == NdOp::INT_XOR)
          Forward.addInput(MedVar::makeConst(0, 4));
        B.Ops.push_back(Forward);

        detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

        ASSERT_EQ(F.Params.size(), 1u);
        const bool Escapes = RegisterOutput || EarlierOpaqueDefinition ||
                             Opcode == NdOp::INT_XOR;
        if (Escapes) {
          EXPECT_EQ(F.MutableStackParamHomes,
                    (std::vector<std::pair<int, int64_t>>{{0, 4}}));
          EXPECT_EQ(B.Ops[2].Opcode, NdOp::LOAD);
        } else {
          EXPECT_TRUE(F.MutableStackParamHomes.empty());
          EXPECT_EQ(B.Ops[2].Opcode, NdOp::COPY);
          EXPECT_EQ(B.Ops[2].Inputs[0].Kind, MedVar::Param);
          EXPECT_EQ(B.Ops[2].Inputs[0].Id, 0);
        }
      }
}

TEST(MedCallingConvX86Stack, AddressedWordsKeepTheBoundSuffixWithoutGrowingIt) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  enum Use { Register, Operand, ReadOnly, Compare, PastEnd };
  for (auto K : {Register, Operand, ReadOnly, Compare, PastEnd}) {
    SCOPED_TRACE(K);
    MedFunc F;
    F.Blocks.resize(1);
    auto &Ops = F.Blocks.front().Ops;
    const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
    const auto Address = temp(2, 0, 4, Arch::X86);
    Ops.push_back(unary(NdOp::COPY, SP, SP));
    Ops.push_back(binary(NdOp::INT_ADD, Address, SP,
                         MedVar::makeConst(K == PastEnd ? 16 : 8, 4)));
    // A pointer to a two-word argument can be passed in a register before
    // the call has any explicit operands, or appear as an operand already.
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(MedVar::makeConst(0x2000, 4));
    if (K == Register)
      Ops.push_back(unary(NdOp::COPY, reg(3, 1, 4, TRI.IntReturnReg, Arch::X86),
                          Address));
    else if (K == Operand || K == PastEnd)
      Call.addInput(Address);
    else if (K == Compare)
      Ops.push_back(binary(NdOp::INT_EQUAL, temp(3, 0, 1, Arch::X86), Address,
                           MedVar::makeConst(0, 4)));
    else
      Ops.push_back(unary(NdOp::LOAD, temp(3, 0, 4, Arch::X86), Address));
    Ops.push_back(Call);

    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF, nullptr, 3);
    EXPECT_EQ(F.Params.size(), 3u);
    EXPECT_FALSE(F.IsVariadic);
    markSourceStackAccesses(F, Arch::X86, BinaryFormat::ELF);
    if (K == Register || K == Operand) {
      EXPECT_EQ(F.FrameHeadroom, 16);
      EXPECT_EQ(F.MutableStackParamHomes,
                (std::vector<std::pair<int, int64_t>>{{1, 8}, {2, 12}}));
    } else {
      EXPECT_LT(F.FrameHeadroom, 16);
      EXPECT_TRUE(std::none_of(F.MutableStackParamHomes.begin(),
                               F.MutableStackParamHomes.end(),
                               [](auto P) { return P.second == 12; }));
    }
  }
}

TEST(MedCallingConvX86Stack, OnlyRealMaterializedHomesExtendTheSourceFrame) {
  for (auto A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(A));
    const auto &TRI = getTargetRegInfo(A);
    const int64_t Word = TRI.PointerSize;
    MedFunc F;
    F.Blocks.resize(1);
    const auto SP = reg(1, 0, Word, TRI.StackPointer, A);
    F.Blocks[0].Ops.push_back(unary(NdOp::COPY, SP, SP));
    // Indices identify positions, not SSA IDs. An unused suffix parameter
    // and a home with no matching parameter cannot enlarge the object.
    for (int Id : {15, 23, 39, 47}) {
      auto Param = temp(Id, 0, Word, A);
      Param.Kind = MedVar::Param;
      Param.RegOff = kNoParamReg;
      F.Params.push_back(Param);
    }
    F.FrameHeadroom = 2 * Word;
    F.MutableStackParamHomes = {
        {0, -Word}, {1, Word}, {2, 2 * Word}, {39, 4 * Word}};
    markSourceStackAccesses(F, A, BinaryFormat::ELF);
    EXPECT_EQ(F.FrameHeadroom, 3 * Word);
    F.FrameHeadroom = 7 * Word;
    markSourceStackAccesses(F, A, BinaryFormat::ELF);
    EXPECT_EQ(F.FrameHeadroom, 7 * Word);
  }
}

TEST(MedCallingConvX86Stack, X64PassedStackHomePreservesOnlyAdjacentReads) {
  enum Use {
    Passed,
    Twice,
    Overlap,
    Gap,
    Compare,
    Target,
    Dead,
    Truncated,
    User
  };
  const X86LinuxCalls Calls;
  for (auto K :
       {Passed, Twice, Overlap, Gap, Compare, Target, Dead, Truncated, User}) {
    SCOPED_TRACE(K);
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &B = F.Blocks.front();
    B.Id = 0;
    B.StartAddr = F.Entry;
    B.EndAddr = F.Entry + 0x40;
    auto &Ops = B.Ops;
    const auto A = Arch::X64;
    const auto SP = reg(1, 0, 8, x86reg::RSP, A);
    Ops.push_back(unary(NdOp::COPY, SP, SP));
    auto Address = [&](int Id, int Off) {
      const auto V = temp(Id, 0, 8, A);
      Ops.push_back(binary(NdOp::INT_ADD, V, SP, MedVar::makeConst(Off, 8)));
      return V;
    };
    const auto First = Address(2, 8);
    const auto Next = Address(3, 16);
    const auto Last = Address(4, 24);
    // Each scalar load already proves its parameter. The callee also
    // sees them at the addresses relative to the first stack word.
    if (K != Gap)
      Ops.push_back(unary(NdOp::LOAD, temp(5, 0, 8, A), Next));
    Ops.push_back(unary(NdOp::LOAD, temp(6, 0, 2, A), Last));
    const auto Callee = MedVar::makeConst(0x2000, 8);
    MedOp Call;
    Call.Opcode = K == Target ? NdOp::INDIR_CALL : NdOp::CALL;
    Call.addInput(K == Target ? First : Callee);
    if (K == Compare)
      Ops.push_back(binary(NdOp::INT_EQUAL, temp(7, 0, 1, A), First, Callee));
    else if (K == Truncated) {
      const auto Low = temp(8, 0, 4, A);
      Ops.push_back(
          binary(NdOp::SUBBYTES, Low, First, MedVar::makeConst(0, 4)));
      Call.addInput(Low);
    } else if (K != Target)
      Call.addInput(First);
    if (K == Overlap)
      Call.addInput(Next);
    Call.Dead = K == Dead;
    Ops.push_back(Call);
    if (K == Twice)
      Ops.push_back(Call);

    med_calling_conv_detail::detectStackParams(F, A, BinaryFormat::ELF, 0,
                                               nullptr, nullptr, false,
                                               K == User ? nullptr : &Calls);
    EXPECT_EQ(F.Params.size(), 9u);
    EXPECT_FALSE(F.IsVariadic);
    if (K == Passed || K == Twice || K == Overlap)
      EXPECT_EQ(F.MutableStackParamHomes, (std::vector<std::pair<int, int64_t>>{
                                              {6, 8}, {7, 16}, {8, 24}}));
    else
      EXPECT_TRUE(std::none_of(F.MutableStackParamHomes.begin(),
                               F.MutableStackParamHomes.end(),
                               [](auto P) { return P.second > 8; }));
  }
}

MedFunc alternatingArgumentAddresses() {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(2);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.EndAddr = 0x1010;
  Entry.Succs = {1};
  const auto SP = reg(1, 0, 4, TRI.StackPointer, Arch::X86);
  Entry.Ops.push_back(unary(NdOp::COPY, SP, SP));
  const auto First = temp(4, 0, 4, Arch::X86);
  const auto Second = temp(5, 0, 4, Arch::X86);
  Entry.Ops.push_back(
      binary(NdOp::INT_ADD, First, SP, MedVar::makeConst(4, 4)));
  Entry.Ops.push_back(
      binary(NdOp::INT_ADD, Second, SP, MedVar::makeConst(8, 4)));
  auto &Body = F.Blocks[1];
  Body.Id = 1;
  Body.StartAddr = Entry.EndAddr;
  Body.EndAddr = 0x1020;
  Body.Preds = {0, 1};
  Body.Succs = {1};
  const auto A = temp(2, 0, 4, Arch::X86);
  const auto B = temp(2, 1, 4, Arch::X86);
  PhiNode PhiA;
  PhiA.Output = A;
  PhiA.Args = {{1, B}, {0, First}};
  PhiNode PhiB;
  PhiB.Output = B;
  PhiB.Args = {{1, A}, {0, Second}};
  Body.Phis = {PhiA, PhiB};
  Body.Ops.push_back(unary(NdOp::LOAD, temp(6, 0, 4, Arch::X86), A));
  Body.Ops.push_back(unary(NdOp::LOAD, temp(7, 0, 4, Arch::X86), B));
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.addInput(MedVar::makeConst(0x2000, 4));
  Call.addInput(A);
  Call.addInput(B);
  Body.Ops.push_back(Call);
  return F;
}

TEST(MedCallingConvX86Stack, OnlyALiveRegisterJoinWalksItsStackArm) {
  // A realigning prologue remembers the caller's SP in a saved register.
  // Its previous value can join a scratch value after the register has
  // become dead. Neither the arithmetic nor the join reads a caller word.
  enum Use { Dead, Load, Forward, Argument, IndependentRead };
  for (Use U : {Dead, Load, Forward, Argument, IndependentRead}) {
    SCOPED_TRACE(U);
    MedFunc F = alternatingArgumentAddresses();
    auto &Entry = F.Blocks[0];
    auto &Body = F.Blocks[1];
    Body.Ops.clear();
    Body.Phis.clear();
    const unsigned R = U == Argument ? x86reg::RCX : x86reg::RDI;
    const auto Saved = reg(8, 1, 4, R, Arch::X86);
    const auto Joined = reg(8, 2, 4, R, Arch::X86);
    const auto Scratch = reg(8, 3, 4, R, Arch::X86);
    const auto First = Entry.Ops[1].Output;
    Entry.Ops.push_back(unary(NdOp::COPY, Saved, First));
    Body.Phis.push_back({Joined, {{0, Saved}, {1, Scratch}}});
    if (U == Load)
      Body.Ops.push_back(unary(NdOp::LOAD, temp(9, 0, 4, Arch::X86), Joined));
    if (U == Forward)
      Body.Ops.push_back(unary(NdOp::COPY, temp(9, 0, 4, Arch::X86), Joined));
    if (U == IndependentRead)
      Body.Ops.push_back(unary(NdOp::LOAD, temp(9, 0, 4, Arch::X86), First));
    Body.Ops.push_back(unary(NdOp::COPY, Scratch, MedVar::makeConst(1, 4)));

    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

    EXPECT_EQ(F.Params.size(), U == Dead ? 0u : 1u);
    EXPECT_EQ(F.IsVariadic, U == Load || U == Forward || U == Argument);
  }
}

TEST(MedCallingConvX86Stack, SavedAddressPhiFanoutNeedsAnActualConsumer) {
  // A realigned loop can carry the caller's SP into its own backedge
  // and several exit joins. Scratch overwrites it on a different arm.
  // A register join alone is not a use, even when it has other users
  // that are also joins. An argument can be implicit at a call.
  enum Use { Dead, Load, Argument };
  for (unsigned R : {x86reg::RBX, x86reg::RSI, x86reg::RDI})
    for (Use U : {Dead, Load, Argument})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(R);
        SCOPED_TRACE(U);
        SCOPED_TRACE(Reverse);
        MedFunc F = alternatingArgumentAddresses();
        F.Blocks.resize(5);
        auto &Entry = F.Blocks[0];
        auto &Loop = F.Blocks[1];
        auto &Reset = F.Blocks[2];
        auto &Merge = F.Blocks[3];
        auto &Exit = F.Blocks[4];
        for (unsigned I = 2; I < F.Blocks.size(); ++I) {
          F.Blocks[I].Id = I;
          F.Blocks[I].StartAddr = F.Blocks[I - 1].EndAddr;
          F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 16;
        }

        const auto Saved = reg(8, 1, 4, R, Arch::X86);
        const auto Carried = reg(8, 2, 4, R, Arch::X86);
        const auto Scratch = reg(8, 3, 4, R, Arch::X86);
        const auto Middle = reg(8, 4, 4, R, Arch::X86);
        const auto Last = U == Argument ? reg(9, 1, 4, x86reg::RCX, Arch::X86)
                                        : reg(8, 5, 4, R, Arch::X86);
        Entry.Ops.push_back(unary(NdOp::COPY, Saved, Entry.Ops[1].Output));
        Loop.Preds = {0, 1, 2};
        Loop.Succs = {1, 2, 3};
        Loop.Phis = {{Carried, {{0, Saved}, {1, Carried}, {2, Scratch}}}};
        Loop.Ops.clear();
        Reset.Preds = {1};
        Reset.Succs = {1, 3, 4};
        Reset.Ops.push_back(
            unary(NdOp::COPY, Scratch, MedVar::makeConst(1, 4)));
        Merge.Preds = {1, 2};
        Merge.Succs = {4};
        Merge.Phis = {{Middle, {{1, Carried}, {2, Scratch}}}};
        Exit.Preds = {2, 3};
        Exit.Phis = {{Last, {{2, Scratch}, {3, Middle}}}};
        if (U == Load)
          Exit.Ops.push_back(
              unary(NdOp::LOAD, temp(10, 0, 4, Arch::X86), Last));
        if (U == Argument) {
          MedOp Call;
          Call.Opcode = NdOp::CALL;
          Call.addInput(MedVar::makeConst(0x2000, 4));
          Exit.Ops.push_back(Call);
        }
        if (Reverse)
          std::reverse(F.Blocks.begin() + 1, F.Blocks.end());

        detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
        EXPECT_EQ(F.Params.size(), U == Dead ? 0u : 1u);
        EXPECT_EQ(F.IsVariadic, U != Dead);
      }
}

TEST(MedCallingConvX86Stack, PhiCycleOffsetsRemainSpecificToEachQueryRoot) {
  for (bool ReverseBlocks : {false, true}) {
    SCOPED_TRACE(ReverseBlocks);
    MedFunc F = alternatingArgumentAddresses();
    if (ReverseBlocks)
      std::reverse(F.Blocks.begin(), F.Blocks.end());

    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

    ASSERT_EQ(F.Params.size(), 2u);
    EXPECT_FALSE(F.IsVariadic);
    // The pointers swap on each iteration. Both incoming homes must be
    // initialized, and neither read can be replaced by one fixed parameter.
    EXPECT_EQ(F.MutableStackParamHomes,
              (std::vector<std::pair<int, int64_t>>{{0, 4}, {1, 8}}));
    const auto &Result = F.Blocks[ReverseBlocks ? 0 : 1];
    EXPECT_EQ(Result.Ops[0].Opcode, NdOp::LOAD);
    EXPECT_EQ(Result.Ops[1].Opcode, NdOp::LOAD);
  }
}

TEST(MedCallingConvX86Stack, WideReadCoversEveryWordOfEachChoice) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Ops = F.Blocks[1].Ops;
  Ops.resize(1);
  Ops.front().Output.Size = 8;

  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

  ASSERT_EQ(F.Params.size(), 3u);
  EXPECT_FALSE(F.IsVariadic);
  EXPECT_EQ(F.MutableStackParamHomes,
            (std::vector<std::pair<int, int64_t>>{{0, 4}, {1, 8}, {2, 12}}));
  EXPECT_EQ(F.Blocks[1].Ops.front().Opcode, NdOp::LOAD);
}

TEST(MedCallingConvX86Stack, AmbiguousEntryCannotSeedAlternatingAddresses) {
  MedFunc F = alternatingArgumentAddresses();
  F.Blocks[1].StartAddr = F.Entry;
  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
  EXPECT_TRUE(F.Params.empty());
  EXPECT_TRUE(F.MutableStackParamHomes.empty());
  EXPECT_EQ(F.Blocks[1].Ops.front().Opcode, NdOp::LOAD);
}

TEST(MedCallingConvX86Stack, IncompleteChoicesDoNotEstablishFixedArguments) {
  for (bool MissingSource : {false, true}) {
    SCOPED_TRACE(MissingSource);
    MedFunc F = alternatingArgumentAddresses();
    auto &Second = F.Blocks[1].Phis[1];
    if (MissingSource)
      Second.Args[1].second = temp(9, 0, 4, Arch::X86);
    else
      Second.Args[0].first =
          0; // Duplicate the entry edge and omit the backedge.
    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
    EXPECT_LT(F.Params.size(), 2u);
    EXPECT_EQ(F.Blocks[1].Ops[0].Opcode, NdOp::LOAD);
    EXPECT_EQ(F.Blocks[1].Ops[1].Opcode, NdOp::LOAD);
  }
}

TEST(MedCallingConvX86Stack, FixedReadAndDynamicWalkKeepBothKindsOfEvidence) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Body = F.Blocks[1];
  Body.Ops.resize(1);
  const auto Index = temp(9, 0, 4, Arch::X86);
  const auto Address = temp(10, 0, 4, Arch::X86);
  Body.Ops.push_back(
      binary(NdOp::INT_ADD, Address, Body.Phis[0].Output, Index));
  Body.Ops.push_back(unary(NdOp::LOAD, temp(11, 0, 4, Arch::X86), Address));

  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

  ASSERT_EQ(F.Params.size(), 2u);
  EXPECT_TRUE(F.IsVariadic);
  EXPECT_EQ(F.VariadicOverflowBase, 12);
  EXPECT_EQ(F.Blocks[1].Ops[0].Opcode, NdOp::LOAD);
  EXPECT_EQ(F.Blocks[1].Ops[2].Opcode, NdOp::LOAD);
}

TEST(MedCallingConvX86Stack, PointerStoreDoesNotProveAnIncomingRead) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Body = F.Blocks[1];
  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Body.Phis[0].Output);
  Store.addInput(MedVar::makeConst(1, 4));
  Body.Ops = {Store};
  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);
  EXPECT_LT(F.Params.size(), 2u);
  EXPECT_EQ(F.Blocks[1].Ops.front().Opcode, NdOp::STORE);
}

TEST(MedCallingConvX86Stack,
     OnlySelectedWordsNeedHomesUnlessTheAddressEscapes) {
  for (bool Escapes : {false, true}) {
    SCOPED_TRACE(Escapes);
    MedFunc F = alternatingArgumentAddresses();
    F.Blocks[0].Ops.back().Inputs[1] = MedVar::makeConst(16, 4);
    if (!Escapes)
      F.Blocks[1].Ops.resize(2);

    detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

    ASSERT_EQ(F.Params.size(), 4u);
    EXPECT_FALSE(F.IsVariadic);
    if (Escapes)
      EXPECT_EQ(F.MutableStackParamHomes,
                (std::vector<std::pair<int, int64_t>>{
                    {0, 4}, {1, 8}, {2, 12}, {3, 16}}));
    else
      EXPECT_EQ(F.MutableStackParamHomes,
                (std::vector<std::pair<int, int64_t>>{{0, 4}, {3, 16}}));
  }
}

TEST(MedCallingConvX86Stack,
     WideWriteProtectsAdjacentReadWithoutAddingParameters) {
  MedFunc F = alternatingArgumentAddresses();
  auto &Entry = F.Blocks[0];
  Entry.Ops.back().Inputs[1] = MedVar::makeConst(16, 4);
  const auto Adjacent = temp(12, 0, 4, Arch::X86);
  Entry.Ops.push_back(binary(NdOp::INT_ADD, Adjacent, Entry.Ops.front().Output,
                             MedVar::makeConst(8, 4)));
  auto &Body = F.Blocks[1];
  Body.Ops.resize(1);
  MedOp Store;
  Store.Opcode = NdOp::STORE;
  Store.addInput(Body.Phis[1].Output);
  Store.addInput(MedVar::makeConst(0, 8));
  Body.Ops.push_back(Store);
  Body.Ops.push_back(unary(NdOp::LOAD, temp(13, 0, 4, Arch::X86), Adjacent));

  detectCdeclStackParams(F, Arch::X86, BinaryFormat::ELF);

  ASSERT_EQ(F.Params.size(), 4u);
  EXPECT_FALSE(F.IsVariadic);
  EXPECT_EQ(F.MutableStackParamHomes,
            (std::vector<std::pair<int, int64_t>>{{0, 4}, {1, 8}, {3, 16}}));
  EXPECT_EQ(F.Blocks[1].Ops[2].Opcode, NdOp::LOAD);
}

} // namespace
