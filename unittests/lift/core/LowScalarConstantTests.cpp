//===- LowScalarConstantTests.cpp - Exact LowIR arithmetic facts ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compare bounded scalar facts with concrete fixed-width execution.

#include "../../../lib/ir/low/LowScalarTargets.h"
#include "gtest/gtest.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/NdOpEmulator.h"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

std::optional<uint64_t> constant(const NdVar &Value) {
  return Value.isConst() ? std::optional<uint64_t>{Value.Offset} : std::nullopt;
}

LowFunc entryValueJoin() {
  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(4);
  for (int I = 0; I != 4; ++I) {
    auto &Block = F.Blocks[I];
    Block.Id = I;
    Block.StartAddr = F.Entry + 16 * I;
  }
  F.Blocks[0].Succs = {1, 2};
  for (int I : {1, 2}) {
    auto &Block = F.Blocks[I];
    Block.Preds = {0};
    Block.Succs = {3};
    LowOp Op;
    Op.Addr = Block.StartAddr;
    Op.Opcode = NdOp::COPY;
    Op.Output = NdVar::reg(160, 8);
    Op.addInput(NdVar::cst(0x4000, 8));
    Block.Ops.push_back(Op);
  }
  F.Blocks[3].Preds = {1, 2, 3};
  F.Blocks[3].Succs = {3};
  return F;
}

TEST(ScalarEntryValues, JoinsLoopsAndBlockOrderKeepEveryIncomingValue) {
  for (bool Reverse : {false, true})
    for (bool Different : {false, true}) {
      SCOPED_TRACE(Reverse);
      SCOPED_TRACE(Different);
      auto F = entryValueJoin();
      if (Different)
        F.Blocks[2].Ops[0].Inputs[0].Offset = 0x4020;
      if (Reverse)
        std::reverse(F.Blocks.begin(), F.Blocks.end());
      const auto *Join = F.blockFor(0x1030);
      ASSERT_NE(Join, nullptr);
      size_t Work = 10000;
      const auto Values = finiteScalarBlockEntryValues(
          F, {{Join, {NdVar::reg(160, 8), NdVar::reg(161, 1)}}}, &Work);
      ASSERT_TRUE(Values);
      ASSERT_TRUE(Values->contains(Join));
      const auto &Rows = Values->at(Join);
      ASSERT_EQ(Rows.size(), 2u);
      EXPECT_EQ(Rows[0].second, Different
                                    ? (std::vector<uint64_t>{0x4000, 0x4020})
                                    : (std::vector<uint64_t>{0x4000}));
      EXPECT_EQ(Rows[1].second, (std::vector<uint64_t>{0x40}));
    }
}

TEST(ScalarEntryValues, ProductsReadBothInputsBeforeAliasingWrite) {
  auto F = entryValueJoin();
  F.Blocks[2].Ops.front().Inputs[0].Offset = 0x4020;
  auto &Join = F.Blocks[3];
  Join.Preds = {1, 2};
  Join.Succs = {4};
  LowOp Xor;
  Xor.Addr = Join.StartAddr;
  Xor.Opcode = NdOp::INT_XOR;
  Xor.Output = NdVar::reg(160, 8);
  Xor.addInput(Xor.Output);
  Xor.addInput(Xor.Output);
  Join.Ops.push_back(Xor);
  auto &Exit = F.Blocks.emplace_back();
  Exit.Id = 4;
  Exit.StartAddr = 0x1040;
  Exit.Preds = {3};
  const LowScalarEntryQueries Queries{
      {&Exit, {Xor.Output, NdVar::reg(160, 1), NdVar::reg(161, 1)}}};

  // The scalar cover forms the independent product even when both operands
  // name the same register. Only the high-byte slice collapses to one value.
  const auto Exact = finiteScalarBlockEntryValues(F, Queries);
  ASSERT_TRUE(Exact && Exact->contains(&Exit));
  const auto &Rows = Exact->at(&Exit);
  ASSERT_EQ(Rows.size(), 3u);
  EXPECT_EQ(Rows[0].second, (std::vector<uint64_t>{0, 0x20}));
  EXPECT_EQ(Rows[1].second, Rows[0].second);
  EXPECT_EQ(Rows[2].second, (std::vector<uint64_t>{0}));
  const auto Candidates = conditionalScalarEntryCandidates(F, Queries);
  ASSERT_TRUE(Candidates);
  EXPECT_EQ(Candidates->Entries, *Exact);

  // Layout and roots cost 10, the four transfers and exit cost 34,
  // and the entry scan and requested slices cost 13. Charge all four
  // input pairs, not just the two distinct outputs.
  size_t Work = 57;
  EXPECT_EQ(finiteScalarBlockEntryValues(F, Queries, &Work), Exact);
  EXPECT_EQ(Work, 0u);
  Work = 56;
  EXPECT_FALSE(finiteScalarBlockEntryValues(F, Queries, &Work));
  EXPECT_EQ(Work, 0u);
}

TEST(ScalarEntryValues, JoinedSubmasksKeepOnlyCompleteSlices) {
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    auto F = entryValueJoin();
    if (Reverse)
      std::reverse(F.Blocks[0].Succs.begin(), F.Blocks[0].Succs.end());
    // Both paths supply bounded covers for the first two registers. The
    // third is known on just one path and cannot survive the join.
    for (int I : {1, 2}) {
      auto &Arm = F.Blocks[I];
      Arm.Ops.clear();
      for (unsigned N = 0; N != (I == 1 ? 3u : 2u); ++N) {
        LowOp Op;
        Op.Addr = Arm.StartAddr;
        Op.Opcode = NdOp::INT_AND;
        Op.Output = NdVar::reg(160 + 8 * N, 8);
        Op.addInput(NdVar::reg(80, 8));
        const unsigned Mask = I == 1 ? 31 : (N == 0 ? 3 : 32);
        Op.addInput(NdVar::cst(Mask, 8));
        Arm.Ops.push_back(Op);
      }
    }
    const auto &Join = F.Blocks[3];
    const LowScalarEntryQueries Queries{
        {&Join, {NdVar::reg(160, 8), NdVar::reg(168, 8), NdVar::reg(176, 8)}}};
    const auto Result = finiteScalarBlockEntryValues(F, Queries);
    ASSERT_TRUE(Result && Result->contains(&Join));
    const auto &Rows = Result->at(&Join);
    // The second union contains 33 values: drop it, never truncate it.
    ASSERT_EQ(Rows.size(), 1u);
    EXPECT_EQ(Rows.front().first, NdVar::reg(160, 8));
    ASSERT_EQ(Rows.front().second.size(), 32u);
    for (unsigned I = 0; I != 32; ++I)
      EXPECT_EQ(Rows.front().second[I], I);
  }
}

TEST(ScalarEntryValues, UnknownPathsRootsAndClobbersSupplyNoEntryValue) {
  for (unsigned Kind = 0; Kind < 8; ++Kind) {
    SCOPED_TRACE(Kind);
    auto F = entryValueJoin();
    auto &Arm = F.Blocks[2];
    auto &Join = F.Blocks[3];
    if (Kind == 0)
      Arm.Ops.clear();
    if (Kind == 1)
      F.ModuleAnalysisRoots.insert(Join.StartAddr);
    if (Kind == 2)
      F.OrdinaryModuleAnalysisRoots.insert(Join.StartAddr);
    if (Kind == 3)
      Join.ExceptionalPreds.emplace_back();
    if (Kind >= 4) {
      LowOp Op;
      Op.Addr = Arm.StartAddr + 4;
      Op.Opcode = Kind == 4   ? NdOp::CALL
                  : Kind == 5 ? NdOp::INDIR_CALL
                  : Kind == 6 ? NdOp::INTRINSIC
                              : NdOp::COPY;
      if (Kind == 7) {
        Op.Output = NdVar::reg(161, 1);
        Op.addInput(NdVar::reg(80, 1));
      } else
        Op.addInput(NdVar::cst(0x2000, 8));
      Arm.Ops.push_back(Op);
    }
    size_t Work = 10000;
    const auto Values =
        finiteScalarBlockEntryValues(F, {{&Join, {NdVar::reg(160, 8)}}}, &Work);
    ASSERT_TRUE(Values);
    EXPECT_TRUE(Values->empty());
  }
}

TEST(ScalarEntryValues, NumericFragmentsGrantNoComputedCodeAuthority) {
  auto F = entryValueJoin();
  for (int I : {1, 2})
    F.Blocks[I].Ops.front().Inputs[0] = NdVar::addressFragment(0x4000, 8);
  auto &Join = F.Blocks[3];
  LowOp Branch;
  Branch.Addr = Join.StartAddr;
  Branch.Opcode = NdOp::INDIR_BR;
  Branch.addInput(NdVar::reg(160, 8));
  Join.Ops.push_back(Branch);
  const LowScalarEntryQueries Queries{{&Join, {NdVar::reg(160, 8)}}};
  const auto Complete = finiteScalarBlockEntryValues(F, Queries);
  ASSERT_TRUE(Complete);
  ASSERT_TRUE(Complete->contains(&Join));
  EXPECT_EQ(Complete->at(&Join).front().second,
            (std::vector<uint64_t>{0x4000}));
  size_t Work = 1;
  EXPECT_FALSE(finiteScalarBlockEntryValues(F, Queries, &Work));
  EXPECT_EQ(finiteScalarBlockEntryValues(F, Queries), Complete);
  Work = 10000;
  const auto Code = finiteScalarBranchTargets(F, Work);
  ASSERT_TRUE(Code);
  EXPECT_FALSE(Code->contains(Branch.Addr));
}

TEST(ScalarEntryValues, CallCandidatesRemainSeparateFromExactFacts) {
  for (bool Reverse : {false, true})
    for (unsigned Kind = 0; Kind != 7; ++Kind) {
      SCOPED_TRACE(Reverse);
      SCOPED_TRACE(Kind);
      auto F = entryValueJoin();
      for (int Arm : {1, 2}) {
        LowOp Call;
        Call.Addr = F.Blocks[Arm].StartAddr + 4;
        Call.Opcode = Kind == 1   ? NdOp::INDIR_CALL
                      : Kind == 2 ? NdOp::INTRINSIC
                                  : NdOp::CALL;
        Call.addInput(NdVar::cst(0x2000, 8));
        F.Blocks[Arm].Ops.push_back(Call);
      }
      if (Kind == 3)
        F.ModuleAnalysisRoots.insert(0x1030);
      if (Kind == 4)
        F.Blocks[3].ExceptionalPreds.emplace_back();
      if (Kind == 5) {
        LowOp Write;
        Write.Addr = F.Blocks[2].StartAddr + 8;
        Write.Opcode = NdOp::COPY;
        Write.Output = NdVar::reg(162, 1);
        Write.addInput(NdVar::reg(80, 1));
        F.Blocks[2].Ops.push_back(Write);
      }
      if (Kind == 6)
        F.Blocks[2].Ops.front().Inputs[0] = NdVar::cst(0x4020, 8);
      if (Reverse)
        std::reverse(F.Blocks.begin(), F.Blocks.end());
      auto *Join = F.blockFor(0x1030);
      ASSERT_NE(Join, nullptr);
      const LowScalarEntryQueries Queries{{Join, {NdVar::reg(160, 8)}}};
      const auto Before = finiteScalarBlockEntryValues(F, Queries);
      ASSERT_TRUE(Before);
      EXPECT_TRUE(Before->empty());
      const auto Candidates = conditionalScalarEntryCandidates(F, Queries);
      ASSERT_TRUE(Candidates);
      if (Kind == 0 || Kind == 1 || Kind == 6) {
        ASSERT_TRUE(Candidates->Entries.contains(Join));
        EXPECT_EQ(Candidates->Entries.at(Join).front().second,
                  Kind == 6 ? (std::vector<uint64_t>{0x4000, 0x4020})
                            : (std::vector<uint64_t>{0x4000}));
      } else
        EXPECT_TRUE(Candidates->Entries.empty());
      EXPECT_EQ(finiteScalarBlockEntryValues(F, Queries), Before);
      LowOp Branch;
      Branch.Addr = Join->StartAddr;
      Branch.Opcode = NdOp::INDIR_BR;
      Branch.addInput(NdVar::reg(160, 8));
      Join->Ops.push_back(Branch);
      size_t Work = 10000;
      const auto Targets = finiteScalarBranchTargets(F, Work);
      ASSERT_TRUE(Targets);
      EXPECT_TRUE(Targets->empty());
    }
}

TEST(ScalarEntryValues, IncompleteBodiesAndGuardsNeverPublishAPrefix) {
  for (unsigned Kind = 0; Kind < 5; ++Kind) {
    SCOPED_TRACE(Kind);
    auto F = entryValueJoin();
    if (Kind == 0)
      F.TruncatedPathAddresses.push_back(0x1040);
    if (Kind == 1)
      F.UnsafeIndirectBranchAddresses.insert(0x1040);
    if (Kind == 2)
      F.UnsupportedInstructionAddresses.push_back(0x1040);
    if (Kind == 3) {
      auto &Arm = F.Blocks[2];
      LowOp Guard;
      Guard.Addr = Arm.StartAddr;
      Guard.Opcode = NdOp::COND_BR;
      Guard.addInput(NdVar::cst(Arm.StartAddr + 4, 8));
      Guard.addInput(NdVar::reg(96, 1));
      Arm.Ops.insert(Arm.Ops.begin(), Guard);
    }
    size_t Work = Kind == 4 ? 1 : 10000;
    EXPECT_FALSE(finiteScalarBlockEntryValues(
        F, {{&F.Blocks[3], {NdVar::reg(160, 8)}}}, &Work));
  }
}

LowOp binary(NdOp Opcode, uint16_t Width, uint64_t Left, uint64_t Right) {
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = NdVar::reg(0, Width);
  Op.NumInputs = 2;
  Op.Inputs[0] = NdVar::cst(Left, Width);
  Op.Inputs[1] = NdVar::cst(Right, Width);
  return Op;
}

LowOp unary(NdOp Opcode, uint16_t Width, uint64_t Value, uint16_t OutputWidth) {
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = NdVar::reg(0, OutputWidth);
  Op.NumInputs = 1;
  Op.Inputs[0] = NdVar::cst(Value, Width);
  return Op;
}

TEST(LowScalarConstant, OnlyNarrowLiteralsAreCoerced) {
  LowOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = NdVar::reg(0, 8);
  Add.addInput(NdVar::cst(0x101, 1));
  Add.addInput(NdVar::cst(0x10002, 2));
  EXPECT_EQ(lowScalarConstantResult(Add, constant), 3u);
  for (unsigned I : {0u, 1u}) {
    auto Mixed = Add;
    Mixed.Inputs[I] = NdVar::reg(8, 8);
    const auto Read = [](const NdVar &V) -> std::optional<uint64_t> {
      if (V.Size != 8)
        return std::nullopt;
      return V.isReg() ? 42 : V.Offset;
    };
    EXPECT_EQ(lowScalarConstantResult(Mixed, Read), I == 0 ? 44u : 43u);
    Mixed.Inputs[I].Size = 1;
    EXPECT_FALSE(lowScalarConstantResult(Mixed, Read));
  }
}

TEST(LowScalarConstant, SelectReadsOnlyTheChosenWord) {
  LowOp Op;
  Op.Opcode = NdOp::SELECT;
  Op.Output = NdVar::reg(0, 4);
  Op.addInput(NdVar::scalar(0x100, 4));
  Op.addInput(NdVar::scalar(17, 4));
  Op.addInput(NdVar::reg(8, 4));
  EXPECT_EQ(lowScalarConstantResult(Op, constant), 17u);
  Op.Inputs[0] = NdVar::scalar(0, 1);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  std::swap(Op.Inputs[1], Op.Inputs[2]);
  EXPECT_EQ(lowScalarConstantResult(Op, constant), 17u);
  Op.Inputs[0] = NdVar::reg(16, 1);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Inputs[0] = NdVar::scalar(0, 1);
  Op.Inputs[1].Size = 2;
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
}

TEST(LowScalarConstant, ComparisonsUseTheOperandWidth) {
  const BinaryImage Image;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const uint64_t Sign = uint64_t{1} << (8 * Width - 1);
    for (const auto Predicate :
         {NdOp::INT_EQUAL, NdOp::INT_NOTEQUAL, NdOp::INT_LESS,
          NdOp::INT_LESSEQUAL, NdOp::INT_SLESS, NdOp::INT_SLESSEQUAL}) {
      for (uint64_t Left : {uint64_t{0}, Sign - 1, Sign, UINT64_MAX})
        for (uint64_t Right : {uint64_t{0}, Sign - 1, Sign, UINT64_MAX}) {
          SCOPED_TRACE(::testing::Message()
                       << unsigned(Predicate) << ':' << Width << ':' << Left
                       << ':' << Right);
          auto Op = binary(Predicate, Width, Left, Right);
          Op.Output = NdVar::reg(0, 1);
          NdOpEmulator Emulator(Image);
          ASSERT_TRUE(Emulator.step(Op));
          const auto Expected = Emulator.getRegister(0);
          ASSERT_TRUE(Expected);
          EXPECT_EQ(compareLowIntegers(Predicate, Width, Left, Right),
                    bool(*Expected & 1));
          EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected & 1);
        }
    }
  }
  EXPECT_FALSE(compareLowIntegers(NdOp::INT_LESS, 0, 0, 1));
  EXPECT_FALSE(compareLowIntegers(NdOp::INT_LESS, 9, 0, 1));
  EXPECT_FALSE(compareLowIntegers(NdOp::INT_SBOR, 4, 0, 1));
}

TEST(LowScalarConstant, UnaryResultsMatchConcreteFixedWidthExecution) {
  for (uint16_t Width : {1, 2, 4, 8}) {
    const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
    for (NdOp Opcode : {NdOp::INT_NOT, NdOp::INT_NEGATE, NdOp::INT_NEG2})
      for (uint64_t Value :
           {uint64_t{0}, uint64_t{1}, Mask >> 1, uint64_t{1} << (Width * 8 - 1),
            Mask, UINT64_MAX}) {
        SCOPED_TRACE(::testing::Message()
                     << Width << ':' << unsigned(Opcode) << ':' << Value);
        const auto Op = unary(Opcode, Width, Value, Width);
        NdOpEmulator Emulator(BinaryImage{});
        ASSERT_TRUE(Emulator.step(Op));
        const auto Expected = Emulator.getRegister(0);
        ASSERT_TRUE(Expected);
        EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected & Mask);
      }
  }
}

TEST(LowScalarConstant, SignExtensionMatchesConcreteExecution) {
  for (uint16_t Width : {1, 2, 4, 8})
    for (uint16_t OutputWidth : {1, 2, 4, 8}) {
      if (OutputWidth < Width)
        continue;
      const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
      const uint64_t OutputMask = UINT64_MAX >> ((8 - OutputWidth) * 8);
      for (uint64_t Value :
           {uint64_t{0}, uint64_t{1}, Mask >> 1, uint64_t{1} << (Width * 8 - 1),
            Mask, UINT64_MAX}) {
        SCOPED_TRACE(::testing::Message()
                     << Width << ':' << OutputWidth << ':' << Value);
        const auto Op = unary(NdOp::INT_SEXT, Width, Value, OutputWidth);
        NdOpEmulator Emulator(BinaryImage{});
        ASSERT_TRUE(Emulator.step(Op));
        const auto Expected = Emulator.getRegister(0);
        ASSERT_TRUE(Expected);
        EXPECT_EQ(lowScalarConstantResult(Op, constant),
                  *Expected & OutputMask);
      }
    }
}

TEST(LowScalarConstant, InvalidUnaryOperationsNeverCreateFacts) {
  for (NdOp Opcode :
       {NdOp::INT_NOT, NdOp::INT_NEGATE, NdOp::INT_NEG2, NdOp::INT_SEXT})
    for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
      auto Op = unary(Opcode, 4, UINT32_MAX, 4);
      switch (Mutation) {
      case 0:
        Op.Inputs[0] = NdVar::reg(8, 4);
        break;
      case 1:
        Op.Inputs[0].Size = 0;
        break;
      case 2:
        Op.Inputs[0].Size = 8;
        break;
      case 3:
        Op.Output.Size = 0;
        break;
      case 4:
        Op.Output.Size = 16;
        break;
      case 5:
        Op.NumInputs = 2;
        break;
      case 6:
        Op.Output = NdVar::cst(0, 4);
        break;
      }
      EXPECT_FALSE(lowScalarConstantResult(Op, constant));
    }
  for (NdOp Opcode : {NdOp::INT_NOT, NdOp::INT_NEGATE, NdOp::INT_NEG2})
    EXPECT_FALSE(lowScalarConstantResult(unary(Opcode, 4, 1, 8), constant));
}

TEST(LowScalarConstant, SubbytesKeepsExactlyTheRequestedRegisterBytes) {
  constexpr uint64_t Value = UINT64_C(0xfedcba9876543210);
  for (uint16_t Width = 1; Width <= 8; ++Width)
    for (uint16_t ResultWidth = 1; ResultWidth <= Width; ++ResultWidth)
      for (uint16_t Byte = 0; Byte <= Width - ResultWidth; ++Byte) {
        SCOPED_TRACE(::testing::Message()
                     << Width << ':' << ResultWidth << ':' << Byte);
        auto Op = binary(NdOp::SUBBYTES, Width, Value, Byte);
        Op.Inputs[1].Size = 4;
        Op.Output.Size = ResultWidth;
        NdOpEmulator Emulator(BinaryImage{});
        ASSERT_TRUE(Emulator.step(Op));
        const auto Expected = Emulator.getRegister(0);
        ASSERT_TRUE(Expected);
        const uint64_t Mask = UINT64_MAX >> ((8 - ResultWidth) * 8);
        EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected & Mask);
      }
}

TEST(LowScalarConstant, SubbytesNeedsAKnownInBoundsSlice) {
  auto Op = binary(NdOp::SUBBYTES, 8, UINT64_MAX, 5);
  Op.Output.Size = 4;
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Inputs[1] = NdVar::cst(UINT64_MAX, 8);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Inputs[1] = NdVar::reg(16, 4);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  const auto Zero = [](const NdVar &) { return std::optional<uint64_t>{0}; };
  EXPECT_FALSE(lowScalarConstantResult(Op, Zero));
  Op.Inputs[1] = NdVar::addressFragment(1, 4);
  EXPECT_FALSE(lowScalarConstantResult(Op, Zero));
  Op.Inputs[1] = NdVar::cst(0, 4);
  Op.Inputs[0] = NdVar::reg(8, 8);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Inputs[0] = NdVar::cst(0, 2);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
}

TEST(LowScalarConstant, SelfDifferenceDoesNotNeedAnIncomingConstant) {
  for (uint16_t Width = 1; Width <= sizeof(uint64_t); ++Width)
    for (bool Temporary : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Width << ':' << Temporary);
      auto Op = binary(NdOp::INT_SUB, Width, 0, 0);
      Op.Inputs[0] = Op.Inputs[1] =
          Temporary ? NdVar::tmp(8, Width) : NdVar::reg(8, Width);
      EXPECT_EQ(lowScalarConstantResult(Op, constant), 0u);
      for (uint64_t Byte = 0; Byte != 256; ++Byte) {
        NdOpEmulator Emulator(BinaryImage{});
        auto Seed = unary(NdOp::COPY, Width,
                          Byte * UINT64_C(0x0101010101010101), Width);
        Seed.Output = Op.Inputs[0];
        ASSERT_TRUE(Emulator.step(Seed));
        ASSERT_TRUE(Emulator.step(Op));
        EXPECT_EQ(Emulator.getRegister(0), 0u);
      }
    }
}

TEST(LowScalarConstant, SelfDifferenceRequiresTheSameScalarOccurrence) {
  for (bool Temporary : {false, true})
    for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Temporary << ':' << Mutation);
      auto Op = binary(NdOp::INT_SUB, 4, 0, 0);
      Op.Inputs[0] = Op.Inputs[1] =
          Temporary ? NdVar::tmp(8, 4) : NdVar::reg(8, 4);
      switch (Mutation) {
      case 0:
        ++Op.Inputs[1].Offset;
        break;
      case 1:
        Op.Inputs[1] = Temporary ? NdVar::reg(8, 4) : NdVar::tmp(8, 4);
        break;
      case 2:
        Op.Inputs[1].Size = 2;
        break;
      case 3:
        Op.Output.Size = 8;
        break;
      case 4:
        Op.Output.Size = Op.Inputs[0].Size = Op.Inputs[1].Size = 16;
        break;
      case 5:
        Op.NumInputs = 1;
        break;
      case 6:
        Op.Inputs[0] = Op.Inputs[1] = NdVar::ram(8, 4);
        break;
      }
      EXPECT_FALSE(lowScalarConstantResult(Op, constant));
    }
}

TEST(LowScalarConstant, SignedSubtractionOverflowUsesTheOperandWidth) {
  for (uint16_t Width = 1; Width <= 8; ++Width) {
    const uint64_t Sign = uint64_t{1} << (Width * 8 - 1);
    const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
    const std::array<uint64_t, 7> Values{
        0, 1, Sign - 1, Sign, Mask, UINT64_MAX, 0xc0000040};
    for (uint64_t Left : Values)
      for (uint64_t Right : Values) {
        SCOPED_TRACE(::testing::Message()
                     << Width << ':' << Left << ':' << Right);
        auto Op = binary(NdOp::INT_SBOR, Width, Left, Right);
        Op.Output.Size = 1;
        NdOpEmulator Emulator(BinaryImage{});
        ASSERT_TRUE(Emulator.step(Op));
        const auto Expected = Emulator.getRegister(0);
        ASSERT_TRUE(Expected);
        EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected);
      }
  }
}

TEST(LowScalarConstant, SignedSubtractionOverflowRequiresTwoKnownOperands) {
  auto Op = binary(NdOp::INT_SBOR, 4, 0x80000000, 1);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Output.Size = 1;
  Op.Inputs[1].Size = 2;
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Inputs[1] = NdVar::reg(8, 4);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  Op.Inputs[1] = NdVar::cst(0, 4);
  Op.Inputs[0] = NdVar::reg(8, 4);
  EXPECT_FALSE(lowScalarConstantResult(Op, constant));
}

TEST(LowScalarConstant, MultiplicationMatchesConcreteFixedWidthExecution) {
  for (uint16_t Width : {1, 2, 4, 8})
    for (uint64_t Left : {uint64_t{0}, uint64_t{1}, uint64_t{4},
                          uint64_t{0x80000000}, UINT64_MAX})
      for (uint64_t Right : {uint64_t{0}, uint64_t{1}, uint64_t{3},
                             uint64_t{0x80000000}, UINT64_MAX}) {
        SCOPED_TRACE(::testing::Message()
                     << Width << ':' << Left << ':' << Right);
        const auto Op = binary(NdOp::INT_MULT, Width, Left, Right);
        NdOpEmulator Emulator(BinaryImage{});
        ASSERT_TRUE(Emulator.step(Op));
        const auto Expected = Emulator.getRegister(0);
        ASSERT_TRUE(Expected);
        const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
        EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected & Mask);
      }
}

TEST(LowScalarConstant, ShiftsMatchDeclaredWidthAndSaturatingCounts) {
  for (uint16_t Width : {1, 2, 4, 8}) {
    const uint64_t Bits = Width * 8;
    const uint64_t Mask = UINT64_MAX >> (64 - Bits);
    for (NdOp Opcode : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR})
      for (uint64_t Value : {uint64_t{0}, uint64_t{1}, uint64_t{4},
                             uint64_t{1} << (Bits - 1), Mask, UINT64_MAX})
        for (uint64_t Count :
             {uint64_t{0}, uint64_t{1}, Bits - 1, Bits, Bits + 1, UINT64_MAX}) {
          SCOPED_TRACE(::testing::Message() << Width << ':' << unsigned(Opcode)
                                            << ':' << Value << ':' << Count);
          const auto Op = binary(Opcode, Width, Value, Count);
          NdOpEmulator Emulator(BinaryImage{});
          ASSERT_TRUE(Emulator.step(Op));
          const auto Expected = Emulator.getRegister(0);
          ASSERT_TRUE(Expected);
          EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected & Mask);
        }
  }
  EXPECT_EQ(lowScalarConstantResult(binary(NdOp::INT_LEFT, 4, 4, 0), constant),
            4u);
  EXPECT_EQ(
      lowScalarConstantResult(binary(NdOp::INT_RIGHT, 4, 4, 32), constant), 0u);
  EXPECT_EQ(lowScalarConstantResult(binary(NdOp::INT_ASHR, 4, 0x80000000, 32),
                                    constant),
            UINT32_MAX);
}

TEST(LowScalarConstant, UnknownOperandsAndMalformedWidthsStayUnknown) {
  for (NdOp Opcode :
       {NdOp::INT_MULT, NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR})
    for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << unsigned(Opcode) << ':' << Mutation);
      auto Op = binary(Opcode, 4, 4, 0);
      switch (Mutation) {
      case 0:
        Op.Inputs[0] = NdVar::reg(8, 4);
        break;
      case 1:
        Op.Inputs[1] = NdVar::reg(8, 4);
        break;
      case 2:
        Op.Inputs[0].Size = 0;
        break;
      case 3:
        Op.Inputs[1].Size = 8;
        break;
      case 4:
        Op.Output.Size = 0;
        break;
      case 5:
        Op.Output.Size = 16;
        break;
      case 6:
        Op.NumInputs = 1;
        break;
      case 7:
        Op.Output = NdVar::cst(0, 4);
        break;
      }
      EXPECT_FALSE(lowScalarConstantResult(Op, constant));
    }
}

TEST(LowScalarConstant, NarrowImmediatesAreZeroExtendedBeforeArithmetic) {
  for (NdOp Code : {NdOp::INT_ADD, NdOp::INT_SUB, NdOp::INT_MULT, NdOp::INT_AND,
                    NdOp::INT_OR, NdOp::INT_XOR, NdOp::INT_LEFT,
                    NdOp::INT_RIGHT, NdOp::INT_ASHR})
    for (uint16_t Width : {1, 2, 4}) {
      auto Op = binary(Code, 8, 0x123456789abc, UINT64_MAX);
      Op.Inputs[1].Size = Width;
      NdOpEmulator Emulator(BinaryImage{});
      ASSERT_TRUE(Emulator.step(Op));
      EXPECT_EQ(lowScalarConstantResult(Op, constant), Emulator.getRegister(0));
    }
  auto Op = binary(NdOp::INT_ADD, 8, 1, UINT64_MAX);
  Op.Inputs[1].Size = 1;
  EXPECT_EQ(lowScalarConstantResult(Op, constant), 256u);
}

TEST(LowScalarConstant, BitwiseAbsorbersMatchEveryConcreteByte) {
  for (uint16_t Width : {1, 2, 4, 8})
    for (NdOp Opcode : {NdOp::INT_AND, NdOp::INT_OR})
      for (bool Reverse : {false, true}) {
        const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
        const uint64_t Absorber = Opcode == NdOp::INT_AND ? 0 : Mask;
        auto Op = binary(Opcode, Width, Absorber, Absorber);
        Op.Inputs[Reverse ? 0 : 1] = NdVar::reg(8, Width);
        EXPECT_EQ(lowScalarConstantResult(Op, constant), Absorber);
        // The query knows nothing about the register. Independently execute
        // all byte patterns replicated across the declared operand width.
        for (uint64_t Byte = 0; Byte != 256; ++Byte) {
          NdOpEmulator Emulator(BinaryImage{});
          Emulator.setRegister(8, Byte * UINT64_C(0x0101010101010101));
          ASSERT_TRUE(Emulator.step(Op));
          const auto Value = Emulator.getRegister(0);
          ASSERT_TRUE(Value);
          EXPECT_EQ(*Value & Mask, Absorber);
        }
      }
}

TEST(LowScalarConstant, BitwisePartialMasksAndMalformedWidthsStayUnknown) {
  for (uint16_t Width : {1, 2, 4, 8})
    for (NdOp Opcode : {NdOp::INT_AND, NdOp::INT_OR})
      for (unsigned Mutation = 0; Mutation != 5; ++Mutation) {
        const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
        auto Op = binary(Opcode, Width, 0, Opcode == NdOp::INT_AND ? 0 : Mask);
        Op.Inputs[0] = NdVar::reg(8, Width);
        if (Mutation == 0)
          Op.Inputs[1].Offset = Opcode == NdOp::INT_AND ? Mask : 0;
        if (Mutation == 1)
          Op.Inputs[1].Offset = 1;
        if (Mutation == 2)
          Op.Inputs[0].Size = Width == 8 ? 4 : 8;
        if (Mutation == 3)
          Op.Inputs[1].Size = 0;
        if (Mutation == 4)
          Op.Output.Size = 0;
        EXPECT_FALSE(lowScalarConstantResult(Op, constant));
      }
}

TEST(LowScalarConstant, BitwiseNotMatchesConcreteFixedWidthExecution) {
  for (uint16_t Width = 1; Width <= 8; ++Width)
    for (uint64_t Byte = 0; Byte != 256; ++Byte) {
      SCOPED_TRACE(::testing::Message() << Width << ':' << Byte);
      LowOp Op;
      Op.Opcode = NdOp::INT_NOT;
      Op.Output = NdVar::reg(0, Width);
      // High carrier bits must not affect the declared result width.
      Op.addInput(NdVar::cst(Byte * UINT64_C(0x0101010101010101), Width));
      NdOpEmulator Emulator(BinaryImage{});
      ASSERT_TRUE(Emulator.step(Op));
      const auto Expected = Emulator.getRegister(0);
      ASSERT_TRUE(Expected);
      const uint64_t Mask = UINT64_MAX >> ((8 - Width) * 8);
      EXPECT_EQ(lowScalarConstantResult(Op, constant), *Expected & Mask);
    }
}

TEST(LowScalarConstant, BitwiseNotRejectsUnknownAndMalformedWidths) {
  for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
    SCOPED_TRACE(Mutation);
    LowOp Op;
    Op.Opcode = NdOp::INT_NOT;
    Op.Output = NdVar::reg(0, 4);
    Op.addInput(NdVar::cst(1, 4));
    switch (Mutation) {
    case 0:
      Op.Inputs[0] = NdVar::reg(8, 4);
      break;
    case 1:
      Op.Inputs[0].Size = 0;
      break;
    case 2:
      Op.Inputs[0].Size = 2;
      break;
    case 3:
      Op.Inputs[0].Size = 8;
      break;
    case 4:
      Op.Output.Size = 0;
      break;
    case 5:
      Op.Output.Size = 16;
      break;
    case 6:
      Op.NumInputs = 0;
      break;
    case 7:
      Op.addInput(NdVar::cst(1, 4));
      break;
    case 8:
      Op.Output = NdVar::cst(0, 4);
      break;
    }
    EXPECT_FALSE(lowScalarConstantResult(Op, constant));
  }
}
LowFunc registerCall(std::vector<LowOp> Setup, NdVar Target) {
  LowFunc Function;
  Function.Blocks.emplace_back();
  auto &Operations = Function.Blocks.back().Ops;
  Operations = std::move(Setup);
  for (size_t I = 0; I < Operations.size(); ++I) {
    Operations[I].Addr = 0x1000 + I;
    Operations[I].Seq = 0;
  }
  LowOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Addr = 0x2000;
  Call.Seq = 1;
  Call.addInput(Target);
  Operations.push_back(Call);
  return Function;
}

TEST(ConstantRegisterCall, ExactArithmeticRetainsTheOriginalOccurrence) {
  auto Seed = unary(NdOp::COPY, 8, 0x140001000, 8);
  auto Add = binary(NdOp::INT_ADD, 8, 0, 0x40);
  Add.Inputs[0] = Seed.Output;
  const auto Function = registerCall({Seed, Add}, Add.Output);
  const auto Targets = constantRegisterCallTargets(Function);
  ASSERT_EQ(Targets.size(), 1u);
  EXPECT_EQ(Targets.begin()->second, 0x140001040u);
  EXPECT_EQ(Targets.begin()->first,
            sourceCallOccurrenceKey(Function.Blocks.front().Ops.back()));
  EXPECT_FALSE(Targets.begin()->first.StaticTarget);
  EXPECT_EQ(Function.Blocks.front().Ops.back().Opcode, NdOp::INDIR_CALL);
}

TEST(ConstantRegisterCall, UnknownAndPartialWritesNeverRetainAStaleTarget) {
  const auto Seed = unary(NdOp::COPY, 8, 0x140001040, 8);
  for (const auto Opcode : {NdOp::COPY, NdOp::LOAD})
    for (const uint16_t Width : {1, 2, 4, 8, 16}) {
      SCOPED_TRACE(::testing::Message() << unsigned(Opcode) << ':' << Width);
      LowOp Overwrite;
      Overwrite.Opcode = Opcode;
      Overwrite.Output = NdVar::reg(0, Width);
      Overwrite.addInput(NdVar::reg(32, Width));
      EXPECT_TRUE(constantRegisterCallTargets(
                      registerCall({Seed, Overwrite}, Seed.Output))
                      .empty());
    }
  // Knowing only the low four bytes cannot identify an eight-byte target.
  auto Narrow = Seed;
  Narrow.Output.Size = Narrow.Inputs[0].Size = 4;
  EXPECT_TRUE(
      constantRegisterCallTargets(registerCall({Narrow}, Seed.Output)).empty());
}

TEST(ConstantRegisterCall, CallsAndOpaqueEffectsKillEarlierRegisterFacts) {
  const auto Seed = unary(NdOp::COPY, 8, 0x140001040, 8);
  for (const auto Opcode : {NdOp::CALL, NdOp::INDIR_CALL, NdOp::INTRINSIC}) {
    LowOp Effect;
    Effect.Opcode = Opcode;
    Effect.addInput(NdVar::cst(0x3000, 8));
    EXPECT_TRUE(
        constantRegisterCallTargets(registerCall({Seed, Effect}, Seed.Output))
            .empty());
  }
  auto Function = registerCall({Seed}, Seed.Output);
  const auto Call = Function.Blocks.front().Ops.back();
  Function.Blocks.front().Ops.pop_back();
  Function.Blocks.emplace_back();
  Function.Blocks.back().Ops.push_back(Call);
  EXPECT_TRUE(constantRegisterCallTargets(Function).empty());
}

TEST(ConstantRegisterCall, MemorySlotsAndReusedTemporariesAreNotCodeValues) {
  const auto Seed = unary(NdOp::COPY, 8, 0x140001040, 8);
  EXPECT_TRUE(constantRegisterCallTargets(
                  registerCall({Seed}, NdVar::cst(0x140001040, 8)))
                  .empty());
  auto Temp = Seed;
  Temp.Output = NdVar::tmp(0x10000, 8);
  EXPECT_TRUE(
      constantRegisterCallTargets(registerCall({Temp}, Temp.Output)).empty());
  auto SameInstruction = registerCall({Temp}, Temp.Output);
  SameInstruction.Blocks.front().Ops.front().Addr = 0x2000;
  EXPECT_EQ(constantRegisterCallTargets(SameInstruction).size(), 1u);
}

TEST(ConstantRegisterCall, ExhaustedWorkCannotPublishAPrefix) {
  const auto Seed = unary(NdOp::COPY, 8, 0x140001040, 8);
  auto Function = registerCall({Seed}, Seed.Output);
  ASSERT_EQ(constantRegisterCallTargets(Function).size(), 1u);
  Function.Blocks.emplace_back();
  Function.Blocks.back().Ops.resize(
      limits::ir::kConstantRegisterCallOperations);
  EXPECT_TRUE(constantRegisterCallTargets(Function).empty());
}

LowFunc directEdgeCall() {
  auto Seed = unary(NdOp::COPY, 8, 0x140001040, 8);
  auto F = registerCall({Seed}, Seed.Output);
  auto &Pred = F.Blocks.front();
  auto Call = Pred.Ops.back();
  Pred.Ops.pop_back();
  Pred.Id = 0;
  Pred.StartAddr = F.Entry = 0x1000;
  Pred.EndAddr = 0x1003;
  Pred.Succs = {1};
  LowOp Jump;
  Jump.Opcode = NdOp::BRANCH;
  Jump.Addr = 0x1001;
  Jump.addInput(NdVar::cst(0x2000, 8));
  Pred.Ops.push_back(Jump);
  LowInstructionBoundary Edge;
  Edge.Address = Jump.Addr;
  Edge.Size = 2;
  Edge.FirstOp = 1;
  Edge.OpCount = 1;
  Edge.Control = LowInstructionControl::Branch;
  Edge.ControlFlags = LowInstructionControlFlag::Branch;
  Edge.Immediate = 0x2000;
  Pred.InstructionBoundaries.push_back(Edge);
  F.Blocks.emplace_back();
  auto &Current = F.Blocks.back();
  Current.Id = 1;
  Current.StartAddr = Call.Addr;
  Current.EndAddr = Call.Addr + 2;
  Current.Preds = {0};
  Current.Ops = {Call};
  F.DecodedInstructionCount = F.LiftedInstructionCount = 3;
  return F;
}

TEST(ConstantRegisterCall, DirectPredecessorsAndCachedBodiesShareTheProof) {
  auto F = directEdgeCall();
  const auto Expected = constantRegisterCallTargets(F);
  ASSERT_EQ(Expected.size(), 1u);
  EXPECT_EQ(Expected.begin()->second, 0x140001040u);
  EXPECT_EQ(Expected.begin()->first,
            sourceCallOccurrenceKey(F.Blocks.back().Ops.front()));
  CallRegisterBody Cached;
  Cached.Blocks = F.Blocks;
  Cached.Complete = true;
  EXPECT_EQ(constantRegisterCallTargets(CallRegisterBodyView(Cached)),
            Expected);
  // AL and other physical register queries still use only their call block.
  const auto Value =
      constantRegisterValueAtCall(F, Expected.begin()->first, NdVar::reg(0, 8));
  EXPECT_TRUE(Value.OccurrenceFound);
  EXPECT_FALSE(Value.Value);
  auto &Edge = F.Blocks.front().InstructionBoundaries.back();
  Edge.Control = LowInstructionControl::None;
  Edge.ControlFlags = LowInstructionControlFlag::None;
  Edge.Immediate.reset();
  F.Blocks.front().EndAddr = F.Blocks.back().StartAddr;
  Edge.Address = F.Blocks.front().EndAddr - Edge.Size;
  F.Blocks.front().Ops.back().Addr = Edge.Address;
  EXPECT_EQ(constantRegisterCallTargets(F), Expected);
}

TEST(ConstantRegisterCall, BothArmsOfACompleteDirectForkInheritTheRegister) {
  auto F = directEdgeCall();
  auto &Other = F.Blocks.emplace_back();
  auto &Head = F.Blocks.front();
  auto &Taken = F.Blocks[1];
  Other.Id = 2;
  Other.StartAddr = Head.EndAddr;
  Other.EndAddr = Other.StartAddr + 2;
  Other.Preds = {Head.Id};
  Other.Ops = Taken.Ops;
  Other.Ops.front().Addr = Other.StartAddr;
  Head.Succs.push_back(Other.Id);
  auto &Edge = Head.InstructionBoundaries.back();
  Edge.ControlFlags = LowInstructionControlFlag::Branch |
                      LowInstructionControlFlag::Conditional;
  auto &Jump = Head.Ops.back();
  Jump.Opcode = NdOp::COND_BR;
  Jump.addInput(NdVar::reg(48, 1));
  F.DecodedInstructionCount = F.LiftedInstructionCount = 4;
  const auto Targets = constantRegisterCallTargets(F);
  ASSERT_EQ(Targets.size(), 2u);
  for (const auto *Arm : {&Taken, &Other})
    EXPECT_EQ(Targets.at(*sourceCallOccurrenceKey(Arm->Ops.front())),
              0x140001040u);
  std::reverse(Head.Succs.begin(), Head.Succs.end());
  EXPECT_EQ(constantRegisterCallTargets(F), Targets);
  Other.Preds.push_back(Taken.Id);
  auto One = constantRegisterCallTargets(F);
  ASSERT_EQ(One.size(), 1u);
  EXPECT_EQ(One.begin()->first, sourceCallOccurrenceKey(Taken.Ops.front()));
  Other.Preds.pop_back();
  for (unsigned Change = 0; Change < 11; ++Change) {
    SCOPED_TRACE(Change);
    auto Bad = F;
    auto &Pred = Bad.Blocks[0];
    auto &Last = Pred.InstructionBoundaries.back();
    if (Change == 0)
      Pred.Succs.pop_back();
    if (Change == 1)
      Pred.Succs[0] = Pred.Succs[1];
    if (Change == 2)
      Pred.Succs[0] = 8;
    if (Change == 3)
      Last.Immediate = Other.StartAddr;
    if (Change == 4)
      Bad.Blocks[2].StartAddr++;
    if (Change == 5)
      Bad.Blocks[2].Preds.clear();
    if (Change == 6)
      Last.DelaySlot = LowDelaySlot{};
    if (Change == 7)
      Last.ControlFlags |= LowInstructionControlFlag::InstructionGuard;
    if (Change == 8)
      Pred.Ops.back().Opcode = NdOp::BRANCH;
    if (Change == 9)
      Pred.Ops.back().Inputs[0] = NdVar::cst(0x3010, 8);
    if (Change == 10)
      Bad.Blocks[2].Preds.resize(limits::ir::kConstantRegisterCallOperations,
                                 1);
    EXPECT_TRUE(constantRegisterCallTargets(Bad).empty());
  }
}

TEST(ConstantRegisterCall,
     PredecessorProofRejectsAlternateStateAndStaleValues) {
  for (unsigned Mutation = 0; Mutation != 15; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto F = directEdgeCall();
    auto &Pred = F.Blocks.front();
    auto &Call = F.Blocks.back();
    if (Mutation == 0)
      F.ModuleAnalysisRoots.insert(Call.StartAddr);
    if (Mutation == 1)
      F.TruncatedPathAddresses.push_back(Call.StartAddr);
    if (Mutation == 2)
      Call.Preds.push_back(7);
    if (Mutation == 3)
      Pred.Succs.push_back(7);
    if (Mutation == 4)
      Pred.ExceptionalSuccs.emplace_back();
    if (Mutation == 5)
      Call.ExceptionalPreds.emplace_back();
    if (Mutation == 6)
      Pred.InstructionBoundaries.back().Immediate = 0x3000;
    if (Mutation == 7)
      Pred.InstructionBoundaries.back().ControlFlags =
          LowInstructionControlFlag::Indirect;
    if (Mutation == 8)
      Pred.InstructionBoundaries.back().ControlFlags =
          LowInstructionControlFlag::Conditional;
    if (Mutation == 9) {
      auto Unknown = unary(NdOp::COPY, 4, 0, 4);
      Unknown.Inputs[0] = NdVar::reg(32, 4);
      Unknown.Addr = 0x1001;
      Pred.Ops.insert(Pred.Ops.begin() + 1, Unknown);
      Pred.InstructionBoundaries.back().FirstOp = 2;
    }
    if (Mutation == 10) {
      auto Effect = Pred.Ops.back();
      Effect.Opcode = NdOp::CALL;
      Pred.Ops.insert(Pred.Ops.begin() + 1, Effect);
      Pred.InstructionBoundaries.back().FirstOp = 2;
    }
    if (Mutation == 11)
      Pred.InstructionBoundaries.back().Size = 0;
    if (Mutation == 12)
      Pred.InstructionBoundaries.back().Address = Pred.EndAddr;
    if (Mutation == 13)
      Pred.InstructionBoundaries.back().FirstOp = Pred.Ops.size() + 1;
    if (Mutation == 14)
      Pred.InstructionBoundaries.back().OpCount = 0;
    EXPECT_TRUE(constantRegisterCallTargets(F).empty());
  }
  auto F = directEdgeCall();
  F.Blocks.front().Preds = {1};
  F.Blocks.back().Succs = {0};
  auto Backedge = F.Blocks.front().InstructionBoundaries.back();
  Backedge.Address = F.Blocks.back().StartAddr;
  Backedge.FirstOp = 0;
  Backedge.OpCount = F.Blocks.back().Ops.size();
  Backedge.Immediate = F.Blocks.front().StartAddr;
  F.Blocks.back().InstructionBoundaries.push_back(Backedge);
  LowBlock Entry;
  Entry.Id = 2;
  Entry.StartAddr = F.Entry = 0x900;
  F.Blocks.insert(F.Blocks.begin(), Entry);
  EXPECT_TRUE(constantRegisterCallTargets(F).empty());
}

TEST(CallRegisterConstant, ExactOccurrenceAndRegisterByteWidths) {
  const auto Seed = unary(NdOp::COPY, 8, 0x1234567800000302, 8);
  auto Function = registerCall({Seed}, Seed.Output);
  for (const auto Opcode : {NdOp::CALL, NdOp::INDIR_CALL}) {
    auto &Call = Function.Blocks.front().Ops.back();
    Call.Opcode = Opcode;
    Call.Inputs[0] = Opcode == NdOp::CALL ? NdVar::cst(0x2000, 8) : Seed.Output;
    const auto Site = *sourceCallOccurrenceKey(Call);
    for (const uint16_t Width : {1, 2, 4, 8}) {
      const auto Result =
          constantRegisterValueAtCall(Function, Site, NdVar::reg(0, Width));
      EXPECT_TRUE(Result.OccurrenceFound);
      EXPECT_FALSE(Result.BudgetExceeded);
      EXPECT_EQ(Result.Value,
                Seed.Inputs[0].Offset & (UINT64_MAX >> ((8 - Width) * 8)));
    }
    auto Stale = Site;
    ++Stale.Sequence;
    EXPECT_FALSE(constantRegisterValueAtCall(Function, Stale, Seed.Output)
                     .OccurrenceFound);
  }
}

TEST(CallRegisterConstant, UpperByteWritesCannotInventOrEraseLowByteFacts) {
  const auto Seed = unary(NdOp::COPY, 8, 2, 8);
  auto Unknown = Seed;
  Unknown.Output = NdVar::reg(1, 1);
  Unknown.Inputs[0] = NdVar::reg(32, 1);
  auto Function = registerCall({Seed, Unknown}, Seed.Output);
  const auto Site =
      *sourceCallOccurrenceKey(Function.Blocks.front().Ops.back());
  EXPECT_EQ(constantRegisterValueAtCall(Function, Site, NdVar::reg(0, 1)).Value,
            2u);
  EXPECT_FALSE(constantRegisterValueAtCall(Function, Site, Seed.Output).Value);
  Function.Blocks.front().Ops[1].Output.Offset = 0;
  EXPECT_FALSE(
      constantRegisterValueAtCall(Function, Site, NdVar::reg(0, 1)).Value);
}

TEST(CallRegisterConstant,
     AmbiguousOccurrencesAndBudgetExhaustionDiscardFacts) {
  const auto Seed = unary(NdOp::COPY, 8, 0x140001040, 8);
  auto Function = registerCall({Seed}, Seed.Output);
  const auto Site =
      *sourceCallOccurrenceKey(Function.Blocks.front().Ops.back());
  ASSERT_TRUE(constantRegisterValueAtCall(Function, Site, Seed.Output).Value);
  auto Other = Function.Blocks.front();
  Other.Id = 1;
  Other.Ops.front().Inputs[0].Offset += 16;
  Function.Blocks.push_back(Other);
  EXPECT_TRUE(constantRegisterCallTargets(Function).empty());
  EXPECT_FALSE(constantRegisterValueAtCall(Function, Site, Seed.Output).Value);
  Function.Blocks.resize(1);
  Function.Blocks.emplace_back();
  Function.Blocks.back().Ops.resize(
      limits::ir::kConstantRegisterCallOperations -
      Function.Blocks.front().Ops.size());
  EXPECT_TRUE(constantRegisterValueAtCall(Function, Site, Seed.Output).Value);
  Function.Blocks.back().Ops.emplace_back();
  const auto Result = constantRegisterValueAtCall(Function, Site, Seed.Output);
  EXPECT_TRUE(Result.BudgetExceeded);
  EXPECT_FALSE(Result.Value);
}

TEST(CallRegisterConstant, PartialWritesMatchIndependentByteStorage) {
  for (bool KnownWrite : {false, true})
    for (unsigned Offset = 0; Offset != 24; ++Offset)
      for (unsigned Width : {1U, 2U, 4U, 8U, 16U}) {
        if (KnownWrite && Width > sizeof(uint64_t))
          continue;
        SCOPED_TRACE(KnownWrite);
        SCOPED_TRACE(Offset);
        SCOPED_TRACE(Width);
        std::array<uint8_t, 40> Bytes{};
        std::array<bool, 40> Known{};
        std::vector<LowOp> Setup;
        for (unsigned Base = 0; Base != 24; Base += 8) {
          uint64_t Bits = 0;
          for (unsigned I = 0; I != 8; ++I) {
            Bytes[Base + I] = 0x10 + Base + I;
            Known[Base + I] = true;
            Bits |= uint64_t{Bytes[Base + I]} << (I * 8);
          }
          auto Seed = unary(NdOp::COPY, 8, Bits, 8);
          Seed.Output.Offset = Base;
          Setup.push_back(Seed);
        }
        const uint64_t Bits = 0xfedcba9876543210;
        auto Write = unary(NdOp::COPY, Width, Bits, Width);
        Write.Output.Offset = Offset;
        if (!KnownWrite)
          Write.Inputs[0] = NdVar::reg(128, Width);
        Setup.push_back(Write);
        for (unsigned I = 0; I < Width; ++I) {
          Known[Offset + I] = KnownWrite;
          if (KnownWrite)
            Bytes[Offset + I] = static_cast<uint8_t>(Bits >> (I * 8));
        }
        const auto Function = registerCall(std::move(Setup), NdVar::reg(0, 8));
        const auto Site =
            *sourceCallOccurrenceKey(Function.Blocks.front().Ops.back());
        for (unsigned Begin = 0; Begin != 32; ++Begin)
          for (unsigned Size : {1U, 2U, 4U, 8U}) {
            std::optional<uint64_t> Expected = 0;
            for (unsigned I = 0; I < Size; ++I) {
              if (!Known[Begin + I]) {
                Expected.reset();
                break;
              }
              *Expected |= uint64_t{Bytes[Begin + I]} << (I * 8);
            }
            EXPECT_EQ(constantRegisterValueAtCall(Function, Site,
                                                  NdVar::reg(Begin, Size))
                          .Value,
                      Expected)
                << "read byte " << Begin << " width " << Size;
          }
      }
}

TEST(LowScalarConstant, AbsorbersRequireCurrentNumericBytes) {
  for (unsigned Mode = 0; Mode < 13; ++Mode) {
    SCOPED_TRACE(Mode);
    LowBlock Block;
    auto Set = unary(NdOp::COPY, 8, Mode == 1 ? 1 : 0, 8);
    Set.Addr = 0x1000;
    auto Mask = binary(NdOp::INT_AND, 8, 0, 0);
    Mask.Addr = 0x1004;
    Mask.Output = NdVar::tmp(TmpBase + 16, 8);
    Mask.Inputs[0] = NdVar::tmp(TmpBase + 8, 8);
    Mask.Inputs[1] = Set.Output;
    Block.Ops = {Set, Mask};
    if (Mode >= 2 && Mode <= 4) {
      LowOp Barrier;
      Barrier.Addr = 0x1002;
      Barrier.Opcode = Mode == 2   ? NdOp::CALL
                       : Mode == 3 ? NdOp::INDIR_CALL
                                   : NdOp::INTRINSIC;
      Block.Ops.insert(Block.Ops.begin() + 1, Barrier);
    }
    if (Mode == 5)
      Block.Ops.front().Inputs[0].Provenance =
          ConstantAddressProvenance::Address;
    if (Mode == 6) {
      auto Partial = unary(NdOp::COPY, 1, 1, 1);
      Partial.Output.Offset = 3;
      Block.Ops.insert(Block.Ops.begin() + 1, Partial);
    }
    if (Mode == 7 || Mode == 8) {
      Block.Ops.front().Output = NdVar::tmp(TmpBase, 8);
      Block.Ops.back().Inputs[1] = Block.Ops.front().Output;
      Block.Ops.back().Addr = Set.Addr;
      if (Mode == 8) {
        auto Partial = unary(NdOp::COPY, 1, 1, 1);
        Partial.Addr = Set.Addr;
        Partial.Output = NdVar::tmp(TmpBase + 3, 1);
        Block.Ops.insert(Block.Ops.begin() + 1, Partial);
      }
    }
    if (Mode == 9)
      Block.Ops.back().Inputs[1].Size = 4;
    if (Mode == 10)
      Block.Ops.front().MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    std::vector<LowBlock> Blocks{Block};
    if (Mode == 11) {
      Blocks.emplace_back();
      Blocks.back().Ops = {Blocks.front().Ops.back()};
      Blocks.front().Ops.pop_back();
    }
    size_t Remaining = Mode == 12 ? 0 : 128;
    const auto Absorbed = lowBlockAbsorbingConstants(Blocks, Remaining);
    EXPECT_EQ(Absorbed.size(), Mode == 0 || Mode == 7 ? 1u : 0u);
  }
}

} // namespace
