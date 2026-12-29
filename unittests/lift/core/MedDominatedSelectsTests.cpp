//===- MedDominatedSelectsTests.cpp - Selections a branch decides ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check which selections a dominating conditional branch decides.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedDominatedSelects.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/ARM/ARMRegs.h"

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

TEST(MedDominatedSelects, LoopReloadRequiresTheSameNonzeroWordOnEveryEdge) {
  enum class Path {
    Both,
    ZeroEntry,
    ZeroBackedge,
    OtherSlot,
    Partial,
    Clobber,
    Unknown,
    Call,
    Exceptional,
    Volatile
  };
  for (Arch A : {Arch::X86, Arch::X64})
    for (Path P : {Path::Both, Path::ZeroEntry, Path::ZeroBackedge,
                   Path::OtherSlot, Path::Partial, Path::Clobber, Path::Unknown,
                   Path::Call, Path::Exceptional, Path::Volatile}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(P));
      MedFunc F;
      F.Entry = 0x1000;
      F.Blocks.resize(5);
      for (int I = 0; I < 5; ++I) {
        F.Blocks[I].Id = I;
        F.Blocks[I].StartAddr = F.Entry + 16 * I;
      }
      auto &Start = F.Blocks[0], &Spill = F.Blocks[1], &Scan = F.Blocks[2],
           &Repeat = F.Blocks[3], &Exit = F.Blocks[4];
      const auto &Regs = getTargetRegInfo(A);
      auto SP = entry(1);
      SP.TheArch = A;
      SP.Size = Regs.PointerSize;
      SP.RegOff = Regs.StackPointer;
      auto Old = entry(2);
      Old.TheArch = A;
      Old.Size = 4;
      auto Dest = Old;
      ++Dest.SSAVer;
      auto X = value(3, 4), Slot = value(4, SP.Size), Other = value(5, SP.Size);
      auto Check = value(6, 1), IsZero = value(7, 1), Again = value(8, 1);
      auto Load = value(9, 4), Next = value(10, 4);
      const auto Zero = MedVar::makeConst(0, 4);

      Start.Succs = {1, 4};
      Start.Ops = {
          operation(NdOp::COPY, SP, {SP}),
          operation(NdOp::INT_SUB, Slot, {SP, MedVar::makeConst(8, SP.Size)}),
          operation(NdOp::INT_SUB, Other, {SP, MedVar::makeConst(12, SP.Size)}),
          operation(P == Path::ZeroEntry ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                    Check, {X, Zero}),
          branch(Exit.StartAddr, Check)};
      Spill.Preds = {0};
      Spill.Succs = {2};
      Spill.Ops = {operation(NdOp::STORE, {}, {Slot, X}),
                   operation(NdOp::STORE, {}, {Other, Zero})};
      Scan.Preds = {1, 3};
      Scan.Succs = {3};
      Scan.Ops = {operation(NdOp::LOAD, Load, {Slot}),
                  operation(NdOp::INT_EQUAL, IsZero, {Load, Zero}),
                  operation(NdOp::SELECT, Dest, {IsZero, Old, value(11, 4)})};
      Repeat.Preds = {2};
      Repeat.Succs = {2, 4};
      Repeat.Ops.push_back(
          operation(NdOp::LOAD, Next, {P == Path::OtherSlot ? Other : Slot}));
      if (P == Path::Partial || P == Path::Clobber || P == Path::Unknown)
        Repeat.Ops.push_back(
            operation(NdOp::STORE, {},
                      {P == Path::Unknown ? value(12, SP.Size) : Slot,
                       MedVar::makeConst(0, P == Path::Partial ? 1 : 4)}));
      if (P == Path::Call)
        Repeat.Ops.push_back(
            operation(NdOp::CALL, {}, {MedVar::makeConst(0x2000, SP.Size)}));
      if (P == Path::Exceptional)
        Scan.ExceptionalPreds.emplace_back();
      if (P == Path::Volatile)
        Scan.Ops.front().MemoryOrdering = NdMemoryOrdering::Acquire;
      Repeat.Ops.push_back(operation(
          P == Path::ZeroBackedge ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, Again,
          {Next, Zero}));
      Repeat.Ops.push_back(branch(Scan.StartAddr, Again));
      Exit.Preds = {0, 3};
      Exit.Ops = {ret(Zero)};
      EXPECT_EQ(foldDominatedSelects(F), P == Path::Both);
      EXPECT_EQ(Scan.Ops.front().Opcode, NdOp::LOAD);
      EXPECT_EQ(Scan.Ops.back().Opcode,
                P == Path::Both ? NdOp::COPY : NdOp::SELECT);
      if (P == Path::Both)
        EXPECT_EQ(Scan.Ops.back().Inputs[0], value(11, 4));
    }
}

TEST(MedDominatedSelects, SkippedStackUpdatesDoNotReachTheNextLoad) {
  for (bool Join : {false, true})
    for (bool SameFlag : {false, true}) {
      SCOPED_TRACE(Join);
      SCOPED_TRACE(SameFlag);
      Shape F(NdOp::INT_EQUAL, Join);
      MedVar SP = entry(6);
      SP.RegOff = armreg::SP;
      SP.Size = 4;
      SP.TheArch = Arch::ARM;
      MedVar Restored = value(16, 4), Next = SP;
      ++Next.SSAVer;
      auto &First = F.Func.Blocks[0].Ops;
      First.pop_back();
      First.push_back(
          operation(NdOp::INT_ADD, Restored, {SP, MedVar::makeConst(16, 4)}));
      const MedVar Flag = SameFlag ? F.Z : value(17, 1);
      First.push_back(operation(NdOp::SELECT, Next, {Flag, Restored, SP}));
      First.push_back(branch(0x1040, F.Z));
      auto &Ops = F.Func.Blocks[2].Ops;
      Ops = {operation(NdOp::LOAD, value(18, 4), {Next})};
      // An observer on the other edge still needs the real restored SP.
      auto &Other = F.Func.Blocks[4].Ops;
      Other.insert(Other.begin(), operation(NdOp::STORE, {}, {Next, F.X}));
      const bool Skipped = SameFlag && !Join;
      EXPECT_EQ(foldDominatedSelects(F.Func), Skipped);
      EXPECT_EQ(Ops.front().Inputs[0], Skipped ? SP : Next);
      EXPECT_EQ(Other.front().Inputs[0], Next);
      EXPECT_EQ(First[2].Opcode, NdOp::SELECT);
    }
}

TEST(MedDominatedSelects, TheZeroFlagOfAComparisonIsTheComparison) {
  // `cmp x, y` tests x - y with zero, and the branch below x with y.
  const MedVar Zero = MedVar::makeConst(0, 8);
  struct Case {
    const char *What;
    NdOp Difference;
    MedVar Compared;
    uint16_t Size;
    bool Folds;
    NdOp Above = NdOp::INT_NOTEQUAL;
    NdOp Below = NdOp::INT_EQUAL;
  };
  for (const Case &C :
       {Case{"flag", NdOp::INT_SUB, Zero, 8, true},
        Case{"sum", NdOp::INT_ADD, Zero, 8, false},
        Case{"other number", NdOp::INT_SUB, MedVar::makeConst(1, 8), 8, false},
        Case{"low half", NdOp::INT_SUB, MedVar::makeConst(0, 4), 4, false},
        // The sign of a difference that overflows is wrong.
        Case{"sign flag", NdOp::INT_SUB, Zero, 8, false, NdOp::INT_SLESS,
             NdOp::INT_SLESS}}) {
    SCOPED_TRACE(C.What);
    Shape F(NdOp::INT_EQUAL, /*Join=*/false);
    const MedVar Difference = value(20, C.Size);
    F.Func.Blocks[0].Ops[0] = operation(C.Above, F.Z, {F.X, F.Y});
    auto &Ops = F.Func.Blocks[2].Ops;
    Ops[0] = operation(C.Below, F.S, {Difference, C.Compared});
    Ops.insert(Ops.begin(), operation(C.Difference, Difference, {F.X, F.Y}));
    EXPECT_EQ(foldDominatedSelects(F.Func), C.Folds);
    ASSERT_EQ(Ops[3].Opcode, C.Folds ? NdOp::COPY : NdOp::SELECT);
    if (C.Folds)
      EXPECT_EQ(Ops[3].Inputs[0], F.Old);
  }
}

TEST(MedDominatedSelects, AStackPointerIsTheArmItsBranchTook) {
  // `addeq sp, sp, #16; popeq {r11, pc}`: the return below the test reads
  // the restored stack pointer, and the code it skips to the one before.
  for (bool IsStackPointer : {true, false}) {
    SCOPED_TRACE(IsStackPointer);
    Shape F(NdOp::INT_EQUAL, /*Join=*/false);
    MedVar SP = entry(6);
    SP.RegOff = IsStackPointer ? armreg::SP : armreg::R4;
    SP.Size = 4;
    SP.TheArch = Arch::ARM;
    MedVar Next = SP, Joined = SP;
    Next.SSAVer = 1;
    Joined.SSAVer = 2;
    const MedVar Restored = value(16, 4);
    MedBlock &Test = F.Func.Blocks[0], &Goes = F.Func.Blocks[1],
             &Join = F.Func.Blocks[2], &Other = F.Func.Blocks[3],
             &Returns = F.Func.Blocks[4];
    Test.Ops.pop_back();
    Test.Ops.push_back(
        operation(NdOp::INT_ADD, Restored, {SP, MedVar::makeConst(16, 4)}));
    Test.Ops.push_back(operation(NdOp::SELECT, Next, {F.Z, Restored, SP}));
    // The branch comes after a read that either arm can reach.
    Test.Ops.push_back(operation(NdOp::LOAD, value(17, 4), {Next}));
    Test.Ops.push_back(branch(0x1040, F.Z));
    Goes.Ops.insert(Goes.Ops.begin(),
                    operation(NdOp::LOAD, value(18, 4), {Next}));
    Returns.Ops.insert(Returns.Ops.begin(),
                       operation(NdOp::LOAD, value(19, 4), {Next}));
    // Block 2 joins the skipped side with an edge of the test itself.
    Join.Preds = {1, 0, 4};
    Join.Phis.push_back({Joined, {{1, Next}, {0, Next}, {4, Next}}});
    Test.Succs = {1, 2};
    Test.Ops.back() = branch(0x1020, F.Z);
    Returns.Preds.clear();
    Returns.Succs = {2};
    // Nothing enters block 4 any more, and nothing is known there.
    ASSERT_EQ(Other.Preds.size(), 1u);
    MedFunc Skipped = F.Func;
    Skipped.SkippedSSA = true;
    EXPECT_FALSE(readDecidedStackPointers(Skipped, Arch::ARM));
    EXPECT_EQ(readDecidedStackPointers(F.Func, Arch::ARM), IsStackPointer);
    EXPECT_EQ(Test.Ops[2].Opcode, NdOp::SELECT);
    EXPECT_EQ(Test.Ops[2].Output, Next);
    EXPECT_EQ(Test.Ops[3].Inputs[0], Next);
    EXPECT_EQ(Goes.Ops.front().Inputs[0], IsStackPointer ? SP : Next);
    EXPECT_EQ(Join.Phis.front().Args[0].second, IsStackPointer ? SP : Next);
    EXPECT_EQ(Join.Phis.front().Args[1].second,
              IsStackPointer ? Restored : Next);
    EXPECT_EQ(Join.Phis.front().Args[2].second, Next);
    EXPECT_EQ(Returns.Ops.front().Inputs[0], Next);
  }
}

TEST(MedDominatedSelects, AStackPointerBelowAJoinStaysChosen) {
  // Both edges of the test reach the read.
  Shape F(NdOp::INT_EQUAL, /*Join=*/true);
  MedVar SP = entry(6);
  SP.RegOff = armreg::SP;
  SP.Size = 4;
  SP.TheArch = Arch::ARM;
  MedVar Next = SP;
  Next.SSAVer = 1;
  auto &Test = F.Func.Blocks[0].Ops;
  Test.insert(Test.begin() + 1,
              operation(NdOp::SELECT, Next, {F.Z, value(16, 4), SP}));
  auto &Ops = F.Func.Blocks[2].Ops;
  Ops.insert(Ops.begin(), operation(NdOp::LOAD, value(18, 4), {Next}));
  EXPECT_FALSE(readDecidedStackPointers(F.Func, Arch::ARM));
  EXPECT_EQ(Ops.front().Inputs[0], Next);
}

TEST(MedDominatedSelects, PredicatedShiftDoesNotReadIPOnTheSkippedEdge) {
  for (bool Observed : {false, true}) {
    MedFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + I * 16;
    }
    auto &From = F.Blocks[0], &Load = F.Blocks[1], &Join = F.Blocks[2];
    auto IP = entry(12);
    IP.Size = 4;
    IP.TheArch = Arch::ARM;
    IP.RegOff = armreg::R12;
    auto Loaded = IP, Merged = IP;
    Loaded.SSAVer = 1;
    Merged.SSAVer = 2;
    const auto Z = value(13, 1), Mask = value(14, 4), Shift = value(15, 4),
               Result = value(16, 4);
    From.Succs = {1, 2};
    From.Ops.push_back(branch(0x1020, Z));
    Load.Preds = {0};
    Load.Succs = {2};
    Load.Ops.push_back(operation(NdOp::LOAD, Loaded, {entry(1)}));
    Join.Preds = {0, 1};
    Join.Phis.push_back({Merged, {{0, IP}, {1, Loaded}}});
    Join.Ops.push_back(
        operation(NdOp::INT_AND, Mask, {Merged, MedVar::makeConst(255, 4)}));
    Join.Ops.push_back(
        operation(NdOp::INT_LEFT, Shift, {MedVar::makeConst(1, 4), Mask}));
    Join.Ops.push_back(
        operation(NdOp::SELECT, Result, {Z, MedVar::makeConst(0, 4), Shift}));
    Join.Ops.push_back(
        operation(NdOp::CALL, {},
                  {MedVar::makeConst(0x2000, 4), Observed ? Shift : Result}));
    Join.Ops.back().IsTailCall = true;
    EXPECT_EQ(foldUnobservedPhiArms(F), !Observed);
    ASSERT_EQ(Join.Phis.size(), Observed ? 1u : 2u);
    EXPECT_EQ(Join.Phis.front().Args.front().second, IP);
    EXPECT_EQ(Join.Ops.front().Inputs[0], Join.Phis.back().Output);
    if (!Observed) {
      EXPECT_EQ(Join.Phis.back().Output.Kind, MedVar::Temp);
      EXPECT_TRUE(Join.Phis.back().Args.front().second.isConst());
      EXPECT_EQ(Join.Phis.back().Args.back().second, Loaded);
    }
  }
}

TEST(MedDominatedSelects, ARMConditionalComparisonNeedsEveryUseGuarded) {
  enum Variant {
    EqualGuards,
    OtherArm,
    OppositeUsers,
    Unguarded,
    Join,
    OtherTest,
    NarrowView,
    MemoryRead,
    DifferentVersion
  };
  for (auto Variant : {EqualGuards, OtherArm, OppositeUsers, Unguarded, Join,
                       OtherTest, NarrowView, MemoryRead, DifferentVersion}) {
    SCOPED_TRACE(Variant);
    MedFunc Func;
    MedBlock &Block = Func.Blocks.emplace_back();
    const auto Cond = value(1, 1);
    MedVar Selected = value(2, 4);
    Selected.Kind = MedVar::Reg;
    Selected.TheArch = Arch::ARM;
    Selected.RegOff = armreg::R1;
    auto Read = Selected;
    if (Variant == NarrowView)
      Read.Size = 2;
    if (Variant == DifferentVersion)
      ++Read.SSAVer;
    const auto Yes = MedVar::makeConst(267, 4), No = MedVar::makeConst(33, 4);
    const auto Diff = value(3, 4), Zero = value(4, 1);
    const auto Other = MedVar::makeConst(0, 1);
    auto &Ops = Block.Ops;
    Ops.push_back(operation(NdOp::SELECT, Selected, {Cond, Yes, No}));
    Ops.push_back(Variant == MemoryRead
                      ? operation(NdOp::LOAD, Diff, {Read})
                      : operation(NdOp::INT_SUB, Diff,
                                  {Read, MedVar::makeConst(7, Read.Size)}));
    Ops.push_back(
        operation(NdOp::INT_EQUAL, Zero, {Diff, MedVar::makeConst(0, 4)}));
    const auto Guard = Variant == OtherTest ? value(5, 1) : Cond;
    const bool FalseArm = Variant == OtherArm;
    Ops.push_back(
        operation(NdOp::SELECT, value(6, 1),
                  {Guard, FalseArm ? Other : Zero, FalseArm ? Zero : Other}));
    if (Variant == OppositeUsers)
      Ops.push_back(operation(NdOp::SELECT, value(7, 1), {Cond, Other, Zero}));
    if (Variant == Unguarded)
      Ops.push_back(ret(Diff));
    if (Variant == Join) {
      auto &Phi = Block.Phis.emplace_back();
      Phi.Output = value(8, 4);
      Phi.Args.emplace_back(0, Diff);
    }
    // The architectural register has an independent, unconditional user.
    // Only the input of the predicated computation may be simplified.
    Ops.push_back(operation(NdOp::COPY, value(9, 4), {Selected}));
    const bool Decided = Variant == EqualGuards || Variant == OtherArm;
    EXPECT_EQ(foldDominatedSelects(Func), Decided);
    EXPECT_EQ(Ops[1].Inputs[0], Decided ? (FalseArm ? No : Yes) : Read);
    EXPECT_EQ(Ops[0].Opcode, NdOp::SELECT);
    EXPECT_EQ(Ops.back().Inputs[0], Selected);
  }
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

TEST(MedDominatedSelects, ARMSelectionBeforeALoadMustCoverEveryUse) {
  // addlt r2, r0, #12 followed by ldrge r2, [r0, #20]. Swapping
  // the branch or observing r2 before the load keeps the entry value.
  enum class Shape { Opposite, Same, ReadBeforeLoad, OtherCondition };
  for (Shape S : {Shape::Opposite, Shape::Same, Shape::ReadBeforeLoad,
                  Shape::OtherCondition}) {
    SCOPED_TRACE(static_cast<int>(S));
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = Func.Entry + 0x10 * I;
    }
    auto &First = Func.Blocks[0], &Load = Func.Blocks[1],
         &Join = Func.Blocks[2];
    First.Succs = {1, 2};
    Load.Preds = {0};
    Load.Succs = {2};
    Join.Preds = {0, 1};
    MedVar R2 = entry(2);
    R2.TheArch = Arch::ARM;
    R2.Size = 4;
    R2.RegOff = armreg::R2;
    MedVar Set = R2, Loaded = R2, Merged = R2;
    Set.SSAVer = 1;
    Loaded.SSAVer = 2;
    Merged.SSAVer = 3;
    const MedVar Test = value(10, 1);
    First.Ops.push_back(operation(NdOp::COPY, R2, {R2}));
    First.Ops.push_back(
        operation(NdOp::SELECT, Set, {Test, MedVar::makeConst(12, 4), R2}));
    First.Ops.push_back(
        branch(S == Shape::Same ? 0x1010 : 0x1020,
               S == Shape::OtherCondition ? value(12, 1) : Test));
    if (S == Shape::ReadBeforeLoad)
      Load.Ops.push_back(operation(NdOp::LOAD, value(13, 4), {Set}));
    Load.Ops.push_back(operation(NdOp::LOAD, Loaded, {value(11, 4)}));
    PhiNode Phi;
    Phi.Output = Merged;
    Phi.Args = {{0, Set}, {1, Loaded}};
    Join.Phis.push_back(Phi);
    Join.Ops.push_back(ret(Merged));
    const bool Fold = S == Shape::Opposite;
    EXPECT_EQ(foldUnobservedPhiArms(Func), Fold);
    EXPECT_EQ(First.Ops.size(), Fold ? 2u : 3u);
    if (Fold) {
      EXPECT_EQ(First.Ops.front().Opcode, NdOp::COPY);
      EXPECT_EQ(First.Ops.front().Inputs[0].ConstVal, 12u);
    }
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

TEST(MedDominatedSelects, RepeatedCompoundARMPredicatesRequireTheSameFlags) {
  for (bool Signed : {false, true})
    for (bool ChangedFlag : {false, true}) {
      MedFunc F;
      F.Blocks.resize(1);
      auto &Ops = F.Blocks.front().Ops;
      auto Temp = [](int Id, uint16_t Size = 1) {
        MedVar V = value(Id, Size);
        V.TheArch = Arch::ARM;
        return V;
      };
      MedVar R = Temp(1, 4);
      R.Kind = MedVar::Reg;
      R.RegOff = armreg::R5;
      MedVar Old = R;
      Old.SSAVer = 0;
      const MedVar Z = Temp(2), Flag = Temp(3), Overflow = Temp(4);
      const auto Predicate = [&](int Id, MedVar Input) {
        if (Signed)
          Ops.push_back(
              operation(NdOp::INT_NOTEQUAL, Temp(Id), {Input, Overflow}));
        else
          Ops.push_back(operation(NdOp::BOOL_NOT, Temp(Id), {Input}));
        Ops.push_back(operation(NdOp::BOOL_OR, Temp(Id + 1), {Temp(Id), Z}));
        return Temp(Id + 1);
      };
      const MedVar First = Predicate(5, Flag);
      const auto Word = MedVar::makeConst(7, 4);
      Ops.push_back(operation(NdOp::SELECT, R, {First, Word, Old}));
      const MedVar Next = Predicate(7, ChangedFlag ? Temp(12) : Flag);
      const auto At = Ops.size();
      Ops.push_back(operation(NdOp::INT_SUB, Temp(9, 4), {Temp(13, 4), R}));
      Ops.push_back(operation(NdOp::INT_EQUAL, Temp(10), {Temp(9, 4), Word}));
      Ops.push_back(operation(NdOp::SELECT, Temp(11), {Next, Temp(10), Z}));
      Ops.push_back(ret(Temp(11)));
      foldDominatedSelects(F);
      EXPECT_EQ(Ops[At].Inputs[1], ChangedFlag ? R : Word);
    }
}

TEST(MedDominatedSelects, AnARMArgumentArmNothingObservesIsDropped) {
  // `cmp r0, #0; itt ne; ldrbne r3, [r0, #5]; tstne r3, #0x18; beq out;
  // bl f; out: bx lr`, the load an instruction guard:
  //   block 0 (0x1000): r3 as entered; z = r0 == 0; branch to block 2
  //                     (0x1020) where z
  //   block 1 (0x1010): l = load r0; fall into block 2
  //   block 2 (0x1020): p = phi(r3, l); t = p & 0x18; nz = !z;
  //                     n = nz ? t == 0 : z; branch to block 4 (0x1040)
  //                     where n
  //   block 3 (0x1030): call f; fall into block 4
  //   block 4 (0x1040): return
  // Where block 0 skips the load the test keeps z, which goes straight on
  // to the return: what R3 held is never read, so neither its arm nor the
  // copy that declares it on entry stays.  Both stay where that way meets a
  // call that takes registers its operands do not name, where z does not
  // decide the branch, and for R1, which a return hands back.
  enum class Variant {
    Drops,
    RestoredRegister,
    UnrestoredRegister,
    ObservedBeforeRestore,
    CallOnTheWay,
    Undecided,
    ReturnRegister,
    RenamedSeedWithLiveInput,
    DeepCondition,
    CrossBlockSelect,
    MissingFallthrough
  };
  for (const Variant V :
       {Variant::Drops, Variant::RestoredRegister, Variant::UnrestoredRegister,
        Variant::ObservedBeforeRestore, Variant::CallOnTheWay,
        Variant::Undecided, Variant::ReturnRegister,
        Variant::RenamedSeedWithLiveInput, Variant::DeepCondition,
        Variant::CrossBlockSelect, Variant::MissingFallthrough}) {
    SCOPED_TRACE(static_cast<int>(V));
    const auto Arm32 = [](int Id, uint64_t RegOff) {
      MedVar Var;
      Var.Id = Id;
      Var.Size = 4;
      Var.SSAVer = 0;
      Var.Kind = MedVar::Reg;
      Var.RegOff = RegOff;
      Var.TheArch = Arch::ARM;
      return Var;
    };
    const auto Temp = [](int Id, uint16_t Size) {
      MedVar Var = value(Id, Size);
      Var.TheArch = Arch::ARM;
      return Var;
    };
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.Blocks.resize(5);
    for (int I = 0; I < 5; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
    }
    const MedVar R0 = Arm32(1, 0), R2 = Arm32(2, 8);
    const bool Saved = V == Variant::RestoredRegister ||
                       V == Variant::UnrestoredRegister ||
                       V == Variant::ObservedBeforeRestore;
    const MedVar Incoming = Arm32(3, Saved                          ? 24
                                     : V == Variant::ReturnRegister ? 4
                                                                    : 12);
    MedVar R = Incoming;
    if (V == Variant::RenamedSeedWithLiveInput)
      R.SSAVer = 1;
    MedVar P = R;
    P.SSAVer = 2;
    const MedVar Z = Temp(10, 1), Loaded = Temp(11, 4), T = Temp(12, 4),
                 NZ = Temp(13, 1), E = Temp(14, 1), N = Temp(15, 1),
                 W = Temp(16, 1);
    auto &B0 = Func.Blocks[0], &B1 = Func.Blocks[1], &B2 = Func.Blocks[2],
         &B3 = Func.Blocks[3], &B4 = Func.Blocks[4];
    B0.Succs = {1, 2};
    B0.Ops.push_back(operation(NdOp::COPY, R, {Incoming}));
    if (V == Variant::RenamedSeedWithLiveInput)
      B0.Ops.push_back(operation(NdOp::STORE, {}, {R0, Incoming}));
    B0.Ops.push_back(
        operation(NdOp::INT_EQUAL, Z, {R0, MedVar::makeConst(0, 4)}));
    B0.Ops.push_back(
        operation(NdOp::INT_EQUAL, W, {R2, MedVar::makeConst(0, 4)}));
    B0.Ops.push_back(branch(0x1020, Z));
    B1.Preds = {0};
    B1.Succs = {2};
    B1.Ops.push_back(operation(NdOp::LOAD, Loaded, {R0}));
    B2.Preds = {0, 1};
    B2.Succs = {3, 4};
    PhiNode Phi;
    Phi.Output = P;
    Phi.Args = {{0, R}, {1, Loaded}};
    B2.Phis = {Phi};
    B2.Ops.push_back(
        operation(NdOp::INT_AND, T, {P, MedVar::makeConst(0x18, 4)}));
    B2.Ops.push_back(operation(NdOp::BOOL_NOT, NZ, {Z}));
    B2.Ops.push_back(
        operation(NdOp::INT_EQUAL, E, {T, MedVar::makeConst(0, 4)}));
    MedVar Guard = NZ;
    if (V == Variant::DeepCondition) {
      // Each link is the condition of the next selection. Exhausting the
      // proof budget must leave the path to the opaque call open.
      for (int I = 0; I < 256; ++I) {
        MedVar Next = Temp(20 + I, 1);
        B2.Ops.push_back(operation(
            NdOp::SELECT, Next,
            {Guard, MedVar::makeConst(1, 1), MedVar::makeConst(0, 1)}));
        Guard = Next;
      }
    }
    B2.Ops.push_back(operation(NdOp::SELECT, N, {Guard, E, Z}));
    const bool Independent =
        V == Variant::Undecided || V == Variant::MissingFallthrough;
    B2.Ops.push_back(branch(0x1040, Independent ? W : N));
    if (V == Variant::MissingFallthrough)
      B2.Succs = {4};
    B3.Preds = {2};
    B3.Succs = {4};
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.addInput(MedVar::makeConst(0x2000, 4));
    B3.Ops.push_back(Call);
    B4.Preds = {2, 3};
    if (V == Variant::CallOnTheWay)
      B4.Ops.push_back(Call);
    // A saved register may carry an unobserved result until the epilogue.
    // An actual read, or returning without the restore, keeps the input.
    if (V == Variant::ObservedBeforeRestore)
      B4.Ops.push_back(operation(NdOp::STORE, {}, {R0, T}));
    if (Saved && V != Variant::UnrestoredRegister) {
      MedVar Restored = R;
      Restored.SSAVer = 3;
      B4.Ops.push_back(operation(NdOp::LOAD, Restored, {R0}));
    }
    B4.Ops.push_back(ret(MedVar::makeConst(0, 4)));
    if (V == Variant::CrossBlockSelect) {
      MedBlock Split;
      Split.Id = 5;
      Split.StartAddr = 0x1050;
      Split.Ops.assign(B2.Ops.end() - 2, B2.Ops.end());
      B2.Ops.resize(B2.Ops.size() - 2);
      Split.Preds = {2};
      Split.Succs = B2.Succs;
      B2.Succs = {5};
      B3.Preds = {5};
      B4.Preds = {5, 3};
      Func.Blocks.push_back(std::move(Split));
    }
    if (V == Variant::ReturnRegister) {
      MedFunc Body = Func;
      Body.Params = {R0, R};
      for (auto &Param : Body.Params)
        Param.Kind = MedVar::Param;
      Body.CompleteLiftCoverage = true;
      Body.ReturnType = NdType::makeInt(4);
      const auto Difference = Temp(30, 4), Flag = Temp(31, 1);
      auto &Ops = Body.Blocks.front().Ops;
      Ops.insert(
          Ops.begin() + 1,
          {operation(NdOp::INT_SUB, Difference, {R0, MedVar::makeConst(0, 4)}),
           operation(NdOp::INT_EQUAL, Flag,
                     {Difference, MedVar::makeConst(0, 4)})});
      Body.Blocks[2].Ops[1].Inputs[0] = Flag;
      Body.ModuleAnalysisRoots.insert(Body.Entry);
      EXPECT_TRUE(armSourceSecondArgumentUnread(Body));
      Ops[1].Inputs[1] = MedVar::makeConst(1, 4);
      EXPECT_FALSE(armSourceSecondArgumentUnread(Body));
      Ops[1].Inputs[1] = MedVar::makeConst(0, 2);
      EXPECT_FALSE(armSourceSecondArgumentUnread(Body));
      Ops[1].Inputs[1] = MedVar::makeConst(0, 4);
      EXPECT_TRUE(armSourceSecondArgumentUnread(Body));
      Body.ReturnType = NdType::makeInt(8);
      EXPECT_FALSE(armSourceSecondArgumentUnread(Body));
      Body.ReturnType = NdType::makeInt(4);
      Body.Blocks.back().Ops.front() = ret(P);
      EXPECT_FALSE(armSourceSecondArgumentUnread(Body));
    }
    const bool Drops = V == Variant::Drops || V == Variant::RestoredRegister ||
                       V == Variant::RenamedSeedWithLiveInput ||
                       V == Variant::CrossBlockSelect;
    EXPECT_EQ(foldUnobservedPhiArms(Func), Drops);
    EXPECT_EQ(Func.Blocks[2].Phis.front().Args[0].second.isConst(), Drops);
    EXPECT_FALSE(Func.Blocks[2].Phis.front().Args[1].second.isConst());
    const bool Declared = Func.Blocks[0].Ops.front().Opcode == NdOp::COPY &&
                          Func.Blocks[0].Ops.front().Output.RegOff == R.RegOff;
    if (!Saved)
      EXPECT_EQ(Declared, !Drops || V == Variant::RenamedSeedWithLiveInput);
  }
}

namespace {
struct ThumbArgumentMerge {
  MedFunc Func;
  MedVar Incoming = value(3, 4);
  MedVar Merged;
  MedVar Repeat = value(20, 1);

  ThumbArgumentMerge(uint16_t Width, bool Backedge) {
    Incoming.Kind = MedVar::Reg;
    Incoming.TheArch = Arch::ARM;
    Incoming.RegOff = 12; // R3
    Incoming.Size = Width;
    Incoming.SSAVer = 0;
    Merged = Incoming;
    Merged.SSAVer = 1;
    Func.Entry = 0x1000;
    Func.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      Func.Blocks[I].Id = I;
      Func.Blocks[I].StartAddr = 0x1000 + 0x10 * static_cast<va_t>(I);
    }
    auto &Entry = Func.Blocks[0], &Merge = Func.Blocks[1],
         &Other = Func.Blocks[2];
    Entry.Ops.push_back(operation(NdOp::COPY, Incoming, {Incoming}));
    Entry.Ops.push_back(
        operation(NdOp::LOAD, Repeat, {MedVar::makeConst(0x2000, 4)}));
    PhiNode P;
    P.Output = Merged;
    const int OtherPred = Backedge ? 1 : 2;
    P.Args = {{0, Incoming}, {OtherPred, MedVar::makeConst(0, Width)}};
    Merge.Phis.push_back(P);
    Merge.Preds = {0, OtherPred};
    if (Backedge) {
      Entry.Succs = {1};
      Merge.Succs = {1, 2};
      Other.Preds = {1};
      Other.Ops.push_back(ret(MedVar::makeConst(0, 4)));
    } else {
      Entry.Succs = {1, 2};
      Entry.Ops.push_back(branch(Merge.StartAddr, Repeat));
      Other.Preds = {0};
      Other.Succs = {1};
    }
  }
};

TEST(MedDominatedSelects, AnEntryFlagCopyCanPrecedeAnARMArgumentCopy) {
  for (bool ReadsArgument : {false, true}) {
    SCOPED_TRACE(ReadsArgument);
    ThumbArgumentMerge F(4, /*Backedge=*/false);
    MedBlock &Entry = F.Func.Blocks[0], &Merge = F.Func.Blocks[1];
    MedVar Flag = F.Repeat;
    Flag.Kind = MedVar::Flag;
    Flag.TheArch = Arch::ARM;
    Flag.SSAVer = 0;
    Flag.Id = 21;
    Flag.RegOff = armreg::CFLAG;
    Entry.Ops.insert(Entry.Ops.begin(), operation(NdOp::COPY, Flag, {Flag}));
    if (ReadsArgument)
      Entry.Ops.insert(Entry.Ops.begin() + 2,
                       operation(NdOp::STORE, {},
                                 {MedVar::makeConst(0x3000, 4), F.Incoming}));
    const MedVar Selected = value(22, 4);
    Merge.Ops.push_back(operation(
        NdOp::SELECT, Selected, {F.Repeat, MedVar::makeConst(0, 4), F.Merged}));
    Merge.Ops.push_back(ret(Selected));

    EXPECT_TRUE(foldUnobservedPhiArms(F.Func));
    ASSERT_GE(Entry.Ops.size(), 2u);
    EXPECT_EQ(Entry.Ops.front().Output, Flag);
    EXPECT_EQ(Entry.Ops[1].Output == F.Incoming, ReadsArgument);
    EXPECT_TRUE(Merge.Phis.front().Args.front().second.isConst());
  }
}

TEST(MedDominatedSelects, OnlyTheOriginalTailCanUseAnUnreadArgumentProof) {
  enum class Variant {
    Original,
    DifferentSite,
    DifferentTarget,
    DifferentSequence,
    DifferentAddress,
    OtherRegister,
    ExplicitRead,
    Indirect,
    Ordinary
  };
  for (const auto V :
       {Variant::Original, Variant::DifferentSite, Variant::DifferentTarget,
        Variant::DifferentSequence, Variant::DifferentAddress,
        Variant::OtherRegister, Variant::ExplicitRead, Variant::Indirect,
        Variant::Ordinary}) {
    SCOPED_TRACE(static_cast<int>(V));
    ThumbArgumentMerge F(4, /*Backedge=*/false);
    MedBlock &Merge = F.Func.Blocks[1];
    const MedVar Zero = MedVar::makeConst(0, 4);
    Merge.Ops.push_back(
        operation(NdOp::SELECT, value(11, 4), {F.Repeat, Zero, F.Merged}));
    MedOp Call = operation(NdOp::CALL, {}, {MedVar::makeConst(0x3000, 4)});
    Call.IsTailCall = V != Variant::Ordinary;
    Call.Addr = 0x1014;
    Call.OriginSeq = 2;
    Call.CallSiteId = 1;
    F.Func.CallUnreadRegisters[Call.CallSiteId] = {
        0x3000, Call.Addr, Call.OriginSeq,
        uint32_t{1} << (V == Variant::OtherRegister ? 2 : 3)};
    if (V == Variant::DifferentSite)
      ++Call.CallSiteId;
    if (V == Variant::DifferentTarget)
      Call.Inputs[0].ConstVal += 4;
    if (V == Variant::DifferentSequence)
      ++Call.OriginSeq;
    if (V == Variant::DifferentAddress)
      Call.Addr += 2;
    if (V == Variant::ExplicitRead)
      Call.addInput(F.Merged);
    if (V == Variant::Indirect)
      Call.Opcode = NdOp::INDIR_CALL;
    Merge.Ops.push_back(Call);
    Merge.Ops.push_back(ret(Zero));
    EXPECT_EQ(foldUnobservedPhiArms(F.Func), V == Variant::Original);
    EXPECT_EQ(Merge.Phis.front().Args.front().second.isConst(),
              V == Variant::Original);
  }
}

TEST(MedDominatedSelects, ANewIterationDefinesTheOperandBeforeItsNextUse) {
  // Both the PHI and its temporary are in a large loop. Only the taken
  // load supplies the value consumed by the predicated addition. The old
  // value dies before the long path around the loop unless a second PHI
  // explicitly carries that temporary into the next iteration.
  for (bool Carry : {false, true}) {
    SCOPED_TRACE(Carry);
    ThumbArgumentMerge F(4, /*Backedge=*/false);
    const int Last = 3 + limits::ir::kUnobservedArmWalkBlocks;
    F.Func.Blocks.resize(Last + 1);
    auto &Merge = F.Func.Blocks[1];
    auto &Other = F.Func.Blocks[2];
    Other.Preds.push_back(Last);
    const auto Zero = MedVar::makeConst(0, 4);
    const auto Sum = value(12, 4);
    const auto Kept = value(13, 4);
    const auto Out = value(14, 4);
    const auto Address = MedVar::makeConst(0x3000, 4);
    Merge.Ops.push_back(
        operation(NdOp::INT_ADD, Sum, {F.Merged, MedVar::makeConst(1, 4)}));
    Merge.Ops.push_back(operation(NdOp::SELECT, Out, {F.Repeat, Zero, Sum}));
    Merge.Ops.push_back(operation(NdOp::STORE, {}, {Address, Out}));
    auto Clear = F.Merged;
    ++Clear.SSAVer;
    Merge.Ops.push_back(operation(NdOp::COPY, Clear, {Zero}));
    Merge.Succs = {3};
    if (Carry) {
      PhiNode Prev;
      Prev.Output = Kept;
      Prev.Args = {{0, Zero}, {Last, Sum}};
      Other.Phis.push_back(Prev);
      Other.Ops.push_back(operation(NdOp::STORE, {}, {Address, Kept}));
    }
    for (int I = 3; I <= Last; ++I) {
      auto &B = F.Func.Blocks[I];
      B.Id = I;
      B.StartAddr = 0x1000 + I * 16;
      B.Preds = {I == 3 ? 1 : I - 1};
      B.Succs = {I == Last ? 2 : I + 1};
    }
    foldUnobservedPhiArms(F.Func);
    EXPECT_EQ(Merge.Phis.front().Args.front().second == F.Incoming, Carry);
  }
}

TEST(MedDominatedSelects, LoopCarriedArgumentIsReadOnTheNextIteration) {
  for (bool UsePhiDirectly : {false, true}) {
    SCOPED_TRACE(UsePhiDirectly);
    ThumbArgumentMerge F(4, /*Backedge=*/true);
    MedBlock &Loop = F.Func.Blocks[1];
    const MedVar Saved = value(11, 4), Previous = value(12, 4);
    const MedVar Zero = MedVar::makeConst(0, 4);
    PhiNode Prev;
    Prev.Output = Previous;
    // On the backedge Merged becomes zero. A PHI taking Merged from
    // that same edge must still see its value on the previous iteration.
    Prev.Args = {{0, Zero}, {1, UsePhiDirectly ? F.Merged : Saved}};
    Loop.Phis.push_back(Prev);
    Loop.Ops.push_back(
        operation(NdOp::STORE, {}, {MedVar::makeConst(0x2004, 4), Previous}));
    Loop.Ops.push_back(
        operation(NdOp::SELECT, Saved, {F.Repeat, F.Merged, Zero}));
    MedVar Cleared = F.Merged;
    ++Cleared.SSAVer;
    Loop.Ops.push_back(operation(NdOp::COPY, Cleared, {Zero}));
    Loop.Ops.push_back(branch(Loop.StartAddr, F.Repeat));
    EXPECT_FALSE(foldUnobservedPhiArms(F.Func));
    EXPECT_EQ(Loop.Phis.front().Args.front().second, F.Incoming);
  }
}

TEST(MedDominatedSelects, NarrowWritePreservesSignExtendedArgumentAtCall) {
  for (bool ExplicitArgs : {false, true}) {
    SCOPED_TRACE(ExplicitArgs);
    ThumbArgumentMerge F(1, /*Backedge=*/false);
    MedBlock &Merge = F.Func.Blocks[1];
    const MedVar Selected = value(11, 1), Zero = MedVar::makeConst(0, 1);
    Merge.Ops.push_back(
        operation(NdOp::SELECT, Selected, {F.Repeat, F.Merged, Zero}));
    MedVar Full = F.Merged, Low = F.Merged;
    Full.SSAVer = 2;
    Full.Size = 4;
    Low.SSAVer = 3;
    Merge.Ops.push_back(operation(NdOp::INT_SEXT, Full, {Selected}));
    Merge.Ops.push_back(operation(NdOp::COPY, Low, {Zero}));
    MedOp Call = operation(NdOp::CALL, {}, {MedVar::makeConst(0x3000, 4)});
    if (ExplicitArgs) {
      Call.CalleeRegisterArgs = 4;
      for (unsigned I = 0; I < 3; ++I)
        Call.addInput(MedVar::makeConst(0, 4));
      MedVar WholeRegister = Low;
      WholeRegister.Size = 4;
      Call.addInput(WholeRegister);
    }
    Merge.Ops.push_back(Call);
    Merge.Ops.push_back(ret(MedVar::makeConst(0, 4)));
    EXPECT_FALSE(foldUnobservedPhiArms(F.Func));
    EXPECT_EQ(Merge.Phis.front().Args.front().second, F.Incoming);
  }
}
} // namespace
