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

TEST(MedDominatedSelects, ASelectionTheSkipDecidesReadsNoSkippedArm) {
  // `cmp; ite ne; ldrne r3, [y]; addeq r3, x, #12; bx lr`, the load an
  // instruction guard:
  //   block 0 (0x1000): z = x == 0; branch to block 2 (0x1020) where z
  //   block 1 (0x1010): l = load y; fall into block 2
  //   block 2 (0x1020): p = phi(r3 as entered, l); r3 = z ? x + 12 : p
  // Where block 0 skips the load the selection takes x + 12, so the arm of
  // R3's entry value is read by nothing and needs no parameter.  It stays
  // where the selection takes p on that edge, writes another register,
  // follows a call, or shares p with another read, also through another
  // view of R3 (a 4-byte one), which names the same definition.
  enum class Variant {
    Skips,
    TakesTheArm,
    OtherRegister,
    AfterCall,
    Shared,
    SharedView
  };
  for (const Variant V :
       {Variant::Skips, Variant::TakesTheArm, Variant::OtherRegister,
        Variant::AfterCall, Variant::Shared, Variant::SharedView}) {
    SCOPED_TRACE(static_cast<int>(V));
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
    }
    const MedVar X = entry(1), Y = entry(2), R3 = entry(3);
    const MedVar Z = value(10, 1), Loaded = value(11, 8), Sum = value(12, 8);
    MedVar P = R3, Out = R3;
    P.SSAVer = 2;
    Out.SSAVer = 3;
    if (V == Variant::OtherRegister) {
      Out = entry(4);
      Out.SSAVer = 3;
    }
    auto &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2];
    B0.Succs = {1, 2};
    B0.Ops.push_back(
        operation(NdOp::INT_EQUAL, Z, {X, MedVar::makeConst(0, 8)}));
    B0.Ops.push_back(branch(0x1020, Z));
    B1.Preds = {0};
    B1.Succs = {2};
    B1.Ops.push_back(operation(NdOp::LOAD, Loaded, {Y}));
    B2.Preds = {0, 1};
    PhiNode Phi;
    Phi.Output = P;
    Phi.Args = {{0, R3}, {1, Loaded}};
    B2.Phis = {Phi};
    if (V == Variant::AfterCall) {
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      B2.Ops.push_back(Call);
    }
    B2.Ops.push_back(
        operation(NdOp::INT_ADD, Sum, {X, MedVar::makeConst(12, 8)}));
    // A read of p before the selection sees the arm on every edge.
    const MedVar Extra = value(14, 8);
    if (V == Variant::Shared)
      B2.Ops.push_back(
          operation(NdOp::INT_ADD, Extra, {P, MedVar::makeConst(1, 8)}));
    if (V == Variant::SharedView) {
      MedVar View = P;
      View.Id = 98;
      View.Size = 4;
      const MedVar Low = value(15, 4);
      B2.Ops.push_back(
          operation(NdOp::INT_ADD, Low, {View, MedVar::makeConst(1, 4)}));
    }
    if (V == Variant::TakesTheArm)
      B2.Ops.push_back(operation(NdOp::SELECT, Out, {Z, P, Sum}));
    else
      B2.Ops.push_back(operation(NdOp::SELECT, Out, {Z, Sum, P}));
    B2.Ops.push_back(ret(V == Variant::Shared ? Extra : Out));
    const bool Folds = V == Variant::Skips;
    EXPECT_EQ(foldUnobservedPhiArms(Func), Folds);
    const auto &Args = Func.Blocks[2].Phis.front().Args;
    EXPECT_EQ(Args[0].second.isConst(), Folds);
    EXPECT_FALSE(Args[1].second.isConst());
  }
}

TEST(MedDominatedSelects, AMergeOnlyTheSkippedArmReadGoesWithIt) {
  //   block 0 (0x1000): branch to block 2 (0x1020) where x == 1
  //   block 1 (0x1010): r3 = 5; fall into block 2
  //   block 2 (0x1020): j = phi(5, r3 as entered); z = x == 0;
  //                     branch to block 4 (0x1040) where z
  //   block 3 (0x1030): l = load y; fall into block 4
  //   block 4 (0x1040): p = phi(j, l); r3 = z ? x + 12 : p; ret r3
  // Once p's arm from block 2 is zero nothing reads j, and both of block 2's
  // successors take R3 from elsewhere: j goes, and R3 as entered is read by
  // nothing.  j stays where block 2 calls a routine, which may read R3,
  // where block 3 returns before it writes R3, calls a routine before it
  // writes R3, or writes no R3 and passes j on to block 5, which returns
  // it.
  enum class Variant { Merges, CallInBlock, ReturnFirst, CallFirst, PassesOn };
  for (const Variant V :
       {Variant::Merges, Variant::CallInBlock, Variant::ReturnFirst,
        Variant::CallFirst, Variant::PassesOn}) {
    SCOPED_TRACE(static_cast<int>(V));
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(6);
    for (int I = 0; I < 6; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
    }
    const MedVar X = entry(1), Y = entry(2), R3 = entry(3);
    const MedVar One = value(10, 1), Z = value(11, 1), Loaded = value(12, 8);
    const MedVar Sum = value(13, 8);
    MedVar Five = R3, J = R3, P = R3, Out = R3;
    Five.SSAVer = 1;
    J.SSAVer = 2;
    P.SSAVer = 3;
    Out.SSAVer = 4;
    auto &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2],
         &B3 = Func.Blocks[3], &B4 = Func.Blocks[4];
    B0.Succs = {1, 2};
    B0.Ops.push_back(
        operation(NdOp::INT_EQUAL, One, {X, MedVar::makeConst(1, 8)}));
    B0.Ops.push_back(branch(0x1020, One));
    B1.Preds = {0};
    B1.Succs = {2};
    B1.Ops.push_back(operation(NdOp::COPY, Five, {MedVar::makeConst(5, 8)}));
    B2.Preds = {0, 1};
    B2.Succs = {3, 4};
    PhiNode Join;
    Join.Output = J;
    Join.Args = {{0, R3}, {1, Five}};
    B2.Phis = {Join};
    if (V == Variant::CallInBlock) {
      MedOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(MedVar::makeConst(0x2000, 8));
      B2.Ops.push_back(Call);
    }
    B2.Ops.push_back(
        operation(NdOp::INT_EQUAL, Z, {X, MedVar::makeConst(0, 8)}));
    B2.Ops.push_back(branch(0x1040, Z));
    B3.Preds = {2};
    B3.Succs = {4};
    const bool Leaves = V == Variant::ReturnFirst || V == Variant::PassesOn;
    if (V == Variant::ReturnFirst) {
      B3.Succs.clear();
      B3.Ops.push_back(ret(X));
    } else {
      if (V == Variant::CallFirst) {
        MedOp Call;
        Call.Opcode = NdOp::CALL;
        Call.addInput(MedVar::makeConst(0x2000, 8));
        B3.Ops.push_back(Call);
      }
      B3.Ops.push_back(operation(NdOp::LOAD, Loaded, {Y}));
    }
    MedVar Written = R3;
    Written.SSAVer = 5;
    if (!Leaves)
      B3.Ops.push_back(operation(NdOp::COPY, Written, {Loaded}));
    if (V == Variant::PassesOn) {
      B3.Succs = {5};
      Func.Blocks[5].Preds = {3};
      Func.Blocks[5].Ops.push_back(ret(Loaded));
    }
    B4.Preds = Leaves ? std::vector<int>{2} : std::vector<int>{2, 3};
    PhiNode Phi;
    Phi.Output = P;
    Phi.Args = {{2, J}};
    if (!Leaves)
      Phi.Args.push_back({3, Written});
    B4.Phis = {Phi};
    B4.Ops.push_back(
        operation(NdOp::INT_ADD, Sum, {X, MedVar::makeConst(12, 8)}));
    B4.Ops.push_back(operation(NdOp::SELECT, Out, {Z, Sum, P}));
    B4.Ops.push_back(ret(Out));
    // The arm folds either way: the call reads j, which p brought nowhere.
    EXPECT_TRUE(foldUnobservedPhiArms(Func));
    const bool Goes = V == Variant::Merges;
    EXPECT_EQ(Func.Blocks[2].Phis.empty(), Goes);
  }
}

TEST(MedDominatedSelects, AMergeBeforeATailCallStays) {
  //   block 0 (0x1000): branch to block 2 (0x1020) where x == 1
  //   block 1 (0x1010): r3 = 5; fall into block 2
  //   block 2 (0x1020): k = phi(r3 as entered, 5); tail call to 0x9000
  //                     where y == 0; else fall into block 3
  //   block 3 (0x1030): j = phi(k); z = x == 0; branch to block 5 where z
  //   block 4 (0x1040): l = load y; r3 = l; fall into block 5
  //   block 5 (0x1050): p = phi(j, r3); r3 = z ? x + 12 : p; ret r3
  // j goes with p's arm, but k stays: the tail call reads R3 as k.
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(6);
  for (int I = 0; I < 6; ++I) {
    Func.Blocks[I].Id = I;
    Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
  }
  const MedVar X = entry(1), Y = entry(2), R3 = entry(3);
  const MedVar One = value(10, 1), Zero = value(11, 1), Z = value(12, 1);
  const MedVar Loaded = value(13, 8), Sum = value(14, 8);
  MedVar Five = R3, K = R3, J = R3, Written = R3, P = R3, Out = R3;
  Five.SSAVer = 1;
  K.SSAVer = 2;
  J.SSAVer = 3;
  Written.SSAVer = 4;
  P.SSAVer = 5;
  Out.SSAVer = 6;
  auto &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2],
       &B3 = Func.Blocks[3], &B4 = Func.Blocks[4], &B5 = Func.Blocks[5];
  B0.Succs = {1, 2};
  B0.Ops.push_back(
      operation(NdOp::INT_EQUAL, One, {X, MedVar::makeConst(1, 8)}));
  B0.Ops.push_back(branch(0x1020, One));
  B1.Preds = {0};
  B1.Succs = {2};
  B1.Ops.push_back(operation(NdOp::COPY, Five, {MedVar::makeConst(5, 8)}));
  B2.Preds = {0, 1};
  B2.Succs = {3};
  PhiNode KPhi;
  KPhi.Output = K;
  KPhi.Args = {{0, R3}, {1, Five}};
  B2.Phis = {KPhi};
  B2.Ops.push_back(
      operation(NdOp::INT_EQUAL, Zero, {Y, MedVar::makeConst(0, 8)}));
  B2.Ops.push_back(branch(0x9000, Zero));
  B3.Preds = {2};
  B3.Succs = {4, 5};
  PhiNode JPhi;
  JPhi.Output = J;
  JPhi.Args = {{2, K}};
  B3.Phis = {JPhi};
  B3.Ops.push_back(operation(NdOp::INT_EQUAL, Z, {X, MedVar::makeConst(0, 8)}));
  B3.Ops.push_back(branch(0x1050, Z));
  B4.Preds = {3};
  B4.Succs = {5};
  B4.Ops.push_back(operation(NdOp::LOAD, Loaded, {Y}));
  B4.Ops.push_back(operation(NdOp::COPY, Written, {Loaded}));
  B5.Preds = {3, 4};
  PhiNode PPhi;
  PPhi.Output = P;
  PPhi.Args = {{3, J}, {4, Written}};
  B5.Phis = {PPhi};
  B5.Ops.push_back(
      operation(NdOp::INT_ADD, Sum, {X, MedVar::makeConst(12, 8)}));
  B5.Ops.push_back(operation(NdOp::SELECT, Out, {Z, Sum, P}));
  B5.Ops.push_back(ret(Out));
  EXPECT_TRUE(foldUnobservedPhiArms(Func));
  EXPECT_TRUE(Func.Blocks[5].Phis.front().Args[0].second.isConst());
  EXPECT_TRUE(Func.Blocks[3].Phis.empty());
  EXPECT_EQ(Func.Blocks[2].Phis.size(), 1u);
}

TEST(MedDominatedSelects, ABranchBackIntoTheBlockDecidesNoArm) {
  //   block 0 (0x1000): fall into block 1
  //   block 1 (0x1010): q = phi(x, n); p = phi(r3 as entered, l);
  //                     c = q == 0; r3 = c ? x + 12 : p; n = q + 1;
  //                     l = load y; fall into block 2
  //   block 2 (0x1020): branch to block 1 where c; else block 3
  //   block 3 (0x1030): ret r3
  // The edge back into block 1 leaves where c held, but block 1 tests the
  // next q: the selection may take what l loaded there.
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    Func.Blocks[I].Id = I;
    Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
  }
  const MedVar X = entry(1), Y = entry(2), R3 = entry(3);
  const MedVar Q = value(10, 8), C = value(11, 1), Sum = value(12, 8);
  const MedVar Next = value(13, 8), Loaded = value(14, 8);
  MedVar P = R3, Out = R3;
  P.SSAVer = 2;
  Out.SSAVer = 3;
  auto &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2],
       &B3 = Func.Blocks[3];
  B0.Succs = {1};
  B1.Preds = {0, 2};
  B1.Succs = {2};
  PhiNode QPhi, PPhi;
  QPhi.Output = Q;
  QPhi.Args = {{0, X}, {2, Next}};
  PPhi.Output = P;
  PPhi.Args = {{0, R3}, {2, Loaded}};
  B1.Phis = {QPhi, PPhi};
  B1.Ops.push_back(operation(NdOp::INT_EQUAL, C, {Q, MedVar::makeConst(0, 8)}));
  B1.Ops.push_back(
      operation(NdOp::INT_ADD, Sum, {X, MedVar::makeConst(12, 8)}));
  B1.Ops.push_back(operation(NdOp::SELECT, Out, {C, Sum, P}));
  B1.Ops.push_back(
      operation(NdOp::INT_ADD, Next, {Q, MedVar::makeConst(1, 8)}));
  B1.Ops.push_back(operation(NdOp::LOAD, Loaded, {Y}));
  B2.Preds = {1};
  B2.Succs = {1, 3};
  B2.Ops.push_back(branch(0x1010, C));
  B3.Preds = {2};
  B3.Ops.push_back(ret(Out));
  EXPECT_FALSE(foldUnobservedPhiArms(Func));
  EXPECT_FALSE(Func.Blocks[1].Phis[1].Args[1].second.isConst());
}
} // namespace
