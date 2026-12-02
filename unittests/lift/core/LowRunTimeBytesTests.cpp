//===- LowRunTimeBytesTests.cpp - Values no compiler knows ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Which register bytes hold a value no compiler knew when it compiled the
/// code (LowRunTimeBytes), and where some way into a call leaves one in AL
/// that no test on the way pins (LowByteConstantsAtCalls).

#include "gtest/gtest.h"

#include "neverd/ir/low/BlockRegisterConstant.h"

#include <initializer_list>
#include <vector>

namespace {
using namespace neverd;

constexpr uint64_t RAX = 0x0, RCX = 0x8, RDX = 0x10, RBX = 0x18, RDI = 0x38;
constexpr uint64_t CF = 0xC8, ZF = 0xCB, SF = 0xCC;
constexpr uint64_t T0 = 0x10000, T1 = 0x10008, T2 = 0x10010;

NdVar reg(uint64_t Offset, uint16_t Size = 8) {
  return NdVar::reg(Offset, Size);
}
NdVar tmp(uint64_t Offset, uint16_t Size = 8) {
  return NdVar::tmp(Offset, Size);
}
NdVar cst(uint64_t Value, uint16_t Size = 8) { return NdVar::cst(Value, Size); }

LowOp op(NdOp Opcode, NdVar Output, std::initializer_list<NdVar> Inputs) {
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  for (const NdVar &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

LowOp load(NdVar Output) { return op(NdOp::LOAD, Output, {reg(RDI)}); }

TEST(LowRunTimeBytes, AComputationKeepsALoadsLowByteUnknownOrReducesIt) {
  LowRunTimeBytes Bytes;
  LowRunTimeBytes::Tag Next = 1;
  Bytes.step(load(reg(RCX)), RAX, Next++);
  const LowRunTimeBytes::Tag Loaded = Bytes.tagOf(reg(RCX));
  ASSERT_NE(Loaded, 0u);
  // What RDX holds after each op: the loaded value itself (a copy), a value
  // computed from it, or nothing no compiler knew.
  enum class Holds { Copy, Computed, Nothing };
  struct Step {
    LowOp Op;
    Holds Expected;
  };
  const Step Steps[] = {
      {op(NdOp::COPY, reg(RDX), {reg(RCX)}), Holds::Copy},
      {op(NdOp::INT_ZEXT, reg(RDX), {reg(RCX, 4)}), Holds::Copy},
      {op(NdOp::INT_SEXT, reg(RDX), {reg(RCX, 4)}), Holds::Copy},
      {op(NdOp::SUBBYTES, reg(RDX, 1), {reg(RCX), cst(0, 4)}), Holds::Copy},
      {op(NdOp::SUBBYTES, reg(RDX, 1), {reg(RCX), cst(1, 4)}), Holds::Nothing},
      {op(NdOp::INT_ADD, reg(RDX), {reg(RCX), cst(1)}), Holds::Computed},
      {op(NdOp::INT_ADD, reg(RDX), {reg(RCX), reg(RCX)}), Holds::Computed},
      {op(NdOp::INT_ADD, reg(RDX), {reg(RBX), reg(RCX)}), Holds::Computed},
      {op(NdOp::INT_SUB, reg(RDX), {reg(RCX), reg(RCX)}), Holds::Nothing},
      {op(NdOp::INT_XOR, reg(RDX), {reg(RCX), reg(RCX)}), Holds::Nothing},
      {op(NdOp::INT_SUB, reg(RDX), {reg(RBX), reg(RCX)}), Holds::Computed},
      {op(NdOp::INT_NEG2, reg(RDX), {reg(RCX)}), Holds::Computed},
      {op(NdOp::INT_NOT, reg(RDX), {reg(RCX)}), Holds::Computed},
      {op(NdOp::INT_AND, reg(RDX), {reg(RCX), cst(0x10)}), Holds::Computed},
      {op(NdOp::INT_AND, reg(RDX), {reg(RCX), cst(0xFF00)}), Holds::Nothing},
      {op(NdOp::INT_OR, reg(RDX), {reg(RCX), cst(0x100)}), Holds::Computed},
      {op(NdOp::INT_OR, reg(RDX), {reg(RCX), cst(0xFF)}), Holds::Nothing},
      {op(NdOp::INT_MULT, reg(RDX), {reg(RCX), cst(3)}), Holds::Computed},
      {op(NdOp::INT_MULT, reg(RDX), {reg(RCX), cst(0x100)}), Holds::Nothing},
      {op(NdOp::INT_LEFT, reg(RDX), {reg(RCX), cst(4)}), Holds::Computed},
      {op(NdOp::INT_LEFT, reg(RDX), {reg(RCX), cst(8)}), Holds::Nothing},
      {op(NdOp::INT_LEFT, reg(RDX), {cst(1), reg(RCX)}), Holds::Nothing},
      // Two run-time operands may come from different ways.
      {op(NdOp::INT_AND, reg(RDX), {reg(RCX), reg(RCX, 4)}), Holds::Nothing},
      {op(NdOp::SELECT, reg(RDX), {reg(ZF, 1), reg(RCX), reg(RCX)}),
       Holds::Nothing},
      {op(NdOp::INT_RIGHT, reg(RDX), {reg(RCX), cst(1)}), Holds::Nothing},
      {op(NdOp::INT_ASHR, reg(RDX), {reg(RCX), cst(1)}), Holds::Nothing},
      {op(NdOp::COPY, reg(RDX), {cst(5)}), Holds::Nothing},
      {op(NdOp::COPY, reg(RDX), {reg(RBX)}), Holds::Nothing},
  };
  for (const Step &S : Steps) {
    Bytes.step(S.Op, RAX, Next++);
    const LowRunTimeBytes::Tag Held = Bytes.tagOf(reg(RDX));
    switch (S.Expected) {
    case Holds::Copy:
      EXPECT_EQ(Held, Loaded) << int(S.Op.Opcode);
      break;
    case Holds::Computed:
      EXPECT_NE(Held, 0u) << int(S.Op.Opcode);
      EXPECT_NE(Held, Loaded) << int(S.Op.Opcode);
      break;
    case Holds::Nothing:
      EXPECT_EQ(Held, 0u) << int(S.Op.Opcode);
      break;
    }
  }
  // A temporary carries the value as a register does.
  Bytes.step(op(NdOp::COPY, tmp(T0), {reg(RCX)}), RAX, Next++);
  EXPECT_EQ(Bytes.tagOf(tmp(T0)), Loaded);
  // A call returns a value of its own; a write of AH leaves AL's, and one
  // that starts in RAX and runs into RCX leaves RCX none.
  Bytes.step(op(NdOp::CALL, reg(RAX), {cst(0x2000)}), RAX, Next++);
  const LowRunTimeBytes::Tag Returned = Bytes.tagOf(reg(RAX));
  EXPECT_NE(Returned, 0u);
  Bytes.step(op(NdOp::COPY, reg(RAX + 1, 1), {cst(0, 1)}), RAX, Next++);
  EXPECT_EQ(Bytes.tagOf(reg(RAX, 1)), Returned);
  Bytes.step(op(NdOp::COPY, reg(RAX, 16), {cst(0, 16)}), RAX, Next++);
  EXPECT_EQ(Bytes.tagOf(reg(RCX)), 0u);
  // A call that names no output still returns in the return register.
  Bytes.step(op(NdOp::CALL, NdVar(), {cst(0x2000)}), RAX, Next++);
  EXPECT_NE(Bytes.tagOf(reg(RAX)), 0u);
}

/// A function of blocks numbered by their index, each 0x10 bytes long.
struct Graph {
  std::vector<LowBlock> Blocks;
  explicit Graph(size_t Count) : Blocks(Count) {
    for (size_t I = 0; I < Count; ++I) {
      Blocks[I].Id = static_cast<int>(I);
      Blocks[I].StartAddr = 0x1000 + 0x10 * I;
      Blocks[I].EndAddr = Blocks[I].StartAddr + 0x10;
    }
  }
  void edge(int From, int To) {
    Blocks[From].Succs.push_back(To);
    Blocks[To].Preds.push_back(From);
  }
  /// Ends block \p From with a branch on \p Condition to \p Taken, falling
  /// through to \p Fall.
  void branch(int From, NdVar Condition, int Taken, int Fall) {
    Blocks[From].Ops.push_back(
        op(NdOp::COND_BR, NdVar(), {cst(Blocks[Taken].StartAddr), Condition}));
    edge(From, Taken);
    edge(From, Fall);
  }
  void call(int Block) {
    Blocks[Block].Ops.push_back(op(NdOp::CALL, reg(RAX), {cst(0x2000)}));
  }
  /// Whether the call that ends \p Block passes a run-time AL.
  bool runTime(int Block, bool AcrossBlocks = true) const {
    LowByteConstantsAtCalls Counts(Blocks, RAX, AcrossBlocks);
    return Counts.holdsRunTimeValue(Blocks[Block],
                                    Blocks[Block].Ops.size() - 1);
  }
};

/// `test reg, reg` of \p Register's low \p Size bytes, leaving the zero
/// flag in it and the branch condition (the flag itself) in T1.
void zeroTest(std::vector<LowOp> &Ops, uint64_t Register, uint16_t Size = 4) {
  Ops.push_back(op(NdOp::INT_AND, tmp(T0, Size),
                   {reg(Register, Size), reg(Register, Size)}));
  Ops.push_back(op(NdOp::INT_EQUAL, reg(ZF, 1), {tmp(T0, Size), cst(0, Size)}));
  Ops.push_back(op(NdOp::COPY, tmp(T1, 1), {reg(ZF, 1)}));
}

/// A branch on the sign of RDI's entry value, which pins nothing.
void signBranch(Graph &G, int From, int Taken, int Fall) {
  auto &Ops = G.Blocks[From].Ops;
  Ops.push_back(op(NdOp::INT_SLESS, reg(SF, 1), {reg(RDI), cst(0)}));
  Ops.push_back(op(NdOp::COPY, tmp(T1, 1), {reg(SF, 1)}));
  G.branch(From, tmp(T1, 1), Taken, Fall);
}

TEST(LowByteConstantsAtCalls, SomeWayWithAValueNoCompilerKnewPassesNoCount) {
  // 0 branches to 1 or 2, which join at 3's call.
  for (const bool Loads : {true, false}) {
    Graph G(4);
    signBranch(G, 0, 1, 2);
    G.Blocks[1].Ops.push_back(Loads ? load(reg(RAX))
                                    : op(NdOp::COPY, reg(RAX, 4), {cst(1, 4)}));
    G.Blocks[2].Ops.push_back(op(NdOp::COPY, reg(RAX, 4), {cst(0, 4)}));
    G.edge(1, 3);
    G.edge(2, 3);
    G.call(3);
    EXPECT_EQ(G.runTime(3), Loads);
    // The function's entry brings nothing no compiler knew.
    EXPECT_FALSE(G.runTime(0)) << "entry";
  }
}

TEST(LowByteConstantsAtCalls, ATestForEqualityPinsTheValueAndItsCopies) {
  // 0 loads RAX (and copies it to RBX where Copied), tests the register and
  // branches on zero to 1, falling through to 2; each calls.
  for (const bool Copied : {false, true}) {
    Graph G(3);
    auto &Ops = G.Blocks[0].Ops;
    Ops.push_back(load(reg(RAX)));
    if (Copied)
      Ops.push_back(op(NdOp::COPY, reg(RBX), {reg(RAX)}));
    zeroTest(Ops, Copied ? RBX : RAX);
    G.branch(0, tmp(T1, 1), 1, 2);
    G.call(1);
    G.call(2);
    EXPECT_FALSE(G.runTime(1)) << Copied;
    EXPECT_TRUE(G.runTime(2)) << Copied;
  }
}

TEST(LowByteConstantsAtCalls,
     APinnedWayLeavesOtherWaysAndCopiesEndWhereWaysMeet) {
  // The pinned edge 0 -> 2 and the way 0 -> 1 -> 2 meet at 2's call: a
  // compiler that knows AL on one way must still load the count for the
  // other.
  {
    Graph G(3);
    auto &Ops = G.Blocks[0].Ops;
    Ops.push_back(load(reg(RAX)));
    zeroTest(Ops, RAX);
    G.branch(0, tmp(T1, 1), 2, 1);
    G.edge(1, 2);
    G.call(2);
    EXPECT_TRUE(G.runTime(2));
  }
  // 1 and 2 load RAX and meet at 3, which tests a copy of it in RBX and
  // branches on zero to 4's call: where each way copied RAX before they met,
  // no compiler knows RBX holds what RAX does, and the test pins RBX alone.
  for (const bool CopiedAfter : {false, true}) {
    Graph G(6);
    signBranch(G, 0, 1, 2);
    for (int I : {1, 2}) {
      G.Blocks[I].Ops.push_back(load(reg(RAX)));
      if (!CopiedAfter)
        G.Blocks[I].Ops.push_back(op(NdOp::COPY, reg(RBX), {reg(RAX)}));
      G.edge(I, 3);
    }
    if (CopiedAfter)
      G.Blocks[3].Ops.push_back(op(NdOp::COPY, reg(RBX), {reg(RAX)}));
    zeroTest(G.Blocks[3].Ops, RBX);
    G.branch(3, tmp(T1, 1), 4, 5);
    G.call(4);
    EXPECT_EQ(G.runTime(4), !CopiedAfter);
  }
}

TEST(LowByteConstantsAtCalls, OnlyTestsThatCanPinAValueForgetIt) {
  // 0 loads RAX and branches on a test of it to 1, falling through to 2.
  struct Case {
    const char *Name;
    std::vector<LowOp> Test;
    bool TakenKnown, FallKnown;
  };
  const Case Cases[] = {
      // `cmp eax, 1; jb`: below one is zero.
      {"below one",
       {op(NdOp::INT_LESS, reg(CF, 1), {reg(RAX, 4), cst(1, 4)}),
        op(NdOp::COPY, tmp(T1, 1), {reg(CF, 1)})},
       false,
       true},
      // `cmp eax, 1; jae`.
      {"not below one",
       {op(NdOp::INT_LESS, reg(CF, 1), {reg(RAX, 4), cst(1, 4)}),
        op(NdOp::BOOL_NOT, tmp(T1, 1), {reg(CF, 1)})},
       true,
       false},
      // `cmp eax, 5; jb`: an order pins nothing.
      {"below five",
       {op(NdOp::INT_LESS, reg(CF, 1), {reg(RAX, 4), cst(5, 4)}),
        op(NdOp::COPY, tmp(T1, 1), {reg(CF, 1)})},
       true,
       true},
      // `test eax, eax; js`.
      {"sign",
       {op(NdOp::INT_SLESS, reg(SF, 1), {reg(RAX, 4), cst(0, 4)}),
        op(NdOp::COPY, tmp(T1, 1), {reg(SF, 1)})},
       true,
       true},
      // `cmp eax, 1; jbe`: a range pins nothing, though it holds the equal.
      {"below or equal",
       {op(NdOp::INT_SUB, tmp(T0, 4), {reg(RAX, 4), cst(1, 4)}),
        op(NdOp::INT_EQUAL, reg(ZF, 1), {tmp(T0, 4), cst(0, 4)}),
        op(NdOp::INT_LESS, reg(CF, 1), {reg(RAX, 4), cst(1, 4)}),
        op(NdOp::BOOL_OR, tmp(T1, 1), {reg(CF, 1), reg(ZF, 1)})},
       true,
       true},
      // `cmp eax, [mem]; je`: equal to a value no compiler knew.
      {"equal to a load",
       {load(tmp(T2, 4)),
        op(NdOp::INT_SUB, tmp(T0, 4), {reg(RAX, 4), tmp(T2, 4)}),
        op(NdOp::INT_EQUAL, reg(ZF, 1), {tmp(T0, 4), cst(0, 4)}),
        op(NdOp::COPY, tmp(T1, 1), {reg(ZF, 1)})},
       true,
       true},
      // `cmp eax, ecx; je`, where ECX may be a constant.
      {"equal to a register",
       {op(NdOp::INT_SUB, tmp(T0, 4), {reg(RAX, 4), reg(RCX, 4)}),
        op(NdOp::INT_EQUAL, reg(ZF, 1), {tmp(T0, 4), cst(0, 4)}),
        op(NdOp::COPY, tmp(T1, 1), {reg(ZF, 1)})},
       false,
       true},
  };
  for (const Case &C : Cases) {
    Graph G(3);
    auto &Ops = G.Blocks[0].Ops;
    Ops.push_back(load(reg(RAX)));
    Ops.insert(Ops.end(), C.Test.begin(), C.Test.end());
    G.branch(0, tmp(T1, 1), 1, 2);
    G.call(1);
    G.call(2);
    EXPECT_EQ(G.runTime(1), C.TakenKnown) << C.Name;
    EXPECT_EQ(G.runTime(2), C.FallKnown) << C.Name;
  }
}

TEST(LowByteConstantsAtCalls, AJumpThroughATableAndAnEarlierTestPin) {
  {
    // jmp [table + rax * 8]: each target knows the index.
    Graph G(3);
    auto &Ops = G.Blocks[0].Ops;
    Ops.push_back(load(reg(RAX)));
    Ops.push_back(op(NdOp::INT_MULT, tmp(T0), {reg(RAX), cst(8)}));
    Ops.push_back(op(NdOp::INT_ADD, tmp(T0), {tmp(T0), cst(0x4000)}));
    Ops.push_back(op(NdOp::LOAD, tmp(T1), {tmp(T0)}));
    Ops.push_back(op(NdOp::INDIR_BR, NdVar(), {tmp(T1)}));
    G.edge(0, 1);
    G.edge(0, 2);
    G.call(1);
    G.call(2);
    EXPECT_FALSE(G.runTime(1));
    EXPECT_FALSE(G.runTime(2));
  }
  // 0 loads RCX, copies it into RAX and compares ECX with 5; 1 branches on
  // that zero flag.  The equal edge pins RAX where 1 keeps RCX, and every
  // register where 1 loads RCX afresh, which leaves no register to read the
  // tested value from; where another way enters 1 too, neither edge can be
  // read.
  enum class Shape { Kept, Reloaded, Joined };
  for (const Shape S : {Shape::Kept, Shape::Reloaded, Shape::Joined}) {
    Graph G(5);
    G.Blocks[0].Ops.push_back(load(reg(RCX)));
    G.Blocks[0].Ops.push_back(op(NdOp::COPY, reg(RAX), {reg(RCX)}));
    G.Blocks[0].Ops.push_back(
        op(NdOp::INT_EQUAL, reg(ZF, 1), {reg(RCX, 4), cst(5, 4)}));
    G.edge(0, 1);
    if (S == Shape::Joined)
      G.edge(4, 1);
    if (S == Shape::Reloaded)
      G.Blocks[1].Ops.push_back(load(reg(RCX)));
    G.Blocks[1].Ops.push_back(op(NdOp::COPY, tmp(T1, 1), {reg(ZF, 1)}));
    G.branch(1, tmp(T1, 1), 2, 3);
    G.call(2);
    G.call(3);
    EXPECT_FALSE(G.runTime(2)) << int(S);
    EXPECT_EQ(G.runTime(3), S != Shape::Joined) << int(S);
  }
}

TEST(LowByteConstantsAtCalls, OnlyTheCallsBlockAnswersWhereEntriesMayHide) {
  Graph G(2);
  G.Blocks[0].Ops.push_back(load(reg(RAX)));
  G.edge(0, 1);
  G.call(1);
  EXPECT_TRUE(G.runTime(1));
  EXPECT_FALSE(G.runTime(1, /*AcrossBlocks=*/false));
  G.Blocks[1].Ops.insert(G.Blocks[1].Ops.begin(), load(reg(RAX)));
  EXPECT_TRUE(G.runTime(1, /*AcrossBlocks=*/false));
}

} // namespace
