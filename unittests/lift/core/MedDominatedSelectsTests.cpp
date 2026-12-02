//===- MedDominatedSelectsTests.cpp - Selections a branch decides ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check which selections a dominating conditional branch decides.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/med/MedDominatedSelects.h"
#include "neverd/ir/med/MedIR.h"

#include <vector>

using namespace neverd;
namespace {
MedVar value(int Id, uint16_t Size) {
  MedVar V;
  V.Id = Id;
  V.Size = Size;
  V.SSAVer = 1;
  V.Kind = MedVar::Temp;
  V.TheArch = Arch::X64;
  return V;
}
MedVar entry(int Id) {
  MedVar V = value(Id, 8);
  V.SSAVer = 0;
  V.Kind = MedVar::Reg;
  V.RegOff = static_cast<uint64_t>(Id) * 8;
  return V;
}
MedOp operation(NdOp Opcode, MedVar Output, std::vector<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  for (const MedVar &Input : Inputs)
    Op.addInput(Input);
  return Op;
}
MedOp branch(va_t Target, MedVar Condition) {
  MedOp Op;
  Op.Opcode = NdOp::COND_BR;
  Op.addInput(MedVar::makeConst(Target, 8));
  Op.addInput(Condition);
  return Op;
}
MedOp ret(MedVar Value) {
  MedOp Op;
  Op.Opcode = NdOp::RETURN;
  Op.addInput(Value);
  return Op;
}

/// The shape of `test x; je zero; cmp y, 1; jne other; bsf r, x; ret r`:
///   block 0 (0x1000): z = x == 0; branch to block 4 (0x1040) where z
///   block 1 (0x1010): c = y != 1; branch to block 3 (0x1030) where c
///   block 2 (0x1020): s = Selects; r = Selects ? old : t; ret r
///   block 3 (0x1030): ret y
///   block 4 (0x1040): ret 0
/// With \p Join, block 4 also falls into block 2, which the test's edge then
/// no longer alone enters.
struct Shape {
  MedFunc Func;
  MedVar X = entry(1), Y = entry(2), Old = entry(3);
  MedVar Z = value(10, 1), C = value(11, 1), S = value(12, 1);
  MedVar T = value(13, 8), R = value(14, 8);

  Shape(NdOp Selects, bool Join) {
    Func.Entry = 0x1000;
    Func.Blocks.resize(5);
    for (int I = 0; I < 5; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
    }
    MedBlock &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2],
             &B3 = Func.Blocks[3], &B4 = Func.Blocks[4];
    B0.Succs = {1, 4};
    B0.Ops.push_back(
        operation(NdOp::INT_EQUAL, Z, {X, MedVar::makeConst(0, 8)}));
    B0.Ops.push_back(branch(0x1040, Z));
    B1.Preds = {0};
    B1.Succs = {2, 3};
    B1.Ops.push_back(
        operation(NdOp::INT_NOTEQUAL, C, {Y, MedVar::makeConst(1, 8)}));
    B1.Ops.push_back(branch(0x1030, C));
    B2.Preds = {1};
    B2.Ops.push_back(operation(Selects, S, {MedVar::makeConst(0, 8), X}));
    B2.Ops.push_back(operation(NdOp::INT_ADD, T, {X, MedVar::makeConst(5, 8)}));
    B2.Ops.push_back(operation(NdOp::SELECT, R, {S, Old, T}));
    B2.Ops.push_back(ret(R));
    B3.Preds = {1};
    B3.Ops.push_back(ret(Y));
    B4.Preds = {0};
    if (Join) {
      B4.Succs = {2};
      B2.Preds.push_back(4);
    } else {
      B4.Ops.push_back(ret(MedVar::makeConst(0, 8)));
    }
  }

  const MedOp &selection() const { return Func.Blocks[2].Ops[2]; }
};

TEST(MedDominatedSelects, ATestAboveDecidesTheSelection) {
  // `0 == x`, the test's own comparison the other way round, is false two
  // blocks below the edge that takes `x == 0` false.
  Shape F(NdOp::INT_EQUAL, /*Join=*/false);
  EXPECT_TRUE(foldDominatedSelects(F.Func));
  const MedOp &Op = F.selection();
  EXPECT_EQ(Op.Opcode, NdOp::COPY);
  ASSERT_EQ(Op.NumInputs, 1u);
  EXPECT_EQ(Op.Inputs[0], F.T);
}

TEST(MedDominatedSelects, ANegatedTestTakesTheOtherArm) {
  // `0 != x` holds there, so the selection takes its first arm.
  Shape F(NdOp::INT_NOTEQUAL, /*Join=*/false);
  EXPECT_TRUE(foldDominatedSelects(F.Func));
  const MedOp &Op = F.selection();
  EXPECT_EQ(Op.Opcode, NdOp::COPY);
  ASSERT_EQ(Op.NumInputs, 1u);
  EXPECT_EQ(Op.Inputs[0], F.Old);
}

TEST(MedDominatedSelects, AJoinOfTheOtherEdgeDecidesNothing) {
  // Block 2 is entered from where `x == 0` holds as well.
  Shape F(NdOp::INT_EQUAL, /*Join=*/true);
  EXPECT_FALSE(foldDominatedSelects(F.Func));
  EXPECT_EQ(F.selection().Opcode, NdOp::SELECT);
}

TEST(MedDominatedSelects, AnotherComparisonDecidesNothing) {
  // `0 < x` is no test the branches made.
  Shape F(NdOp::INT_LESS, /*Join=*/false);
  EXPECT_FALSE(foldDominatedSelects(F.Func));
  EXPECT_EQ(F.selection().Opcode, NdOp::SELECT);
}

TEST(MedDominatedSelects, AnOrWithAConstantDecidesAZeroTest) {
  // `or rax, 1; bsr r8, rax`: t = x | 1 is never zero, so the selection of
  // R8's old value where it is takes the other arm, with no branch above.
  // An OR whose constant sets no bit of the value, and an AND, decide
  // nothing.
  struct Case {
    NdOp Opcode;
    uint64_t Constant;
    uint16_t Size;
    bool Folds;
  };
  for (const Case &C :
       {Case{NdOp::INT_OR, 1, 8, true}, Case{NdOp::INT_OR, 0x100, 1, false},
        Case{NdOp::INT_AND, 1, 8, false}}) {
    SCOPED_TRACE(static_cast<int>(C.Opcode));
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(1);
    MedBlock &Block = Func.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    const MedVar X = value(20, C.Size), Old = value(21, C.Size);
    const MedVar T = value(13, C.Size), Z = value(10, 1);
    const MedVar Count = value(15, C.Size), R = value(14, C.Size);
    Block.Ops.push_back(
        operation(C.Opcode, T, {X, MedVar::makeConst(C.Constant, C.Size)}));
    Block.Ops.push_back(
        operation(NdOp::INT_EQUAL, Z, {T, MedVar::makeConst(0, C.Size)}));
    Block.Ops.push_back(
        operation(NdOp::INT_ADD, Count, {T, MedVar::makeConst(5, C.Size)}));
    Block.Ops.push_back(operation(NdOp::SELECT, R, {Z, Old, Count}));
    Block.Ops.push_back(ret(R));
    EXPECT_EQ(foldDominatedSelects(Func), C.Folds);
    const MedOp &Op = Block.Ops[3];
    EXPECT_EQ(Op.Opcode, C.Folds ? NdOp::COPY : NdOp::SELECT);
    if (C.Folds) {
      ASSERT_EQ(Op.NumInputs, 1u);
      EXPECT_EQ(Op.Inputs[0], Count);
    }
  }
}

TEST(MedDominatedSelects, ABranchOnAFlagRulesOutItsPartnersUnsetArm) {
  // block 0: z = x == 0; branch to block 2 where z
  // block 1: (data = rsi, vtable = rdx); jump to block 3
  // block 2: (data = 0, vtable left as R12 entered); fall into block 3
  // block 3: g = phi(rsi, 0); p = phi(rdx, r12); t = g == 0; branch to 5
  // block 4: r = p + 8; ret r
  // block 5: ret 0
  // Only where g is nonzero is p read, which comes from RDX there, so the
  // arm of R12, which no parameter set, reads nothing.  It stays where p is
  // also read in block 3, where g's arm is no constant, or where R12 is a
  // parameter.
  enum class Variant { Guarded, ReadAtJoin, NoConstant, Parameter };
  for (const Variant V : {Variant::Guarded, Variant::ReadAtJoin,
                          Variant::NoConstant, Variant::Parameter}) {
    SCOPED_TRACE(static_cast<int>(V));
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(6);
    for (int I = 0; I < 6; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
    }
    const MedVar X = entry(1), Data = entry(2), Table = entry(3);
    MedVar R12 = entry(12);
    const MedVar Z = value(10, 1), T = value(11, 1), Sum = value(13, 8);
    const MedVar G = value(14, 8), P = value(15, 8), Other = value(16, 8);
    auto &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2],
         &B3 = Func.Blocks[3], &B4 = Func.Blocks[4], &B5 = Func.Blocks[5];
    B0.Succs = {1, 2};
    B0.Ops.push_back(
        operation(NdOp::INT_EQUAL, Z, {X, MedVar::makeConst(0, 8)}));
    B0.Ops.push_back(branch(0x1020, Z));
    B1.Preds = {0};
    B1.Succs = {3};
    MedOp Jump;
    Jump.Opcode = NdOp::BRANCH;
    Jump.addInput(MedVar::makeConst(0x1030, 8));
    B1.Ops.push_back(Jump);
    B2.Preds = {0};
    B2.Succs = {3};
    if (V == Variant::NoConstant)
      B2.Ops.push_back(
          operation(NdOp::INT_ADD, Other, {Data, MedVar::makeConst(1, 8)}));
    B3.Preds = {1, 2};
    B3.Succs = {4, 5};
    PhiNode GPhi, PPhi;
    GPhi.Output = G;
    GPhi.Args = {
        {1, Data},
        {2, V == Variant::NoConstant ? Other : MedVar::makeConst(0, 8)}};
    PPhi.Output = P;
    PPhi.Args = {{1, Table}, {2, R12}};
    B3.Phis = {GPhi, PPhi};
    if (V == Variant::ReadAtJoin)
      B3.Ops.push_back(
          operation(NdOp::INT_ADD, Other, {P, MedVar::makeConst(1, 8)}));
    B3.Ops.push_back(
        operation(NdOp::INT_EQUAL, T, {G, MedVar::makeConst(0, 8)}));
    B3.Ops.push_back(branch(0x1050, T));
    B4.Preds = {3};
    B4.Ops.push_back(
        operation(NdOp::INT_ADD, Sum, {P, MedVar::makeConst(8, 8)}));
    B4.Ops.push_back(ret(Sum));
    B5.Preds = {3};
    B5.Ops.push_back(ret(MedVar::makeConst(0, 8)));
    Func.Params = {X, Data, Table};
    if (V == Variant::Parameter)
      Func.Params.push_back(R12);
    const bool Folds = V == Variant::Guarded;
    EXPECT_EQ(foldGuardedUndefinedArms(Func, Arch::X64), Folds);
    const MedVar &Arm = Func.Blocks[3].Phis[1].Args[1].second;
    EXPECT_EQ(Arm.isConst(), Folds);
  }
}
} // namespace
