//===- MedConstantPropagationTests.cpp - Stable MedIR value propagation ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file Checks SSA value identity, widths, and bounded propagation.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#include <algorithm>
#include <initializer_list>
#include <limits>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

using namespace neverd;
namespace {
MedVar variable(int Id, uint16_t Size = 8) {
  MedVar Value;
  Value.Id = Id;
  Value.SSAVer = 1;
  Value.Size = Size;
  return Value;
}
MedOp operation(NdOp Opcode, MedVar Output, std::vector<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  for (const auto &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

TEST(MedConstantPropagation, SelfComparisonNeedsOneStableObservation) {
  for (auto Kind : {MedVar::Reg, MedVar::Temp, MedVar::Param, MedVar::Const})
    for (uint16_t Width : {1, 2, 4, 8}) {
      auto A = Kind == MedVar::Const ? MedVar::makeConst(19, Width)
                                     : variable(7, Width);
      A.Kind = Kind;
      for (NdOp Opcode :
           {NdOp::INT_EQUAL, NdOp::INT_LESSEQUAL, NdOp::INT_SLESSEQUAL})
        EXPECT_EQ(selfComparisonConstant(Opcode, A, A), true);
      for (NdOp Opcode : {NdOp::INT_NOTEQUAL, NdOp::INT_LESS, NdOp::INT_SLESS,
                          NdOp::INT_SBOR})
        EXPECT_EQ(selfComparisonConstant(Opcode, A, A), false);
      for (NdOp Opcode :
           {NdOp::INT_CARRY, NdOp::INT_SOVF, NdOp::INT_AND, NdOp::FLOAT_EQUAL})
        EXPECT_FALSE(selfComparisonConstant(Opcode, A, A));
    }

  const auto A = variable(7);
  for (unsigned Mutation = 0; Mutation < 6; ++Mutation) {
    auto Left = A;
    auto Right = A;
    switch (Mutation) {
    case 0:
      Left.Kind = Right.Kind = MedVar::Unspecified;
      break;
    case 1:
      Left.Id = Right.Id = -1;
      break;
    case 2:
      ++Right.SSAVer;
      break;
    case 3:
      Right.Kind = MedVar::Reg;
      Left.Kind = MedVar::Temp;
      break;
    case 4:
      Right.Size = 4;
      break;
    case 5:
      Left.Size = Right.Size = 0;
      break;
    }
    EXPECT_FALSE(selfComparisonConstant(NdOp::INT_EQUAL, Left, Right));
    EXPECT_FALSE(selfComparisonConstant(NdOp::INT_SBOR, Left, Right));
  }
}

MedFunc loop(MedVar Seed) {
  MedFunc Func;
  Func.Blocks.resize(4);
  for (int I = 0; I < 4; ++I)
    Func.Blocks[I].Id = I;
  auto &Entry = Func.Blocks[0];
  Entry.Succs = {1};
  Entry.Ops.push_back(operation(NdOp::COPY, variable(1, Seed.Size), {Seed}));
  auto &Header = Func.Blocks[1];
  Header.Preds = {0, 2};
  Header.Succs = {2, 3};
  Header.Phis.push_back(
      {variable(2, Seed.Size),
       {{0, variable(1, Seed.Size)}, {2, variable(3, Seed.Size)}}});
  auto &Backedge = Func.Blocks[2];
  Backedge.Preds = {1};
  Backedge.Succs = {1};
  Backedge.Ops.push_back(
      operation(NdOp::COPY, variable(3, Seed.Size), {variable(2, Seed.Size)}));
  auto &Exit = Func.Blocks[3];
  Exit.Preds = {1};
  Exit.Ops.push_back(operation(NdOp::RETURN, {}, {variable(2, Seed.Size)}));
  return Func;
}
MedBlock &block(MedFunc &Func, int Id) {
  return *std::find_if(Func.Blocks.begin(), Func.Blocks.end(),
                       [&](const auto &Block) { return Block.Id == Id; });
}
const MedVar &result(MedFunc &Func) {
  return block(Func, 3).Ops.back().Inputs[0];
}

TEST(MedConstantPropagation,
     SeededCyclesConvergeIndependentlyOfTraversalOrder) {
  for (uint16_t Size : {1, 2, 4, 8})
    for (bool ReverseBlocks : {false, true})
      for (bool ReverseArguments : {false, true}) {
        const auto Seed = MedVar::makeConst(73, Size);
        auto Func = loop(Seed);
        if (ReverseBlocks)
          std::reverse(Func.Blocks.begin(), Func.Blocks.end());
        auto &Arguments = block(Func, 1).Phis.front().Args;
        if (ReverseArguments)
          std::reverse(Arguments.begin(), Arguments.end());
        ASSERT_TRUE(propagateInvariantConstants(Func));
        EXPECT_EQ(result(Func), Seed);
        EXPECT_FALSE(propagateInvariantConstants(Func));
      }
}

TEST(MedConstantPropagation, LoopPhiCanSupplyTheOnlyLiteral) {
  const auto Seed = MedVar::makeConst(
      0x123000, 8, ConstantAddressProvenance::DataAddress, 0x120000);
  for (bool HasLiteral : {false, true}) {
    auto Func = loop(Seed);
    block(Func, 0).Ops.clear();
    block(Func, 1).Phis.front().Args.front().second =
        HasLiteral ? Seed : variable(9);
    EXPECT_EQ(propagateInvariantConstants(Func), HasLiteral);
    EXPECT_EQ(result(Func), HasLiteral ? Seed : variable(2));
  }
}

TEST(MedConstantPropagation, UnknownAndUnseededArmsInvalidateProvisionalFacts) {
  for (bool ReverseBlocks : {false, true}) {
    auto Func = loop(MedVar::makeConst(73, 8));
    auto &Backedge = block(Func, 2);
    // A separate, unseeded cycle feeds an otherwise seeded merge. Pending
    // values cannot be treated as irrelevant alternatives to the known seed.
    Backedge.Ops = {operation(NdOp::COPY, variable(3), {variable(4)}),
                    operation(NdOp::COPY, variable(4), {variable(3)})};
    if (ReverseBlocks)
      std::reverse(Func.Blocks.begin(), Func.Blocks.end());
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst());
  }
  for (auto Opcode : {NdOp::COPY, NdOp::LOAD, NdOp::CALL, NdOp::INT_ADD}) {
    auto Func = loop(variable(9));
    auto &Seed = block(Func, 0).Ops.front();
    Seed.Opcode = Opcode;
    if (Opcode != NdOp::COPY)
      Seed.Inputs[0] = MedVar::makeConst(73, 8);
    if (Opcode == NdOp::INT_ADD)
      Seed.addInput(MedVar::makeConst(0, 8));
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst());
    EXPECT_EQ(Seed.Opcode, Opcode);
  }
}

TEST(MedConstantPropagation, EqualBitsRetainWidthProvenanceAndOwnerIdentity) {
  const auto Seed = MedVar::makeConst(
      0x123000, 8, ConstantAddressProvenance::DataAddress, 0x120000);
  auto Control = loop(Seed);
  ASSERT_TRUE(propagateInvariantConstants(Control));
  EXPECT_EQ(result(Control), Seed);
  for (unsigned Mutation = 0; Mutation < 4; ++Mutation) {
    auto Func = loop(Seed);
    auto Alternative = Seed;
    if (Mutation == 0)
      Alternative.ConstVal += 8;
    else if (Mutation == 1)
      Alternative.Provenance = ConstantAddressProvenance::Scalar;
    else if (Mutation == 2)
      Alternative.AddressOwnerVA += 8;
    else
      Alternative.Size = 4;
    block(Func, 2).Ops.front().Inputs[0] = Alternative;
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst()) << Mutation;
  }
}

TEST(MedConstantPropagation,
     IncompleteEdgesAndDuplicateDefinitionsSupplyNoFacts) {
  for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
    auto Func = loop(MedVar::makeConst(73, 8));
    auto &Header = block(Func, 1);
    if (Mutation == 0)
      Header.Phis.front().Args.pop_back();
    else if (Mutation == 1)
      Header.Phis.front().Args.back().first = 0;
    else if (Mutation == 2)
      Header.Preds.pop_back();
    else if (Mutation == 3)
      block(Func, 0).Ops.push_back(
          operation(NdOp::COPY, variable(1), {MedVar::makeConst(91, 8)}));
    else
      block(Func, 2).Ops.front().MemoryOrdering = NdMemoryOrdering::Acquire;
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst()) << Mutation;
  }
  auto Func = loop(MedVar::makeConst(73, 8));
  block(Func, 0).Succs.push_back(99);
  EXPECT_FALSE(propagateInvariantConstants(Func));
  EXPECT_FALSE(result(Func).isConst());
}

TEST(MedConstantPropagation, PhiInputsRequireOneArgumentPerIncomingEdge) {
  for (int Count : {1, 2, 4, 5, 17})
    for (bool Reverse : {false, true})
      for (unsigned Mutation = 0; Mutation != 10; ++Mutation) {
        SCOPED_TRACE(Count);
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(Mutation);
        MedBlock Block;
        PhiNode Phi;
        Phi.Output = variable(1);
        std::set<int> Incoming;
        for (int I = 0; I != Count; ++I) {
          const int Pred = std::numeric_limits<int>::max() - I;
          Block.Preds.push_back(Pred);
          Phi.Args.emplace_back(Pred, MedVar::makeConst(73, 8));
          Incoming.insert(Pred);
        }
        if (Reverse)
          std::reverse(Phi.Args.begin(), Phi.Args.end());
        switch (Mutation) {
        case 0:
          break;
        case 1:
          Block.Preds.back() = Count == 1 ? -1 : Block.Preds.front();
          break;
        case 2:
          Phi.Args.back().first = Count == 1 ? -1 : Phi.Args.front().first;
          break;
        case 3:
          Phi.Args.pop_back();
          break;
        case 4:
          Phi.Args.push_back(Phi.Args.front());
          break;
        case 5:
          Phi.Args.back().second.Size = 4;
          break;
        case 6:
          Phi.Output.Size = 0;
          break;
        case 7:
          Phi.ExceptionalEntry = variable(2);
          break;
        case 8:
          Block.Preds.clear();
          break;
        case 9:
          Incoming.erase(Incoming.begin());
          Incoming.insert(-1);
          break;
        }
        EXPECT_EQ(hasCompleteOrdinaryPhiInputs(Block, Phi, Incoming),
                  Mutation == 0);
      }
}

TEST(MedConstantPropagation, CompletePredecessorsDoNotCompleteAnotherPhi) {
  for (bool Reverse : {false, true}) {
    auto Func = loop(MedVar::makeConst(73, 8));
    auto &Header = block(Func, 1);
    auto Incomplete = Header.Phis.front();
    Incomplete.Output = variable(10);
    Incomplete.Args.pop_back();
    Header.Phis.push_back(Incomplete);
    if (Reverse)
      std::reverse(Header.Phis.begin(), Header.Phis.end());
    auto &Exit = block(Func, 3);
    Exit.Ops.insert(Exit.Ops.begin(), operation(NdOp::INT_ADD, variable(11),
                                                {variable(10), variable(2)}));
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(Exit.Ops.front().Inputs[0], variable(10));
    EXPECT_EQ(Exit.Ops.front().Inputs[1].ConstVal, 73U);
    EXPECT_TRUE(Exit.Ops.front().Inputs[1].isConst());
    EXPECT_EQ(result(Func), MedVar::makeConst(73, 8));
  }
}

TEST(MedConstantPropagation, EffectsAndOperandRolesSurviveConstantTransport) {
  auto Func = loop(MedVar::makeConst(73, 8));
  auto &Exit = block(Func, 3);
  Exit.Ops.insert(Exit.Ops.begin(),
                  operation(NdOp::STORE, {}, {variable(2), variable(9)}));
  Exit.Ops.insert(Exit.Ops.begin(),
                  operation(NdOp::CALL, variable(5), {variable(2)}));
  Exit.Ops.insert(Exit.Ops.begin(),
                  operation(NdOp::INT_ADD, variable(6),
                            {variable(2), MedVar::makeConst(1, 8)}));
  ASSERT_TRUE(propagateInvariantConstants(Func));
  ASSERT_EQ(Exit.Ops.size(), 4U);
  EXPECT_EQ(Exit.Ops[0].Inputs[0].Provenance,
            ConstantAddressProvenance::Scalar);
  EXPECT_EQ(Exit.Ops[1].Opcode, NdOp::CALL);
  EXPECT_EQ(Exit.Ops[1].Inputs[0].Provenance,
            ConstantAddressProvenance::Unknown);
  EXPECT_EQ(Exit.Ops[2].Opcode, NdOp::STORE);
  EXPECT_EQ(Exit.Ops[2].Inputs[0].Provenance,
            ConstantAddressProvenance::Unknown);
  EXPECT_EQ(Exit.Ops[2].Inputs[1], variable(9));
}

TEST(MedConstantPropagation, IndirectCallValuesCannotBecomeStorageAddresses) {
  for (auto Provenance :
       {ConstantAddressProvenance::Unknown, ConstantAddressProvenance::Scalar,
        ConstantAddressProvenance::CodeAddress}) {
    SCOPED_TRACE(unsigned(Provenance));
    const auto Value = MedVar::makeConst(0x2000, 8, Provenance);
    auto Func = loop(Value);
    auto &Exit = block(Func, 3);
    Exit.Ops = {
        operation(NdOp::INDIR_CALL, variable(5), {variable(2), variable(2)}),
        operation(NdOp::INDIR_CALL, variable(6), {Value, variable(2)}),
        operation(NdOp::CALL, variable(7), {variable(2), variable(2)}),
        operation(NdOp::RETURN, {}, {variable(7)})};
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(Exit.Ops[0].Inputs[0], variable(2));
    EXPECT_EQ(Exit.Ops[0].Inputs[1], Value);
    EXPECT_EQ(Exit.Ops[1].Inputs[0], Value);
    EXPECT_EQ(Exit.Ops[1].Inputs[1], Value);
    EXPECT_EQ(Exit.Ops[2].Inputs[0], Value);
    EXPECT_EQ(Exit.Ops[2].Inputs[1], Value);
    EXPECT_FALSE(propagateInvariantConstants(Func));
  }
}

TEST(MedConstantPropagation, CallValueRoleSurvivesLowConversionAndCopyFolding) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(::testing::Message()
                   << unsigned(Architecture) << ':' << unsigned(Format));
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Target = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "indirect_call_value";
      Low.Blocks.resize(2);
      for (unsigned I = 0; I != Low.Blocks.size(); ++I) {
        auto &Block = Low.Blocks[I];
        Block.Id = I;
        Block.StartAddr = Low.Entry + I * 0x10;
        Block.EndAddr = Block.StartAddr + 0x10;
      }
      Low.Blocks[0].Succs = {1};
      Low.Blocks[1].Preds = {0};
      const auto Add = [&](unsigned Block, NdOp Opcode, NdVar Output,
                           std::initializer_list<NdVar> Inputs) {
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        Op.Addr = Low.Blocks[Block].StartAddr;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        Low.Blocks[Block].Ops.push_back(Op);
      };
      Add(0, NdOp::COPY, Target, {NdVar::cst(0x2000, TRI.PointerSize)});
      Add(0, NdOp::BRANCH, {}, {NdVar::cst(0x1010, TRI.PointerSize)});
      Add(1, NdOp::INDIR_CALL, Target, {Target});
      Add(1, NdOp::RETURN, {}, {Target});
      const auto Med = LowToMedConverter().convert(Low, Architecture, Format);
      ASSERT_TRUE(verifyMedFunc(Med, "indirect-call-value"));
      unsigned Calls = 0;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            ++Calls;
            ASSERT_GE(Op.NumInputs, 1U);
            EXPECT_FALSE(Op.Inputs[0].isConst());
          }
      EXPECT_EQ(Calls, 1U);
    }
}

TEST(MedConstantPropagation, BudgetExhaustionLeavesAllOperandsUnchanged) {
  auto Func = loop(MedVar::makeConst(73, 8));
  for (int I = 10; I < 65546; ++I)
    block(Func, 0).Ops.push_back(
        operation(NdOp::COPY, variable(I), {variable(1)}));
  EXPECT_FALSE(propagateInvariantConstants(Func));
  EXPECT_EQ(result(Func), variable(2));
  EXPECT_EQ(block(Func, 0).Ops.back().Inputs[0], variable(1));
}

TEST(MedConstantPropagation,
     FullSsaIdentityKeepsMaximumIdsAndVersionsDistinct) {
  MedFunc Func;
  Func.Blocks.resize(1);
  auto &Block = Func.Blocks.front();
  Block.Id = 0;
  auto A = variable(std::numeric_limits<int>::max());
  A.Kind = MedVar::Temp;
  A.SSAVer = std::numeric_limits<int>::max();
  auto B = A;
  B.Kind = MedVar::Reg;
  auto C = B;
  --C.SSAVer;
  auto Unknown = variable(-1);
  Unknown.Kind = MedVar::Temp;
  Unknown.SSAVer = -1;
  Block.Ops = {operation(NdOp::COPY, A, {MedVar::makeConst(7, 8)}),
               operation(NdOp::COPY, B, {MedVar::makeConst(11, 8)}),
               operation(NdOp::COPY, C, {MedVar::makeConst(13, 8)}),
               operation(NdOp::INT_ADD, variable(10), {A, B}),
               operation(NdOp::INT_ADD, variable(11), {Unknown, C}),
               operation(NdOp::RETURN, {}, {C})};
  ASSERT_TRUE(propagateInvariantConstants(Func));
  EXPECT_EQ(Block.Ops[3].Inputs[0],
            MedVar::makeConst(7, 8, ConstantAddressProvenance::Scalar));
  EXPECT_EQ(Block.Ops[3].Inputs[1],
            MedVar::makeConst(11, 8, ConstantAddressProvenance::Scalar));
  EXPECT_EQ(Block.Ops[4].Inputs[0], Unknown);
  EXPECT_EQ(Block.Ops[4].Inputs[1],
            MedVar::makeConst(13, 8, ConstantAddressProvenance::Scalar));
  EXPECT_EQ(Block.Ops.back().Inputs[0], MedVar::makeConst(13, 8));
}

TEST(MedConstantPropagation, ReverseWidthChainsFitTheLinearWorkBudget) {
  for (const int Count : {600, 2000}) {
    SCOPED_TRACE(Count);
    MedFunc Func;
    Func.Blocks.resize(1);
    auto &Block = Func.Blocks.front();
    Block.Id = 0;
    for (int Id = Count; Id >= 0; --Id)
      Block.Ops.push_back(operation(
          Id == Count ? NdOp::INT_ZEXT : NdOp::COPY, variable(Id, 4),
          {Id == Count ? MedVar::makeConst(7, 1) : variable(Id + 1, 4)}));
    Block.Ops.push_back(operation(NdOp::RETURN, {}, {variable(0, 4)}));
    const auto Original = Block.Ops;
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(Block.Ops.back().Inputs[0], MedVar::makeConst(7, 4));
    // The return can use the constant, but each copy keeps its width origin.
    for (size_t I = 0; I + 1 < Block.Ops.size(); ++I)
      EXPECT_EQ(Block.Ops[I].Inputs[0], Original[I].Inputs[0]);
  }
}

TEST(MedConstantPropagation, WidthOriginsSurviveCyclesAndStayLocalToTheirUses) {
  for (auto View : {NdOp::INT_ZEXT, NdOp::INT_SEXT, NdOp::SUBBYTES})
    for (bool ReverseBlocks : {false, true})
      for (bool ReverseArguments : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << unsigned(View) << ':' << ReverseBlocks << ':'
                     << ReverseArguments);
        const auto Value = MedVar::makeConst(7, 4);
        auto Func = loop(Value);
        auto &Seed = block(Func, 0).Ops.front();
        Seed =
            operation(View, variable(1, 4),
                      {MedVar::makeConst(7, View == NdOp::SUBBYTES ? 8 : 1)});
        if (View == NdOp::SUBBYTES)
          Seed.addInput(MedVar::makeConst(0, 1));
        auto &Exit = block(Func, 3);
        Exit.Ops = {
            operation(NdOp::COPY, variable(10, 4), {Value}),
            operation(NdOp::COPY, variable(11, 4), {variable(2, 4)}),
            operation(NdOp::CALL, {}, {variable(11, 4), variable(10, 4)}),
            operation(NdOp::INT_ADD, variable(12, 4), {variable(11, 4), Value}),
            operation(NdOp::STORE, {}, {variable(99), variable(11, 4)}),
            operation(NdOp::RETURN, {}, {variable(11, 4)})};
        auto &Arguments = block(Func, 1).Phis.front().Args;
        if (ReverseArguments)
          std::reverse(Arguments.begin(), Arguments.end());
        if (ReverseBlocks)
          std::reverse(Func.Blocks.begin(), Func.Blocks.end());
        ASSERT_TRUE(propagateInvariantConstants(Func));
        const auto &Ops = block(Func, 3).Ops;
        EXPECT_EQ(Ops[1].Inputs[0], variable(2, 4));
        EXPECT_EQ(Ops[2].Inputs[0], variable(11, 4));
        EXPECT_EQ(Ops[2].Inputs[1], Value);
        EXPECT_EQ(Ops[3].Inputs[0],
                  MedVar::makeConst(7, 4, ConstantAddressProvenance::Scalar));
        EXPECT_EQ(Ops[4].Inputs[0], variable(99));
        EXPECT_EQ(Ops[4].Inputs[1], Value);
        EXPECT_EQ(Ops[5].Inputs[0], Value);
      }
}

TEST(MedConstantPropagation,
     WidthOriginWorkExhaustionLeavesEveryOperandIntact) {
  // All PHIs are complete and agree on the seed. The larger join fits the
  // definition cap and value solver, but its width-origin use edges exhaust
  // the remaining shared work budget before any operands may be replaced.
  for (int Fanout : {8, 512}) {
    SCOPED_TRACE(Fanout);
    MedFunc Func;
    Func.Blocks.resize(Fanout + 2);
    for (int Id = 0; Id < Fanout + 2; ++Id)
      Func.Blocks[Id].Id = Id;
    auto &Entry = Func.Blocks.front();
    Entry.Ops.push_back(
        operation(NdOp::INT_ZEXT, variable(0, 4), {MedVar::makeConst(7, 1)}));
    auto &Join = Func.Blocks.back();
    for (int Id = 1; Id <= Fanout; ++Id) {
      Entry.Succs.push_back(Id);
      Func.Blocks[Id].Preds = {0};
      Func.Blocks[Id].Succs = {Join.Id};
      Join.Preds.push_back(Id);
    }
    for (int Id = 1; Id <= Fanout; ++Id) {
      PhiNode Phi;
      Phi.Output = variable(Id, 4);
      for (int Pred : Join.Preds)
        Phi.Args.emplace_back(Pred, variable(0, 4));
      Join.Phis.push_back(std::move(Phi));
    }
    Join.Ops.push_back(operation(NdOp::RETURN, {}, {variable(1, 4)}));
    const auto Original = Func;
    const bool Complete = Fanout == 8;
    EXPECT_EQ(propagateInvariantConstants(Func), Complete);
    EXPECT_EQ(Join.Ops.back().Inputs[0],
              Complete ? MedVar::makeConst(7, 4) : variable(1, 4));
    if (!Complete)
      for (size_t B = 0; B < Func.Blocks.size(); ++B) {
        const auto &Before = Original.Blocks[B];
        const auto &After = Func.Blocks[B];
        for (size_t I = 0; I < After.Phis.size(); ++I)
          EXPECT_EQ(After.Phis[I].Args, Before.Phis[I].Args);
        for (size_t I = 0; I < After.Ops.size(); ++I)
          EXPECT_EQ(After.Ops[I].Inputs, Before.Ops[I].Inputs);
      }
  }
}

TEST(MedConstantPropagation,
     LowConversionPreservesOneValueAcrossLoopDefinitions) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Held = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
      const auto Anchor = NdVar::reg(TRI.IntParamRegs[1], TRI.PointerSize);
      const auto Count = NdVar::reg(TRI.IntParamRegs[2], TRI.PointerSize);
      const auto Condition = NdVar::tmp(0, 1);
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "invariant_loop_return";
      Low.Blocks.resize(4);
      for (int I = 0; I < 4; ++I) {
        Low.Blocks[I].Id = I;
        Low.Blocks[I].StartAddr = 0x1000 + 4 * I;
        Low.Blocks[I].EndAddr = Low.Blocks[I].StartAddr + 4;
      }
      Low.Blocks[0].Succs = {1};
      Low.Blocks[1].Preds = {0, 2};
      Low.Blocks[1].Succs = {2, 3};
      Low.Blocks[2].Preds = {1};
      Low.Blocks[2].Succs = {1};
      Low.Blocks[3].Preds = {1};
      auto Add = [&](int Block, NdOp Opcode, NdVar Output,
                     std::initializer_list<NdVar> Inputs) {
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        Op.Addr = Low.Blocks[Block].StartAddr;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        Low.Blocks[Block].Ops.push_back(Op);
      };
      Add(0, NdOp::COPY, Held, {NdVar::cst(73, TRI.PointerSize)});
      Add(0, NdOp::COPY, Anchor, {Held});
      Add(0, NdOp::BRANCH, {}, {NdVar::cst(0x1004, TRI.PointerSize)});
      Add(1, NdOp::INT_EQUAL, Condition,
          {Count, NdVar::cst(0, TRI.PointerSize)});
      Add(1, NdOp::COND_BR, {},
          {NdVar::cst(0x100c, TRI.PointerSize), Condition});
      Add(2, NdOp::INT_SUB, Count, {Count, NdVar::cst(1, TRI.PointerSize)});
      Add(2, NdOp::COPY, Held, {Anchor});
      Add(2, NdOp::BRANCH, {}, {NdVar::cst(0x1004, TRI.PointerSize)});
      Add(3, NdOp::RETURN, {}, {Held});
      auto Med = LowToMedConverter().convert(Low, Architecture, Format);
      ASSERT_TRUE(verifyMedFunc(Med, "invariant-loop-return"));
      const auto &Return = Med.Blocks.back().Ops.back();
      ASSERT_EQ(Return.Opcode, NdOp::RETURN);
      ASSERT_EQ(Return.NumInputs, 1U);
      EXPECT_EQ(Return.Inputs[0], MedVar::makeConst(73, TRI.PointerSize));
    }
}

TEST(MedConstantPropagation,
     DefaultWordAbsorptionRequiresTheSameSSAValueAndWidth) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (auto Outer : {NdOp::INT_AND, NdOp::INT_OR})
        for (bool Reverse : {false, true})
          for (unsigned Mutation = 0; Mutation < 3; ++Mutation) {
            SCOPED_TRACE(testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << unsigned(Outer) << ':' << Reverse << ':'
                         << Mutation);
            const auto &TRI = getTargetRegInfo(Architecture);
            const auto Width = TRI.PointerSize;
            const auto Arguments = TRI.integerArgumentLayout(Format).Registers;
            const auto Input = NdVar::reg(Arguments.empty() ? TRI.IntReturnReg
                                                            : Arguments.front(),
                                          Width);
            const auto Result = NdVar::reg(TRI.IntReturnReg, Width);
            LowFunc Low;
            Low.Entry = 0x1000;
            Low.Name = "word_absorption";
            Low.Blocks.resize(1);
            auto &Block = Low.Blocks.front();
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 4;
            const auto Add = [&](NdOp Opcode, NdVar Output,
                                 std::initializer_list<NdVar> Inputs) {
              LowOp Op;
              Op.Opcode = Opcode;
              Op.Output = Output;
              Op.Addr = Low.Entry;
              for (const auto &Value : Inputs)
                Op.addInput(Value);
              Block.Ops.push_back(Op);
            };
            const auto Other = NdVar::tmp(0, Width);
            const auto Nested = NdVar::tmp(1, Width);
            Add(NdOp::INT_ADD, Other, {Input, Input});
            Add(Outer == NdOp::INT_AND ? NdOp::INT_OR : NdOp::INT_AND, Nested,
                {Reverse ? Other : Input, Reverse ? Input : Other});
            auto NestedOperand = Nested;
            if (Mutation == 1)
              Add(NdOp::INT_XOR, Input, {Input, NdVar::cst(0x55, Width)});
            if (Mutation == 2) {
              const auto Narrow = NdVar::tmp(2, Width / 2);
              NestedOperand = NdVar::tmp(3, Width);
              Add(NdOp::SUBBYTES, Narrow, {Nested, NdVar::cst(0, Width)});
              Add(NdOp::INT_ZEXT, NestedOperand, {Narrow});
            }
            Add(Outer, Result,
                {Reverse ? Input : NestedOperand,
                 Reverse ? NestedOperand : Input});
            Add(NdOp::RETURN, {}, {Result});
            const auto Med =
                LowToMedConverter().convert(Low, Architecture, Format);
            ASSERT_TRUE(verifyMedFunc(Med, "default-word-absorption"));
            bool RetainsOuter = false;
            for (const auto &B : Med.Blocks)
              for (const auto &Op : B.Ops)
                if (!Op.Dead)
                  RetainsOuter |= Op.Opcode == Outer;
            EXPECT_EQ(RetainsOuter, Mutation != 0);
          }
}

void checkUnaryPairs(bool Negation) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (uint16_t Width : {1, 2, 4, 8, 16})
        for (unsigned Depth : {2u, 3u, 4u})
          for (unsigned Barrier : {0u, 1u}) {
            if (Barrier && Depth != 2)
              continue;
            SCOPED_TRACE(testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << Width << ':' << Depth << ':' << Barrier);
            const auto &TRI = getTargetRegInfo(Architecture);
            const auto Registers = TRI.integerArgumentLayout(Format).Registers;
            const auto Address = NdVar::reg(
                Registers.empty() ? TRI.IntReturnReg : Registers.front(),
                TRI.PointerSize);
            LowFunc Low;
            Low.Entry = 0x1000;
            Low.Name = Negation ? "negation_chain" : "complement_chain";
            Low.Blocks.resize(1);
            auto &Block = Low.Blocks.front();
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 4;
            const auto Add = [&](NdOp Opcode, NdVar Output,
                                 std::initializer_list<NdVar> Inputs) {
              LowOp Op;
              Op.Opcode = Opcode;
              Op.Output = Output;
              Op.Addr = Low.Entry;
              for (const auto &Input : Inputs)
                Op.addInput(Input);
              Block.Ops.push_back(Op);
            };
            auto Value = NdVar::tmp(0, Width);
            Add(NdOp::LOAD, Value, {Address});
            for (unsigned I = 0; I < Depth; ++I) {
              const auto Next = NdVar::tmp(I + 1, Width);
              // Retain the operation width even beyond a host word. The
              // two complement spellings have the same bit semantics.
              Add(Negation
                      ? NdOp::INT_NEG2
                      : (I % 2 || Width > sizeof(uint64_t) ? NdOp::INT_NOT
                                                           : NdOp::INT_NEGATE),
                  Next, {Value});
              Value = Next;
              if (Barrier && I == 0) {
                const auto Narrow = NdVar::tmp(20, Width / 2);
                const auto Extended = NdVar::tmp(21, Width);
                if (Width > 1) {
                  Add(NdOp::SUBBYTES, Narrow,
                      {Value, NdVar::cst(0, TRI.PointerSize)});
                  Add(NdOp::INT_ZEXT, Extended, {Narrow});
                } else {
                  Add(NdOp::INT_AND, Extended,
                      {Value, NdVar::scalar(0x7f, Width)});
                }
                Value = Extended;
              }
            }
            Add(NdOp::STORE, {}, {Address, Value});
            Add(NdOp::RETURN, {}, {NdVar::cst(0, TRI.PointerSize)});
            const auto Med =
                LowToMedConverter().convert(Low, Architecture, Format);
            ASSERT_TRUE(verifyMedFunc(Med, "complement-chain"));
            unsigned UnaryOps = 0, Loads = 0, Stores = 0;
            std::vector<MedVar> Values;
            for (const auto &B : Med.Blocks)
              for (const auto &Op : B.Ops) {
                if (Op.Dead)
                  continue;
                Loads += Op.Opcode == NdOp::LOAD;
                Stores += Op.Opcode == NdOp::STORE;
                if (Op.Opcode == NdOp::STORE)
                  Values.push_back(Op.Inputs[1]);
              }
            // RISC conversion need not run the late flags DCE. Check the
            // expression actually stored, not unconsumed pure producers.
            std::set<std::tuple<int, int, int>> Seen;
            while (!Values.empty()) {
              const auto Value = Values.back();
              Values.pop_back();
              if (Value.isConst() || Value.Id < 0 ||
                  !Seen.emplace(Value.Kind, Value.Id, Value.SSAVer).second)
                continue;
              for (const auto &B : Med.Blocks)
                for (const auto &Op : B.Ops)
                  if (!Op.Dead && Op.Output == Value &&
                      Op.Output.Size == Value.Size) {
                    UnaryOps += Negation ? Op.Opcode == NdOp::INT_NEG2
                                         : (Op.Opcode == NdOp::INT_NOT ||
                                            Op.Opcode == NdOp::INT_NEGATE);
                    Values.insert(Values.end(), Op.Inputs.begin(),
                                  Op.Inputs.begin() + Op.NumInputs);
                  }
            }
            EXPECT_EQ(UnaryOps, Barrier ? 2u : Depth % 2);
            EXPECT_EQ(Loads, 1u);
            EXPECT_EQ(Stores, 1u);
          }
}
TEST(MedConstantPropagation,
     DefaultComplementsCancelWithoutLosingWidthOrMemoryEffects) {
  checkUnaryPairs(false);
}
TEST(MedConstantPropagation,
     DefaultNegationsCancelWithoutLosingWidthOrMemoryEffects) {
  checkUnaryPairs(true);
}

void checkUnaryAddressPairs(bool Negation, bool Mixed = false) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (bool Redefine : {false, true}) {
        SCOPED_TRACE(testing::Message() << unsigned(Architecture) << ':'
                                        << unsigned(Format) << ':' << Redefine);
        const auto &TRI = getTargetRegInfo(Architecture);
        const auto Width = TRI.PointerSize;
        const auto Register = NdVar::reg(TRI.IntReturnReg, Width);
        const auto First = NdVar::tmp(0, Width);
        const auto Last = NdVar::tmp(1, Width);
        const auto Address = NdVar::codeAddress(0x120020, Width, 0x120000);
        LowFunc Low;
        Low.Entry = 0x1000;
        Low.Name = Negation ? "negation_identity" : "complement_identity";
        Low.Blocks.resize(1);
        auto &Block = Low.Blocks.front();
        Block.Id = 0;
        Block.StartAddr = Low.Entry;
        Block.EndAddr = Low.Entry + 4;
        const auto Add = [&](NdOp Opcode, NdVar Output,
                             std::initializer_list<NdVar> Inputs) {
          LowOp Op;
          Op.Opcode = Opcode;
          Op.Output = Output;
          Op.Addr = Low.Entry;
          for (const auto &Input : Inputs)
            Op.addInput(Input);
          Block.Ops.push_back(Op);
        };
        Add(Negation ? NdOp::INT_NEG2 : NdOp::INT_NOT, First, {Address});
        Add(NdOp::COPY, Register, {First});
        if (Redefine)
          Add(NdOp::INT_XOR, Register, {Register, NdVar::scalar(0x55, Width)});
        Add(Negation != Mixed ? NdOp::INT_NEG2 : NdOp::INT_NEGATE, Last,
            {Register});
        Add(NdOp::RETURN, {}, {Last});
        const auto Med = LowToMedConverter().convert(Low, Architecture, Format);
        ASSERT_TRUE(verifyMedFunc(Med, "complement-identity"));
        const auto &Return = Med.Blocks.front().Ops.back();
        ASSERT_EQ(Return.Opcode, NdOp::RETURN);
        ASSERT_EQ(Return.NumInputs, 1u);
        if (!Redefine && !Mixed) {
          EXPECT_EQ(Return.Inputs[0],
                    MedVar::makeConst(Address.Offset, Width, Address.Provenance,
                                      Address.AddressOwnerVA));
        } else {
          // A changed SSA value or a different unary operation cannot
          // recover the original code-address identity.
          EXPECT_NE(Return.Inputs[0],
                    MedVar::makeConst(Address.Offset, Width, Address.Provenance,
                                      Address.AddressOwnerVA));
          if (!Mixed)
            EXPECT_FALSE(Return.Inputs[0].isConst());
        }
      }
}
TEST(MedConstantPropagation, ComplementPairsKeepAddressOriginsAndSSAChanges) {
  checkUnaryAddressPairs(false);
}
TEST(MedConstantPropagation, NegationPairsKeepAddressOriginsAndSSAChanges) {
  checkUnaryAddressPairs(true);
}

TEST(MedConstantPropagation, NegationAndComplementDoNotCancelEachOther) {
  checkUnaryAddressPairs(false, true);
  checkUnaryAddressPairs(true, true);
}

TEST(MedConstantPropagation, AnnihilatingMaskKeepsMemoryEffectsAndProvenance) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (bool Reverse : {false, true})
        for (bool CopyMask : {false, true})
          for (auto Provenance : {ConstantAddressProvenance::Scalar,
                                  ConstantAddressProvenance::DataAddress}) {
            SCOPED_TRACE(testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << Reverse << ':' << CopyMask << ':'
                         << unsigned(Provenance));
            const auto &TRI = getTargetRegInfo(Architecture);
            const auto Width = TRI.PointerSize;
            const auto Address = NdVar::reg(TRI.IntParamRegs.front(), Width);
            const auto Loaded = NdVar::tmp(0, Width);
            const auto Result = NdVar::reg(TRI.IntReturnReg, Width);
            auto Mask = NdVar::cst(0, Width);
            Mask.Provenance = Provenance;
            LowFunc Low;
            Low.Entry = 0x1000;
            Low.Name = "annihilating_mask";
            Low.Blocks.resize(1);
            auto &Block = Low.Blocks.front();
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 4;
            const auto Add = [&](NdOp Opcode, NdVar Output,
                                 std::initializer_list<NdVar> Inputs) {
              LowOp Op;
              Op.Opcode = Opcode;
              Op.Output = Output;
              Op.Addr = Low.Entry;
              for (const auto &Value : Inputs)
                Op.addInput(Value);
              Block.Ops.push_back(Op);
            };
            Add(NdOp::LOAD, Loaded, {Address});
            Block.Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
            if (CopyMask) {
              const auto Temporary = NdVar::tmp(1, Width);
              Add(NdOp::COPY, Temporary, {Mask});
              Mask = Temporary;
            }
            Add(NdOp::INT_AND, Result,
                {Reverse ? Mask : Loaded, Reverse ? Loaded : Mask});
            Add(NdOp::STORE, {}, {Address, Result});
            Add(NdOp::RETURN, {}, {NdVar::cst(0, Width)});
            const auto Med =
                LowToMedConverter().convert(Low, Architecture, Format);
            ASSERT_TRUE(verifyMedFunc(Med, "annihilating-mask"));
            const auto &Ops = Med.Blocks.front().Ops;
            const auto Store =
                std::find_if(Ops.begin(), Ops.end(), [](const MedOp &Op) {
                  return Op.Opcode == NdOp::STORE;
                });
            ASSERT_NE(Store, Ops.end());
            const MedVar *Stored = &Store->Inputs[1];
            // A fold can leave one named COPY until the next substitution
            // phase. Its scalar result must no longer depend on the load.
            if (!Stored->isConst())
              for (const auto &Op : Ops)
                if (Op.Output == *Stored && Op.Opcode == NdOp::COPY &&
                    Op.NumInputs == 1 && Op.Output.Size == Op.Inputs[0].Size) {
                  Stored = &Op.Inputs[0];
                  break;
                }
            EXPECT_EQ(Stored->isConst(),
                      Provenance == ConstantAddressProvenance::Scalar);
            if (Stored->isConst()) {
              EXPECT_EQ(Stored->ConstVal, 0U);
              EXPECT_EQ(Stored->Size, Width);
              EXPECT_EQ(Stored->Provenance, ConstantAddressProvenance::Scalar);
            }
            EXPECT_TRUE(
                std::any_of(Ops.begin(), Ops.end(), [](const MedOp &Op) {
                  return Op.Opcode == NdOp::LOAD &&
                         Op.MemoryOrdering == NdMemoryOrdering::Acquire;
                }));
          }
}
TEST(MedConstantPropagation, ByteProjectionSelectsOnlyOneConcatPart) {
  for (auto Architecture : {Arch::X64, Arch::AArch64, Arch::MIPS64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Args = TRI.integerArgumentLayout(BinaryFormat::ELF).Registers;
    for (unsigned Offset : {0u, 2u, 4u, 6u}) {
      for (unsigned Width : {2u, 4u}) {
        if (Offset + Width > 8)
          continue;
        for (bool Redefine : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << unsigned(Architecture) << ':' << Offset << ':'
                       << Width << ':' << Redefine);
          LowFunc Low;
          Low.Entry = 0x1000;
          Low.Name = "project_concat";
          Low.Blocks.resize(1);
          auto &Block = Low.Blocks.front();
          Block.Id = 0;
          Block.StartAddr = Low.Entry;
          Block.EndAddr = Low.Entry + 4;
          const auto Add = [&](NdOp Code, NdVar Output,
                               std::initializer_list<NdVar> Inputs) {
            LowOp Op;
            Op.Addr = Low.Entry;
            Op.Opcode = Code;
            Op.Output = Output;
            for (const auto &Input : Inputs)
              Op.addInput(Input);
            Block.Ops.push_back(Op);
          };
          const auto High = NdVar::tmp(0, 4), LowPart = NdVar::tmp(1, 4);
          const auto Joined = NdVar::tmp(2, 8), Copied = NdVar::tmp(3, 8);
          Add(NdOp::SUBBYTES, High, {NdVar::reg(Args[0], 8), NdVar::cst(0, 4)});
          Add(NdOp::SUBBYTES, LowPart,
              {NdVar::reg(Args[1], 8), NdVar::cst(0, 4)});
          Add(NdOp::CONCAT, Joined, {High, LowPart});
          Add(NdOp::COPY, Copied, {Joined});
          if (Redefine)
            Add(NdOp::CONCAT, Joined, {LowPart, High});
          const auto Projected = NdVar::tmp(4, Width);
          Add(NdOp::SUBBYTES, Projected, {Copied, NdVar::cst(Offset, 4)});
          Add(NdOp::INT_ZEXT, NdVar::reg(TRI.IntReturnReg, 8), {Projected});
          Add(NdOp::RETURN, {}, {NdVar::reg(TRI.IntReturnReg, 8)});
          const auto Med =
              LowToMedConverter().convert(Low, Architecture, BinaryFormat::ELF);
          ASSERT_TRUE(verifyMedFunc(Med, "concat-projection"));
          unsigned CrossPartReads = 0;
          for (const auto &B : Med.Blocks)
            for (const auto &Op : B.Ops) {
              if (Op.Opcode != NdOp::SUBBYTES || Op.Output.Size != Width ||
                  Op.Inputs[0].Size != 8 || !Op.Inputs[1].isConst())
                continue;
              CrossPartReads += Op.Inputs[1].ConstVal == Offset &&
                                Op.Inputs[0].Kind == MedVar::Temp;
            }
          // The 4-byte read at offset 2 straddles the boundary and must stay.
          EXPECT_EQ(CrossPartReads, Offset == 2 && Width == 4 ? 1u : 0u);
        }
      }
    }
  }
}

TEST(MedConstantPropagation, MipsUpperWordProofDoesNotFreezeRelocatableBits) {
  for (bool ProveAddress : {false, true})
    for (auto Provenance : {ConstantAddressProvenance::Scalar,
                            ConstantAddressProvenance::DataAddress,
                            ConstantAddressProvenance::AddressFragment}) {
      SCOPED_TRACE(testing::Message()
                   << ProveAddress << ':' << unsigned(Provenance));
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "lwr_upper_provenance";
      Low.Blocks.resize(1);
      auto &Block = Low.Blocks.front();
      Block.Id = 0;
      Block.StartAddr = Low.Entry;
      Block.EndAddr = Low.Entry + 4;
      auto Address = NdVar::reg(mipsreg::A0, 8);
      auto Old = NdVar::reg(mipsreg::A1, 8);
      auto Constant = NdVar::cst(ProveAddress ? 0x400003 : 0x400000, 8);
      Constant.Provenance = Provenance;
      if (ProveAddress)
        Address = Constant; // MIPS64 big-endian offset 3 is a full LWR.
      else
        Old = Constant;
      LowOp Upper;
      Upper.Addr = Low.Entry;
      Upper.Opcode = NdOp::INTRINSIC;
      Upper.Output = NdVar::tmp(0, 4);
      Upper.addInput(
          NdVar::cst(uint64_t(Intrinsic::MIPSLwrUpper), sizeof(Intrinsic)));
      Upper.addInput(Address);
      Upper.addInput(Old);
      Upper.addInput(NdVar::cst(0x12345678, 4));
      Block.Ops.push_back(Upper);
      LowOp Widen;
      Widen.Addr = Low.Entry;
      Widen.Opcode = NdOp::INT_ZEXT;
      Widen.Output = NdVar::reg(mipsreg::V0, 8);
      Widen.addInput(Upper.Output);
      Block.Ops.push_back(Widen);
      LowOp Return;
      Return.Addr = Low.Entry;
      Return.Opcode = NdOp::RETURN;
      Return.addInput(Widen.Output);
      Block.Ops.push_back(Return);
      const auto Med =
          LowToMedConverter().convert(Low, Arch::MIPS64, BinaryFormat::ELF);
      ASSERT_TRUE(verifyMedFunc(Med, "mips-upper-provenance"));
      unsigned Choices = 0;
      for (const auto &B : Med.Blocks)
        for (const auto &Op : B.Ops)
          Choices += Op.Opcode == NdOp::INTRINSIC && !Op.Dead &&
                     Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSLwrUpper);
      EXPECT_EQ(Choices,
                Provenance == ConstantAddressProvenance::Scalar ? 0u : 1u);
    }
}

} // namespace
