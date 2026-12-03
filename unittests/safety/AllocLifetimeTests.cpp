//===- AllocLifetimeTests.cpp - Heap lifetime defect detection -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "IndexedCallCopy.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/BinaryImageModel.h"
#include "neverd/safety/AllocLifetime.h"

#include "llvm/BinaryFormat/ELF.h"

using namespace neverd;
using namespace neverd::safety;

namespace {

constexpr uint64_t kSP = 0x1000;

MedVar temp(int Id, uint16_t Size = 8) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = Size;
  return V;
}

MedVar mkReg(uint64_t Off, int Ver, uint16_t Size = 8) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.Id = static_cast<int>(Off);
  V.RegOff = Off;
  V.SSAVer = Ver;
  V.Size = Size;
  return V;
}

LowOp lowOp(NdOp Opcode, NdVar Output, std::vector<NdVar> Inputs,
            va_t Address = 0) {
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  Op.Addr = Address;
  if (Address != 0)
    Op.Seq = 0;
  for (NdVar &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

TEST(IndexedCallCopy, RecoveredArgumentsMustMatchThePhysicalIntegerRegisters) {
  MedBlock B;
  MedCallInfo Call;
  Call.Args = {temp(1), temp(2), MedVar::makeConst(1, 8)};
  for (unsigned I = 0; I < Call.Args.size(); ++I) {
    MedOp O;
    O.Opcode = NdOp::COPY;
    O.Output = mkReg(mipsreg::r(4 + I), 1);
    O.addInput(Call.Args[I]);
    B.Ops.push_back(O);
  }
  Call.OpIdx = 3;
  const Arch Target = Arch::MIPS64N32;
  const auto Values =
      safety::detail::indexedCallArguments(B, Call.OpIdx, Target);
  ASSERT_TRUE(Values);
  EXPECT_TRUE(safety::detail::sameReadValue((*Values)[0], Call.Args[0]));
  EXPECT_TRUE(safety::detail::sameReadValue((*Values)[1], Call.Args[1]));
  EXPECT_FALSE(safety::detail::sameReadValue((*Values)[0], Call.Args[1]));
  EXPECT_EQ(safety::detail::unsignedConstant((*Values)[2]), 1u);
  MedOp Partial = B.Ops.front();
  Partial.Output = mkReg(mipsreg::A0 + 4, 2, 4);
  Partial.Inputs[0] = MedVar::makeConst(0, 4);
  B.Ops.push_back(Partial);
  ++Call.OpIdx;
  EXPECT_FALSE(safety::detail::indexedCallArguments(B, Call.OpIdx, Target));
}

TEST(IndexedCallCopy, DelaySlotMustPreserveTheNormalContinuation) {
  constexpr va_t Site = 0x1000, Target = 0x2000;
  LowBlock B;
  LowInstructionBoundary Unit;
  Unit.Address = Site;
  Unit.Size = 8;
  Unit.OpCount = 3;
  Unit.Control = LowInstructionControl::Call;
  Unit.DelaySlot = LowDelaySlot{4, 4, 1, 1};
  B.InstructionBoundaries.push_back(Unit);
  B.Ops = {lowOp(NdOp::COPY, NdVar::reg(mipsreg::RA, 8),
                 {NdVar::cst(Site + Unit.Size, 8)}, Site),
           lowOp(NdOp::COPY, NdVar::reg(mipsreg::A2, 8), {NdVar::cst(1, 8)},
                 Site + 4),
           lowOp(NdOp::CALL, {}, {NdVar::cst(Target, 8)}, Site)};
  EXPECT_TRUE(safety::detail::indexedCallHasLocalContinuation(B, Site, Target,
                                                              Arch::MIPS64N32));
  EXPECT_FALSE(safety::detail::indexedCallHasLocalContinuation(
      B, Site, Target + 4, Arch::MIPS64N32));
  B.Ops[1].Output = NdVar::reg(mipsreg::RA, 8);
  EXPECT_FALSE(safety::detail::indexedCallHasLocalContinuation(
      B, Site, Target, Arch::MIPS64N32));
  B.Ops[1].Output = NdVar::reg(mipsreg::RA + 4, 4);
  B.Ops[1].Inputs[0] = NdVar::cst(0, 4);
  EXPECT_FALSE(safety::detail::indexedCallHasLocalContinuation(
      B, Site, Target, Arch::MIPS64N32));
}

void layOutCopyBlocks(LowFunc &F) {
  va_t Address = F.Entry;
  for (int I = 0; I < static_cast<int>(F.Blocks.size()); ++I) {
    LowBlock &B = F.Blocks[I];
    B.Id = I;
    B.StartAddr = Address;
    for (int Succ : B.Succs)
      F.Blocks[Succ].Preds.push_back(I);
    for (size_t J = 0; J < B.Ops.size(); ++J) {
      LowOp &Op = B.Ops[J];
      LowInstructionBoundary Unit;
      Unit.Address = Address;
      Unit.Size = 4;
      Unit.FirstOp = J;
      Unit.OpCount = 1;
      if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
        Unit.Control = LowInstructionControl::Branch;
        Unit.ControlFlags = LowInstructionControlFlag::Branch;
        if (Op.Opcode == NdOp::COND_BR)
          Unit.ControlFlags |= LowInstructionControlFlag::Conditional;
        Unit.Immediate = Op.Inputs[0].Offset;
      } else if (Op.Opcode == NdOp::RETURN) {
        Unit.Control = LowInstructionControl::Return;
        Unit.ControlFlags = LowInstructionControlFlag::Return;
      }
      B.InstructionBoundaries.push_back(Unit);
      Op.Addr = Address;
      Address += 4;
      ++F.DecodedInstructionCount;
      ++F.LiftedInstructionCount;
    }
    B.EndAddr = Address;
  }
}

TEST(IndexedCallCopy, CopyGuardMustHoldForEveryPossibleAddress) {
  const NdVar Dst = NdVar::reg(mipsreg::A0, 8);
  const NdVar Src = NdVar::reg(mipsreg::A1, 8);
  const NdVar Link = NdVar::reg(mipsreg::RA, 8);
  const NdVar Masked = NdVar::tmp(0, 8);
  const NdVar Taken = NdVar::tmp(8, 1);
  const NdVar Byte = NdVar::tmp(16, 1);

  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(3);
  // if ((dst & mask) < 4) *dst = *src;
  F.Blocks[0].Ops = {lowOp(NdOp::INT_AND, Masked, {Dst, NdVar::cst(3, 8)}),
                     lowOp(NdOp::INT_LESS, Taken, {Masked, NdVar::cst(4, 8)}),
                     lowOp(NdOp::COND_BR, {}, {NdVar::cst(0x1010, 8), Taken})};
  F.Blocks[0].Succs = {1, 2};
  F.Blocks[1].Ops = {lowOp(NdOp::RETURN, {}, {Link})};
  F.Blocks[2].Ops = {lowOp(NdOp::LOAD, Byte, {Src}),
                     lowOp(NdOp::STORE, {}, {Dst, Byte}),
                     lowOp(NdOp::RETURN, {}, {Link})};

  layOutCopyBlocks(F);
  // A second lifted copy of the same native load adds no physical origin.
  LowBlock Clone = F.Blocks.back();
  Clone.Id = 3;
  Clone.Preds.clear();
  F.Blocks.push_back(std::move(Clone));

  const llvm::DenseMap<va_t, const LowFunc *> Bodies;
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(static_cast<int>(A));
    auto &Mask = F.Blocks[0].Ops.front().Inputs[1];
    Mask = NdVar::cst(3, 8);
    safety::detail::IndexedCallLoadCounts Counts;
    const auto Context = safety::detail::proveIndexedCallCopy(
        Bodies, F, A, {-4, -1}, {}, Counts);
    ASSERT_TRUE(Context);
    EXPECT_EQ(Context->Cases, 16u);
    ASSERT_EQ(Context->Bodies.size(), 1u);
    const auto &Body = Context->Bodies.front();
    EXPECT_EQ(Body.Function, F.Entry);
    EXPECT_EQ(Body.StackOnlyLoads, 0u);
    EXPECT_EQ(Body.UnreachedLoads, 0u);
    ASSERT_EQ(Body.SourceReads.size(), 1u);
    EXPECT_EQ(Body.SourceReads.front().Address, 0x1010u);
    EXPECT_EQ(Body.SourceReads.front().SourceCases, Context->Cases);
    EXPECT_FALSE(Body.SourceReads.front().AlsoStack);
    // Transport still holds if the load has no publishable native identity.
    LowFunc Unattributed = F;
    Unattributed.Blocks[2].Ops.front().Seq = -1;
    const auto Missing = safety::detail::proveIndexedCallCopy(
        Bodies, Unattributed, A, {-4, -1}, {}, Counts);
    ASSERT_TRUE(Missing);
    EXPECT_EQ(Missing->Cases, 0u);
    EXPECT_TRUE(Missing->Bodies.empty());
    LowFunc WrongPC = F;
    WrongPC.Blocks[2].Ops.front().Addr = F.Entry;
    const auto Mismatch = safety::detail::proveIndexedCallCopy(
        Bodies, WrongPC, A, {-4, -1}, {}, Counts);
    ASSERT_TRUE(Mismatch);
    EXPECT_TRUE(Mismatch->Bodies.empty());
    // The specialization fixes two alignment bits. Bit 2 is still symbolic.
    Mask = NdVar::cst(7, 8);
    EXPECT_FALSE(safety::detail::proveIndexedCallCopy(Bodies, F, A, {-4, -1},
                                                      {}, Counts));
  }
}

TEST(IndexedCallCopy, BothOriginalLanesMustReachTheirOwnOutputByte) {
  const NdVar Dst = NdVar::reg(mipsreg::A0, 8);
  const NdVar Src = NdVar::reg(mipsreg::A1, 8);
  const NdVar Word = NdVar::tmp(0, 2), First = NdVar::tmp(8, 1);
  const NdVar Second = NdVar::tmp(16, 1), Next = NdVar::tmp(24, 8);
  const llvm::DenseMap<va_t, const LowFunc *> Bodies;
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(static_cast<int>(A));
    const unsigned FirstLane = archLittleEndian(A) ? 0 : 1;
    LowFunc F;
    F.Entry = 0x1000;
    F.Blocks.resize(1);
    auto &Ops = F.Blocks.front().Ops;
    Ops = {lowOp(NdOp::LOAD, Word, {Src}),
           lowOp(NdOp::SUBBYTES, First, {Word, NdVar::cst(FirstLane, 1)}),
           lowOp(NdOp::SUBBYTES, Second, {Word, NdVar::cst(1 - FirstLane, 1)}),
           lowOp(NdOp::INT_ADD, Next, {Dst, NdVar::cst(1, 8)}),
           lowOp(NdOp::STORE, {}, {Dst, First}),
           lowOp(NdOp::STORE, {}, {Next, Second}),
           lowOp(NdOp::RETURN, {}, {NdVar::reg(mipsreg::RA, 8)})};
    layOutCopyBlocks(F);
    Ops.front().Seq = 0;
    safety::detail::IndexedCallLoadCounts Counts;
    auto prove = [&] {
      return safety::detail::proveIndexedCallCopy(Bodies, F, A, {-3, -2}, {},
                                                  Counts, 2);
    };
    const auto Context = prove();
    ASSERT_TRUE(Context);
    EXPECT_EQ(Context->Cases, 8u);
    ASSERT_EQ(Context->Bodies.size(), 1u);
    ASSERT_EQ(Context->Bodies.front().SourceReads.size(), 1u);
    EXPECT_EQ(Context->Bodies.front().SourceReads.front().SourceCases, 8u);
    EXPECT_FALSE(safety::detail::proveIndexedCallCopy(Bodies, F, A, {-3, -1},
                                                      {}, Counts, 2));
    std::swap(Ops[4].Inputs[1], Ops[5].Inputs[1]);
    EXPECT_FALSE(prove());
    Ops[4].Inputs[1] = First;
    EXPECT_FALSE(prove());
  }
}

TEST(IndexedCallCopy, PPCLinkageReloadNeedsAFrameAndTheActualIncomingLink) {
  const Arch A = Arch::PPC32;
  const auto &TRI = getTargetRegInfo(A);
  const auto Args = TRI.integerParamRegs(BinaryFormat::ELF);
  const NdVar Stack = NdVar::reg(TRI.StackPointer, 4);
  const NdVar Link = NdVar::reg(TRI.LinkRegister, 4);
  const NdVar Slot = NdVar::tmp(0, 4), Byte = NdVar::tmp(8, 1);
  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(1);
  auto &Ops = F.Blocks.front().Ops;
  Ops = {lowOp(NdOp::INT_ADD, Slot, {Stack, NdVar::cst(4, 4)}),
         lowOp(NdOp::STORE, {}, {Slot, Link}),
         lowOp(NdOp::LOAD, Byte, {NdVar::reg(Args[1], 4)}),
         lowOp(NdOp::STORE, {}, {NdVar::reg(Args[0], 4), Byte}),
         lowOp(NdOp::LOAD, Link, {Slot}),
         lowOp(NdOp::RETURN, {}, {Link})};
  layOutCopyBlocks(F);
  const llvm::DenseMap<va_t, const LowFunc *> Bodies;
  safety::detail::IndexedCallLoadCounts Counts;
  auto prove = [&](bool Frame) {
    return safety::detail::proveIndexedCallCopy(Bodies, F, A, {-1, -1}, {},
                                                Counts, 1, Frame);
  };
  EXPECT_TRUE(prove(true));
  EXPECT_FALSE(prove(false));
  Ops[1].Inputs[1] = NdVar::reg(Args[0], 4);
  EXPECT_FALSE(prove(true));
}

TEST(IndexedCallCopy, TailTransferRequiresTheIncomingLinkAndStack) {
  constexpr va_t Entry = 0x1000, CallVA = Entry + 4, Target = 0x2000;
  for (Arch A : {Arch::RISCV32D, Arch::RISCV64D}) {
    SCOPED_TRACE(static_cast<int>(A));
    const auto &TRI = getTargetRegInfo(A);
    LowFunc F;
    F.Entry = Entry;
    F.Blocks.resize(1);
    LowBlock &B = F.Blocks.front();
    B.StartAddr = Entry;
    const NdVar Ret = NdVar::reg(TRI.IntReturnReg, TRI.FullRegWidth);
    B.Ops = {lowOp(NdOp::COPY, Ret, {NdVar::cst(3, Ret.Size)}, Entry),
             lowOp(NdOp::CALL, Ret, {NdVar::cst(Target, Ret.Size)}, CallVA),
             lowOp(NdOp::RETURN, {}, {Ret}, CallVA)};
    LowInstructionBoundary U;
    U.Address = Entry;
    U.Size = 4;
    U.OpCount = 1;
    B.InstructionBoundaries.push_back(U);
    U.Address = CallVA;
    U.FirstOp = 1;
    U.OpCount = 2;
    U.Control = LowInstructionControl::TailCall;
    B.InstructionBoundaries.push_back(U);
    auto tail = [&] {
      return safety::detail::indexedCallHasTailReturn(F, B, CallVA, Target, A);
    };
    EXPECT_TRUE(tail());
    for (uint64_t R : {TRI.LinkRegister, TRI.StackPointer}) {
      B.Ops[0].Output = NdVar::reg(R + 1, 1);
      EXPECT_FALSE(tail());
    }
    B.Ops[0].Output = Ret;
    B.Ops.back().Inputs[0] = NdVar::reg(TRI.StackPointer, Ret.Size);
    EXPECT_FALSE(tail());
  }
}

TEST(IndexedCallCopy, OneLoadCanReadBothThePrivateFrameAndTheSource) {
  const NdVar SP = NdVar::reg(mipsreg::SP, 8);
  const NdVar Addr = NdVar::tmp(0, 8), Again = NdVar::tmp(8, 1);
  const NdVar Byte = NdVar::tmp(16, 1), Frame = NdVar::cst(16, 8);
  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(4);
  F.Blocks[0].Ops = {lowOp(NdOp::INT_SUB, SP, {SP, Frame}),
                     lowOp(NdOp::STORE, {}, {SP, NdVar::cst(0x5a, 1)}),
                     lowOp(NdOp::COPY, Addr, {SP}),
                     lowOp(NdOp::COPY, Again, {NdVar::cst(1, 1)})};
  F.Blocks[0].Succs = {1};
  F.Blocks[1].Ops = {lowOp(NdOp::LOAD, Byte, {Addr}),
                     lowOp(NdOp::COND_BR, {}, {NdVar::cst(0x1024, 8), Again})};
  F.Blocks[1].Succs = {2, 3};
  F.Blocks[2].Ops = {lowOp(NdOp::STORE, {}, {NdVar::reg(mipsreg::A0, 8), Byte}),
                     lowOp(NdOp::INT_ADD, SP, {SP, Frame}),
                     lowOp(NdOp::RETURN, {}, {NdVar::reg(mipsreg::RA, 8)})};
  F.Blocks[3].Ops = {lowOp(NdOp::COPY, Addr, {NdVar::reg(mipsreg::A1, 8)}),
                     lowOp(NdOp::COPY, Again, {NdVar::cst(0, 1)}),
                     lowOp(NdOp::BRANCH, {}, {NdVar::cst(0x1010, 8)})};
  F.Blocks[3].Succs = {1};
  layOutCopyBlocks(F);

  const llvm::DenseMap<va_t, const LowFunc *> Bodies;
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(static_cast<int>(A));
    safety::detail::IndexedCallLoadCounts Counts;
    const auto Context = safety::detail::proveIndexedCallCopy(
        Bodies, F, A, {-4, -1}, {}, Counts);
    ASSERT_TRUE(Context);
    ASSERT_EQ(Context->Bodies.size(), 1u);
    const auto &Body = Context->Bodies.front();
    EXPECT_EQ(Body.UnreachedLoads, 0u);
    EXPECT_EQ(Body.StackOnlyLoads, 0u);
    ASSERT_EQ(Body.SourceReads.size(), 1u);
    const auto &Read = Body.SourceReads.front();
    EXPECT_EQ(Read.Address, 0x1010u);
    EXPECT_EQ(Read.SourceCases, 16u);
    EXPECT_TRUE(Read.AlsoStack);
    IndexedCallSite Site{0x2000, 0x2004, F.Entry, true, true, *Context};
    EXPECT_FALSE(Site.sourceReachesOutput(Read));
  }
}

LowFunc solverHeavyReturnedPath(va_t EntryVA) {
  constexpr uint64_t kInputA = 16;
  constexpr uint64_t kInputB = 24;
  constexpr uint64_t kAValue = 201;
  constexpr uint64_t kA = 202;
  constexpr uint64_t kBValue = 203;
  constexpr uint64_t kB = 204;
  constexpr uint64_t kNotB = 205;
  constexpr uint64_t kClause1 = 206;
  constexpr uint64_t kClause2 = 207;
  constexpr uint64_t kFlag = 208;

  LowFunc F;
  F.Entry = EntryVA;
  F.DecodedInstructionCount = 1;
  F.LiftedInstructionCount = 1;
  F.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    F.Blocks[I].Id = I;

  LowBlock &Entry = F.Blocks[0];
  Entry.StartAddr = EntryVA;
  Entry.EndAddr = EntryVA + 0x10;
  Entry.Succs = {1, 2};
  Entry.Ops.push_back(lowOp(NdOp::INT_AND, NdVar::reg(kAValue, 8),
                            {NdVar::reg(kInputA, 8), NdVar::cst(1, 8)}));
  Entry.Ops.push_back(lowOp(NdOp::INT_NOTEQUAL, NdVar::reg(kA, 1),
                            {NdVar::reg(kAValue, 8), NdVar::cst(0, 8)}));
  Entry.Ops.push_back(lowOp(NdOp::INT_AND, NdVar::reg(kBValue, 8),
                            {NdVar::reg(kInputB, 8), NdVar::cst(1, 8)}));
  Entry.Ops.push_back(lowOp(NdOp::INT_NOTEQUAL, NdVar::reg(kB, 1),
                            {NdVar::reg(kBValue, 8), NdVar::cst(0, 8)}));
  Entry.Ops.push_back(
      lowOp(NdOp::INT_NOT, NdVar::reg(kNotB, 1), {NdVar::reg(kB, 1)}));
  Entry.Ops.push_back(lowOp(NdOp::INT_OR, NdVar::reg(kClause1, 1),
                            {NdVar::reg(kA, 1), NdVar::reg(kB, 1)}));
  Entry.Ops.push_back(lowOp(NdOp::INT_OR, NdVar::reg(kClause2, 1),
                            {NdVar::reg(kA, 1), NdVar::reg(kNotB, 1)}));
  Entry.Ops.push_back(
      lowOp(NdOp::INT_AND, NdVar::reg(kFlag, 1),
            {NdVar::reg(kClause1, 1), NdVar::reg(kClause2, 1)}));
  Entry.Ops.push_back(
      lowOp(NdOp::COND_BR, NdVar{},
            {NdVar::cst(EntryVA + 0x10, 8), NdVar::reg(kFlag, 1)}));

  LowBlock &Read = F.Blocks[1];
  Read.StartAddr = EntryVA + 0x10;
  Read.EndAddr = EntryVA + 0x20;
  Read.Preds = {0};
  Read.Ops.push_back(lowOp(NdOp::LOAD, NdVar::tmp(209, 8), {NdVar::reg(kSP, 8)},
                           EntryVA + 0x18));
  Read.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}));

  LowBlock &Exit = F.Blocks[2];
  Exit.StartAddr = EntryVA + 0x20;
  Exit.EndAddr = EntryVA + 0x30;
  Exit.Preds = {0};
  Exit.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}));
  return F;
}

LowFunc straightLineCallReturnPath(va_t EntryVA, va_t CallVA, va_t TargetVA,
                                   Arch A) {
  const TargetRegInfo &TRI = getTargetRegInfo(A);
  LowFunc F;
  F.Entry = EntryVA;
  F.DecodedInstructionCount = 2;
  F.LiftedInstructionCount = 2;
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = EntryVA;
  Block.EndAddr = CallVA + 8;
  Block.Ops.push_back(lowOp(NdOp::CALL,
                            NdVar::reg(TRI.IntReturnReg, TRI.PointerSize),
                            {NdVar::cst(TargetVA, TRI.PointerSize)}, CallVA));
  Block.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, CallVA + 4));
  F.Blocks.push_back(std::move(Block));
  return F;
}

struct FB {
  MedFunc F;
  FB(const std::string &Name, va_t Entry) {
    F.Name = Name;
    F.Entry = Entry;
  }
  int block() {
    MedBlock B;
    B.Id = static_cast<int>(F.Blocks.size());
    F.Blocks.push_back(std::move(B));
    return F.Blocks.back().Id;
  }
  void succ(int From, int To) {
    F.Blocks[From].Succs.push_back(To);
    F.Blocks[To].Preds.push_back(From);
  }
  void op(int Blk, NdOp Op, MedVar Out, std::vector<MedVar> Ins,
          va_t Addr = 0) {
    MedOp O;
    O.Opcode = Op;
    O.Output = Out;
    O.Addr = Addr;
    if (Addr != 0)
      O.OriginSeq = 0;
    for (auto &I : Ins)
      O.addInput(I);
    F.Blocks[Blk].Ops.push_back(O);
  }
  void call(int Blk, const std::string &Name, MedVar Ret,
            std::vector<MedVar> Args, va_t Target = 0x9000, va_t Addr = 0) {
    int Idx = static_cast<int>(F.Blocks[Blk].Ops.size());
    MedOp O;
    O.Opcode = NdOp::CALL;
    O.Output = Ret;
    O.Addr = Addr;
    if (Addr != 0)
      O.OriginSeq = 0;
    O.addInput(MedVar::makeConst(Target, 8));
    F.Blocks[Blk].Ops.push_back(O);
    MedCallInfo CI;
    CI.BlockId = Blk;
    CI.OpIdx = Idx;
    CI.TargetAddr = Target;
    CI.TargetName = Name;
    CI.Args = std::move(Args);
    F.CallInfos.push_back(CI);
  }
  void ret(int Blk, std::vector<MedVar> Ins) {
    op(Blk, NdOp::RETURN, MedVar{}, Ins);
  }
};

class TypedFunctionDebug : public NullDebugContext {
public:
  TypedFunctionDebug(va_t Address, std::string Name,
                     std::vector<TypeRef> Params, TypeRef ReturnType = {},
                     bool AuthenticatedSignatures = true)
      : Address(Address), Name(std::move(Name)), Params(std::move(Params)),
        ReturnType(std::move(ReturnType)),
        AuthenticatedSignatures(AuthenticatedSignatures) {}

  std::optional<FunctionSym> resolveFunction(va_t Query) const override {
    if (Query != Address)
      return std::nullopt;
    FunctionSym Result;
    Result.Name = Name;
    Result.Addr = Address;
    Result.Size = 4;
    Result.ReturnType = ReturnType;
    for (size_t I = 0; I < Params.size(); ++I)
      Result.Params.emplace_back("arg" + std::to_string(I), Params[I]);
    return Result;
  }

  bool hasAuthenticatedFunctionSignatures() const override {
    return AuthenticatedSignatures;
  }
  AuthenticatedReturnValueState
  resolveAuthenticatedReturnValueState(va_t Query) const override {
    if (!AuthenticatedSignatures || Query != Address || !ReturnType)
      return {};
    using Kind = AuthenticatedReturnKind;
    switch (ReturnType->Kind) {
    case NdTypeKind::Void:
      return {Kind::NoValue, 0};
    case NdTypeKind::Ptr:
      return {Kind::Pointer, ReturnType->Size};
    case NdTypeKind::Int:
      return {Kind::Integer, ReturnType->Size};
    case NdTypeKind::Float:
      return {Kind::FloatingPoint, ReturnType->Size};
    case NdTypeKind::Array:
    case NdTypeKind::Struct:
      return {Kind::Aggregate, ReturnType->Size};
    case NdTypeKind::Func:
    case NdTypeKind::Unknown:
      return {};
    }
    return {};
  }
  bool hasInfo() const override { return true; }

private:
  va_t Address;
  std::string Name;
  std::vector<TypeRef> Params;
  TypeRef ReturnType;
  bool AuthenticatedSignatures = true;
};

std::vector<Finding> audit(std::vector<MedFunc> Funcs,
                           const BinaryImage *Image = nullptr,
                           bool StackRegs = false,
                           bool IncludeStackReads = false,
                           const DebugContext *Debug = nullptr,
                           DirectReadInitialization *DirectReads = nullptr) {
  static BinaryImage Img;
  AnalysisInput In;
  In.Img = Image ? Image : &Img;
  In.MedFuncs = &Funcs;
  In.Dbg = Debug;
  In.DebugKind = Debug ? DebugInfoKind::DWARF : DebugInfoKind::None;
  In.StackRegsKnown = StackRegs;
  In.StackPointerReg = kSP;
  if (DirectReads)
    return auditMemory(In, SinkCatalog::defaults(), SafetyBudgets{}, nullptr,
                       *DirectReads);
  return IncludeStackReads
             ? auditMemory(In, SinkCatalog::defaults(), SafetyBudgets{})
             : auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
}

std::vector<Finding> auditWithLowIR(std::vector<MedFunc> Funcs,
                                    std::vector<LowFunc> LowFuncs,
                                    const BinaryImage *Image,
                                    const DebugContext *Debug = nullptr,
                                    bool StackRegs = false) {
  AnalysisInput In;
  In.Img = Image;
  In.MedFuncs = &Funcs;
  In.LowFuncs = &LowFuncs;
  In.Dbg = Debug;
  In.DebugKind = Debug ? DebugInfoKind::DWARF : DebugInfoKind::None;
  In.StackRegsKnown = StackRegs;
  In.StackPointerReg = kSP;
  return auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
}

bool has(const std::vector<Finding> &Fs, VulnClass C) {
  for (const Finding &F : Fs)
    if (F.Class == C)
      return true;
  return false;
}

size_t count(const std::vector<Finding> &Fs, VulnClass C) {
  size_t N = 0;
  for (const Finding &F : Fs)
    if (F.Class == C)
      ++N;
  return N;
}

const Finding *find(const std::vector<Finding> &Fs, VulnClass C) {
  for (const Finding &F : Fs)
    if (F.Class == C)
      return &F;
  return nullptr;
}

const Finding *findInFunction(const std::vector<Finding> &Fs, VulnClass C,
                              va_t Entry) {
  for (const Finding &F : Fs)
    if (F.Class == C && F.FuncEntry == Entry)
      return &F;
  return nullptr;
}

} // namespace

TEST(AllocLifetime, LeakWhenNeitherFreedNorEscaped) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::HeapLeak));
}

TEST(AllocLifetime, TruncatedStackAddressDoesNotHideAHeapEscape) {
  FB B("f", 0x100);
  const int Block = B.block();
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::COPY, temp(10, 4), {mkReg(kSP, 1)});
  B.op(Block, NdOp::STORE, MedVar{}, {temp(10, 4), temp(1)});
  B.ret(Block, {});

  const std::vector<Finding> Findings = audit({B.F}, nullptr, true);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_NE(Leak->Detail.find("heap handle may escape"), std::string::npos)
      << Leak->Detail;
}

TEST(AllocLifetime, NarrowEncodedStackImmediateStillKeepsLocalSpill) {
  FB B("f", 0x100);
  const int Block = B.block();
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1, 8),
       {mkReg(kSP, 0, 8), MedVar::makeConst(0x20, 4)});
  B.op(Block, NdOp::STORE, MedVar{}, {mkReg(kSP, 1, 8), temp(1)});
  B.ret(Block, {});

  EXPECT_TRUE(has(audit({B.F}, nullptr, true), VulnClass::HeapLeak));
}

TEST(AllocLifetime, EntrySelfCopyKeepsHeapIdentityAcrossLocalSpill) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("entry_live_in_heap_spill", 0x100);
  const int Block = B.block();
  B.F.Blocks[Block].StartAddr = B.F.Entry;
  B.op(Block, NdOp::COPY, mkReg(kSP, 0), {mkReg(kSP, 0)});
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(Block, NdOp::STORE, MedVar{}, {mkReg(kSP, 1), temp(1)});
  B.op(Block, NdOp::LOAD, temp(2), {mkReg(kSP, 1)});
  B.call(Block, "free", MedVar{}, {temp(2)});
  B.call(Block, "free", MedVar{}, {temp(2)});
  B.op(Block, NdOp::LOAD, temp(3), {temp(2)});
  B.ret(Block, {});

  const std::vector<Finding> Findings = audit({B.F}, &Img, true);
  EXPECT_TRUE(has(Findings, VulnClass::DoubleFree));
  EXPECT_TRUE(has(Findings, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, StackPointerDefinitionsMustAuthenticateLocalSpills) {
  enum class Definition {
    DifferentOffsetPhi,
    SameOffsetPhi,
    UndefinedVersion,
    ZeroWidthOperation,
    UnsupportedOperation,
  };
  for (const Definition Kind :
       {Definition::DifferentOffsetPhi, Definition::SameOffsetPhi,
        Definition::UndefinedVersion, Definition::ZeroWidthOperation,
        Definition::UnsupportedOperation}) {
    SCOPED_TRACE(static_cast<unsigned>(Kind));
    BinaryImage Img;
    Img.Arch = Arch::X64;
    FB B("sp_definition", 0x100);
    const int Entry = B.block();
    B.call(Entry, "malloc", temp(1), {MedVar::makeConst(16, 8)});

    MedVar Address;
    if (Kind == Definition::DifferentOffsetPhi ||
        Kind == Definition::SameOffsetPhi) {
      const int Left = B.block();
      const int Right = B.block();
      const int Join = B.block();
      B.succ(Entry, Left);
      B.succ(Entry, Right);
      B.succ(Left, Join);
      B.succ(Right, Join);
      const MedVar LeftSP = mkReg(kSP, 1);
      const MedVar RightSP = mkReg(kSP, 2);
      B.op(Left, NdOp::INT_SUB, LeftSP,
           {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
      B.op(Right, NdOp::INT_SUB, RightSP,
           {mkReg(kSP, 0),
            MedVar::makeConst(Kind == Definition::SameOffsetPhi ? 0x20 : 0x40,
                              8)});
      Address = mkReg(kSP, 3);
      PhiNode StackPhi;
      StackPhi.Output = Address;
      StackPhi.Args = {{Left, LeftSP}, {Right, RightSP}};
      B.F.Blocks[Join].Phis.push_back(std::move(StackPhi));
      B.op(Join, NdOp::STORE, MedVar{}, {Address, temp(1)});
      if (Kind == Definition::SameOffsetPhi) {
        const MedVar DirectAddress = temp(20);
        B.op(Join, NdOp::INT_SUB, DirectAddress,
             {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
        B.op(Join, NdOp::LOAD, temp(21), {DirectAddress}, 0x408);
      }
      B.ret(Join, {});
    } else {
      const int Block = Entry;
      Address = mkReg(kSP, 4);
      if (Kind == Definition::ZeroWidthOperation)
        B.op(Block, NdOp::COPY, mkReg(kSP, 4, 0), {mkReg(kSP, 0)});
      else if (Kind == Definition::UnsupportedOperation)
        B.op(Block, NdOp::INT_XOR, Address,
             {mkReg(kSP, 0), MedVar::makeConst(0, 8)});
      B.op(Block, NdOp::STORE, MedVar{}, {Address, temp(1)});
      B.ret(Block, {});
    }

    const std::vector<Finding> Findings =
        audit({B.F}, &Img, /*StackRegs=*/true,
              /*IncludeStackReads=*/Kind == Definition::SameOffsetPhi);
    const Finding *Leak = find(Findings, VulnClass::HeapLeak);
    ASSERT_NE(Leak, nullptr);
    EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
    const bool MustFailClosed = Kind != Definition::SameOffsetPhi;
    EXPECT_EQ(Leak->Detail.find("heap handle may escape") != std::string::npos,
              MustFailClosed)
        << Leak->Detail;
    if (Kind == Definition::SameOffsetPhi)
      EXPECT_EQ(find(Findings, VulnClass::UninitializedRead), nullptr);
  }
}

TEST(AllocLifetime, FindingUsesAllocatorIdentityOrigin) {
  BinaryImage Img;
  Import Malloc;
  Malloc.Name = "malloc";
  Malloc.IATAddr = 0x9000;
  Img.Imports.push_back(Malloc);

  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.ret(b0, {});
  auto Fs = audit({B.F}, &Img);
  ASSERT_EQ(Fs.size(), 1u);
  EXPECT_EQ(Fs[0].Class, VulnClass::HeapLeak);
  EXPECT_EQ(Fs[0].Source, NameSource::Import);
}

TEST(AllocLifetime, ResolvedImportIdentityDrivesAllocationSemantics) {
  BinaryImage Img;
  Img.Imports.push_back({"runtime", "malloc", 0, 0x9000});

  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "sub_9000", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.ret(b0, {});

  auto Fs = audit({B.F}, &Img);
  ASSERT_EQ(Fs.size(), 1u);
  EXPECT_EQ(Fs[0].Class, VulnClass::HeapLeak);
  EXPECT_EQ(Fs[0].Sink, "malloc");
  EXPECT_EQ(Fs[0].Source, NameSource::Import);
}

TEST(AllocLifetime, MicrosoftOperatorNamesDriveLifetimeAnalysis) {
  FB Released("released", 0x100);
  int ReleasedBlock = Released.block();
  Released.call(ReleasedBlock, "??2@YAPEAX_K@Z", temp(1),
                {MedVar::makeConst(16, 8)});
  Released.call(ReleasedBlock, "??3@YAXPEAX@Z", MedVar{}, {temp(1)});
  Released.ret(ReleasedBlock, {});
  EXPECT_FALSE(has(audit({Released.F}), VulnClass::HeapLeak));

  FB Leaked("leaked", 0x200);
  int LeakedBlock = Leaked.block();
  Leaked.call(LeakedBlock, "??_U@YAPEAX_K@Z", temp(2),
              {MedVar::makeConst(32, 8)});
  Leaked.ret(LeakedBlock, {});
  EXPECT_TRUE(has(audit({Leaked.F}), VulnClass::HeapLeak));
}

TEST(AllocLifetime, PlacementAndCustomOperatorsDoNotClaimHeapLifetime) {
  for (const char *Name : {"??2@YAPEAX_KPEAX@Z", "??2X@@SAPEAX_K@Z"}) {
    SCOPED_TRACE(Name);
    FB B("not_an_allocation", 0x100);
    int b0 = B.block();
    B.call(b0, Name, temp(1),
           {MedVar::makeConst(16, 8), MedVar::makeConst(0x1000, 8)});
    B.ret(b0, {});
    EXPECT_FALSE(has(audit({B.F}), VulnClass::HeapLeak));
  }

  for (const char *Name : {"??3@YAXPEAX0@Z", "??3X@@SAXPEAX@Z"}) {
    SCOPED_TRACE(Name);
    FB B("not_a_release", 0x200);
    int b0 = B.block();
    B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.call(b0, Name, MedVar{}, {temp(1), MedVar::makeConst(0x1000, 8)});
    B.ret(b0, {});
    EXPECT_TRUE(has(audit({B.F}), VulnClass::HeapLeak));
  }
}

TEST(AllocLifetime, ItaniumAlignedOperatorNamesDriveLifetimeAnalysis) {
  FB Released("released", 0x100);
  int ReleasedBlock = Released.block();
  Released.call(ReleasedBlock, "_ZnwmSt11align_val_t", temp(1),
                {MedVar::makeConst(64, 8), MedVar::makeConst(64, 8)});
  Released.call(ReleasedBlock, "_ZdlPvmSt11align_val_t", MedVar{},
                {temp(1), MedVar::makeConst(64, 8), MedVar::makeConst(64, 8)});
  Released.ret(ReleasedBlock, {});
  EXPECT_FALSE(has(audit({Released.F}), VulnClass::HeapLeak));

  FB Leaked("leaked", 0x200);
  int LeakedBlock = Leaked.block();
  Leaked.call(LeakedBlock, "_ZnamSt11align_val_t", temp(2),
              {MedVar::makeConst(64, 8), MedVar::makeConst(64, 8)});
  Leaked.ret(LeakedBlock, {});
  EXPECT_TRUE(has(audit({Leaked.F}), VulnClass::HeapLeak));
}

TEST(AllocLifetime, StackAllocationIsNotAHeapLeak) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "alloca", temp(1), {MedVar::makeConst(16, 8)});
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::HeapLeak));
}

TEST(AllocLifetime, NoLeakWhenFreed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::HeapLeak));
}

TEST(AllocLifetime, ConflictingDebugAllocatorSignatureFailsClosed) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  struct SignatureCase {
    const char *Name;
    std::vector<TypeRef> Params;
    TypeRef ReturnType;
    bool Conflict;
  };
  const std::vector<SignatureCase> Cases = {
      {"compatible", {NdType::makeInt(8, false)}, NdType::makePtr(), false},
      {"parameter conflict", {NdType::makePtr()}, NdType::makePtr(), true},
      {"size width conflict",
       {NdType::makeInt(1, false)},
       NdType::makePtr(),
       true},
      {"return conflict",
       {NdType::makeInt(8, false)},
       NdType::makeInt(4, true),
       true},
      {"return-only conflict", {}, NdType::makeInt(4, true), true},
      {"missing types", {}, {}, false},
  };

  for (const SignatureCase &C : Cases) {
    SCOPED_TRACE(C.Name);
    FB B("f", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000);
    B.call(Block, "free", MedVar{}, {temp(1)}, 0x9010);
    B.ret(Block, {});

    TypedFunctionDebug Debug(0x9000, "malloc", C.Params, C.ReturnType);
    const std::vector<Finding> Findings = audit(
        {B.F}, &Img, /*StackRegs=*/false, /*IncludeStackReads=*/false, &Debug);
    const Finding *Signature = find(Findings, VulnClass::Unknown);
    if (!C.Conflict) {
      EXPECT_EQ(Signature, nullptr);
      continue;
    }
    ASSERT_NE(Signature, nullptr);
    EXPECT_EQ(Signature->TheVerdict, Verdict::Unknown) << Signature->Detail;
    EXPECT_EQ(Signature->TheConfidence, Confidence::Low);
    EXPECT_EQ(Signature->Detail,
              "debug function signature conflicts with sink summary");
  }
}

TEST(AllocLifetime, FallibleWindowsReleasesRemainConditional) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  for (const char *Name : {"HeapFree", "LocalFree", "GlobalFree"}) {
    SCOPED_TRACE(Name);
    FB B("f", 0x100);
    int b0 = B.block();
    B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
    if (llvm::StringRef(Name) == "HeapFree")
      B.call(b0, Name, temp(2), {temp(9), MedVar::makeConst(0, 8), temp(1)},
             0x9100, 0x408);
    else
      B.call(b0, Name, temp(2), {temp(1)}, 0x9100, 0x408);
    B.op(b0, NdOp::LOAD, temp(3), {temp(1)}, 0x410);
    B.call(b0, "free", MedVar{}, {temp(1)}, 0x9200, 0x418);
    B.ret(b0, {});

    const auto Fs = audit({B.F}, &Img);
    const Finding *UAF = find(Fs, VulnClass::UseAfterFree);
    ASSERT_NE(UAF, nullptr);
    EXPECT_EQ(UAF->TheVerdict, Verdict::Unknown) << UAF->Detail;
    EXPECT_EQ(UAF->TheConfidence, Confidence::Low) << UAF->Detail;
    EXPECT_NE(UAF->Detail.find("conditional release"), std::string::npos);
    const Finding *Double = find(Fs, VulnClass::DoubleFree);
    ASSERT_NE(Double, nullptr);
    EXPECT_EQ(Double->TheVerdict, Verdict::Unknown) << Double->Detail;
    EXPECT_EQ(Double->TheConfidence, Confidence::Low) << Double->Detail;
    EXPECT_NE(Double->Detail.find("conditional release"), std::string::npos);
    EXPECT_FALSE(has(Fs, VulnClass::HeapLeak));
  }
}

TEST(AllocLifetime, FallibleWindowsReleaseDoesNotHidePossibleLeak) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  for (const char *Name : {"HeapFree", "LocalFree", "GlobalFree"}) {
    SCOPED_TRACE(Name);
    FB B("f", 0x100);
    int b0 = B.block();
    B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
    if (llvm::StringRef(Name) == "HeapFree")
      B.call(b0, Name, temp(2), {temp(9), MedVar::makeConst(0, 8), temp(1)},
             0x9100, 0x408);
    else
      B.call(b0, Name, temp(2), {temp(1)}, 0x9100, 0x408);
    B.ret(b0, {});

    const auto Fs = audit({B.F}, &Img);
    const Finding *Leak = find(Fs, VulnClass::HeapLeak);
    ASSERT_NE(Leak, nullptr);
    EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
    EXPECT_EQ(Leak->TheConfidence, Confidence::Low) << Leak->Detail;
    EXPECT_EQ(Leak->Detail, "heap lifetime depends on a conditional release");
  }
}

TEST(AllocLifetime, MayAliasFreeDoesNotProveAllocationReleased) {
  FB B("f", 0x100);
  int entry = B.block();
  int allocated = B.block();
  int other = B.block();
  int join = B.block();
  B.call(entry, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.succ(entry, allocated);
  B.succ(entry, other);
  B.succ(allocated, join);
  B.succ(other, join);
  PhiNode Phi;
  Phi.Output = temp(2);
  Phi.Args = {{allocated, temp(1)}, {other, temp(9)}};
  B.F.Blocks[join].Phis.push_back(std::move(Phi));
  B.call(join, "free", MedVar{}, {temp(2)});
  B.ret(join, {});

  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_FALSE(has(Fs, VulnClass::DoubleFree));
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
}

static void checkNullCheckedConditionalFree(Arch A) {
  constexpr va_t MallocVA = 0x108;
  constexpr va_t FreeVA = 0x118;
  SCOPED_TRACE(static_cast<int>(A));
  BinaryImage Img;
  Img.Arch = A;
  Img.Format = BinaryFormat::ELF;
  const auto &TRI = getTargetRegInfo(A);
  const MedVar Handle = isMIPSN32(A) ? mkReg(TRI.IntReturnReg, 1) : temp(1);
  FB B("guarded_free", 0x100);
  int Entry = B.block();
  int Release = B.block();
  int Exit = B.block();
  B.call(Entry, "malloc", Handle, {MedVar::makeConst(32, TRI.PointerSize)},
         0x9000, MallocVA);
  MedVar Pointer = Handle;
  if (isMIPSN32(A)) {
    Pointer = temp(6, TRI.PointerSize);
    B.op(Entry, NdOp::SUBBYTES, Pointer, {Handle, MedVar::makeConst(0, 4)});
  }
  B.op(Entry, NdOp::INT_EQUAL, temp(5, 1),
       {Pointer, MedVar::makeConst(0, TRI.PointerSize)});
  B.succ(Entry, Release);
  B.succ(Entry, Exit);
  B.call(Release, "free", temp(9), {Handle}, 0x9100, FreeVA);
  B.succ(Release, Exit);
  PhiNode Returned;
  Returned.Output = temp(2);
  Returned.Args = {{Entry, Handle}, {Release, temp(9)}};
  B.F.Blocks[Exit].Phis.push_back(std::move(Returned));
  B.ret(Exit, {temp(2)});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 6;
  LF.LiftedInstructionCount = 6;
  LF.Blocks.resize(3);

  LowBlock &LowEntry = LF.Blocks[Entry];
  LowEntry.Id = Entry;
  LowEntry.StartAddr = B.F.Entry;
  LowEntry.EndAddr = 0x110;
  LowEntry.Succs = {Release, Exit};
  const NdVar Result = NdVar::reg(TRI.IntReturnReg, TRI.FullRegWidth);
  LowEntry.Ops.push_back(
      lowOp(NdOp::CALL, Result, {NdVar::cst(0x9000, 8)}, MallocVA));
  NdVar LowPointer = Result;
  if (isMIPSN32(A)) {
    LowPointer = NdVar::tmp(0x400, TRI.PointerSize);
    LowEntry.Ops.push_back(
        lowOp(NdOp::SUBBYTES, LowPointer, {Result, NdVar::cst(0, 4)}, 0x10A));
  }
  LowEntry.Ops.push_back(lowOp(NdOp::INT_EQUAL, NdVar::reg(1, 1),
                               {LowPointer, NdVar::cst(0, TRI.PointerSize)},
                               0x10A));
  if (isMIPSN32(A))
    LowEntry.Ops.back().Seq = 1;
  LowEntry.Ops.push_back(lowOp(
      NdOp::COND_BR, NdVar{}, {NdVar::cst(0x120, 8), NdVar::reg(1, 1)}, 0x10C));

  LowBlock &LowRelease = LF.Blocks[Release];
  LowRelease.Id = Release;
  LowRelease.StartAddr = 0x110;
  LowRelease.EndAddr = 0x120;
  LowRelease.Preds = {Entry};
  LowRelease.Succs = {Exit};
  LowRelease.Ops.push_back(
      lowOp(NdOp::CALL, Result, {NdVar::cst(0x9100, 8)}, FreeVA));
  LowRelease.Ops.push_back(
      lowOp(NdOp::BRANCH, NdVar{}, {NdVar::cst(0x120, 8)}, 0x11C));

  LowBlock &LowExit = LF.Blocks[Exit];
  LowExit.Id = Exit;
  LowExit.StartAddr = 0x120;
  LowExit.EndAddr = 0x128;
  LowExit.Preds = {Entry, Release};
  LowExit.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, 0x120));

  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.MedFuncs = &MedFuncs;
  In.LowFuncs = &LowFuncs;

  const auto Findings = auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  if (const auto *Leak = find(Findings, VulnClass::HeapLeak))
    ADD_FAILURE() << Leak->Detail << " " << Leak->Corroboration;
}

TEST(AllocLifetime, NullCheckedConditionalFreeIsNotAHeapLeakWithoutReturnType) {
  for (const Arch A : {Arch::X64, Arch::MIPS64N32, Arch::MIPS64N32EL})
    checkNullCheckedConditionalFree(A);
}

TEST(AllocLifetime, CatalogSourceResultCanCorroborateConditionalLeakPath) {
  constexpr va_t MallocVA = 0x108;
  constexpr va_t SourceVA = 0x110;
  constexpr va_t FreeVA = 0x120;
  FB B("leak_on_one_path", 0x100);
  const int Entry = B.block();
  const int Leak = B.block();
  const int Release = B.block();
  B.call(Entry, "malloc", temp(1), {MedVar::makeConst(32, 8)}, 0x9000,
         MallocVA);
  B.call(Entry, "getenv", temp(2), {MedVar::makeConst(0x8000, 8)}, 0x9010,
         SourceVA);
  B.op(Entry, NdOp::INT_NOTEQUAL, temp(3, 1),
       {temp(2), MedVar::makeConst(0, 8)}, 0x114);
  B.op(Entry, NdOp::COND_BR, MedVar{},
       {MedVar::makeConst(0x130, 8), temp(3, 1)}, 0x118);
  B.succ(Entry, Release);
  B.succ(Entry, Leak);
  B.ret(Leak, {});
  B.call(Release, "free", MedVar{}, {temp(1)}, 0x9020, FreeVA);
  B.ret(Release, {});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 7;
  LF.LiftedInstructionCount = 7;
  LF.Blocks.resize(3);

  LowBlock &LowEntry = LF.Blocks[Entry];
  LowEntry.Id = Entry;
  LowEntry.StartAddr = B.F.Entry;
  LowEntry.EndAddr = 0x120;
  LowEntry.Succs = {Release, Leak};
  LowEntry.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, MallocVA));
  LowEntry.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(1, 8), {NdVar::cst(0x9010, 8)}, SourceVA));
  LowEntry.Ops.push_back(lowOp(NdOp::INT_NOTEQUAL, NdVar::reg(2, 1),
                               {NdVar::reg(1, 8), NdVar::cst(0, 8)}, 0x114));
  LowEntry.Ops.push_back(lowOp(
      NdOp::COND_BR, NdVar{}, {NdVar::cst(0x130, 8), NdVar::reg(2, 1)}, 0x118));

  LowBlock &LowLeak = LF.Blocks[Leak];
  LowLeak.Id = Leak;
  LowLeak.StartAddr = 0x130;
  LowLeak.EndAddr = 0x138;
  LowLeak.Preds = {Entry};
  LowLeak.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, 0x130));

  LowBlock &LowRelease = LF.Blocks[Release];
  LowRelease.Id = Release;
  LowRelease.StartAddr = 0x120;
  LowRelease.EndAddr = 0x130;
  LowRelease.Preds = {Entry};
  LowRelease.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9020, 8)}, FreeVA));
  LowRelease.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, 0x128));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.MedFuncs = &MedFuncs;
  In.LowFuncs = &LowFuncs;

  const std::vector<Finding> Findings =
      auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  const Finding *LeakFinding = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(LeakFinding, nullptr);
  EXPECT_EQ(LeakFinding->TheVerdict, Verdict::Unsafe)
      << LeakFinding->Corroboration << ": " << LeakFinding->Detail;
  EXPECT_EQ(LeakFinding->TheConfidence, Confidence::High);

  MedFuncs.front().CallInfos[1].TargetName = "scanf";
  const std::vector<Finding> OutputOnlyFindings =
      auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  const Finding *OutputOnlyLeak = find(OutputOnlyFindings, VulnClass::HeapLeak);
  ASSERT_NE(OutputOnlyLeak, nullptr);
  EXPECT_EQ(OutputOnlyLeak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(OutputOnlyLeak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, AdjustedPointerFreeDoesNotReleaseAllocation) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::INT_ADD, temp(2), {temp(1), MedVar::makeConst(8, 8)});
  B.call(b0, "free", MedVar{}, {temp(2)});
  B.ret(b0, {});

  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, RelocatedZeroDoesNotProveAllocationReleased) {
  for (const Arch A : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(A));
    const uint16_t PointerSize = (A == Arch::X86 || A == Arch::ARM) ? 4 : 8;
    BinaryImage Img;
    Img.Arch = A;

    FB B("f", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1, PointerSize),
           {MedVar::makeConst(16, PointerSize)});
    B.op(Block, NdOp::INT_ADD, temp(2, PointerSize),
         {temp(1, PointerSize),
          MedVar::makeConst(0, PointerSize,
                            ConstantAddressProvenance::DataAddress, 0)});
    B.call(Block, "free", MedVar{}, {temp(2, PointerSize)});
    B.ret(Block, {});

    const std::vector<Finding> Findings = audit({B.F}, &Img);
    const Finding *Leak = find(Findings, VulnClass::HeapLeak);
    ASSERT_NE(Leak, nullptr);
    EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  }
}

TEST(AllocLifetime, SelectOfSamePointerCanReleaseAllocation) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::SELECT, temp(2), {temp(9), temp(1), temp(1)});
  B.call(b0, "free", MedVar{}, {temp(2)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::HeapLeak));
}

TEST(AllocLifetime, ReleasingASelectRequiresBothPointerPaths) {
  for (bool BothAlias : {false, true}) {
    SCOPED_TRACE(BothAlias);
    FB B("f", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.op(Block, NdOp::COPY, temp(2), {temp(1)});
    B.op(Block, NdOp::COPY, temp(3),
         {BothAlias ? temp(1) : MedVar::makeConst(0, 8)});
    B.op(Block, NdOp::SELECT, temp(4), {temp(9), temp(2), temp(3)});
    B.call(Block, "free", MedVar{}, {temp(4)});
    B.ret(Block, {});
    const std::vector<Finding> Findings = audit({B.F});
    const Finding *Leak = find(Findings, VulnClass::HeapLeak);
    if (BothAlias) {
      EXPECT_EQ(Leak, nullptr);
    } else {
      ASSERT_NE(Leak, nullptr);
      EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
    }
  }
}

TEST(AllocLifetime, WidthChangingPhiDoesNotProveAllocationReleased) {
  FB B("f", 0x100);
  const int Block = B.block();
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  PhiNode Phi;
  Phi.Output = temp(2, 4);
  Phi.Args = {{Block, temp(1)}, {Block, temp(1)}};
  B.F.Blocks[Block].Phis.push_back(std::move(Phi));
  B.call(Block, "free", MedVar{}, {temp(2, 4)});
  B.ret(Block, {});

  const std::vector<Finding> Findings = audit({B.F});
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, UnknownReturnCarrierKeepsLeakUncertain) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
    FB B("f", 0x100);
    int b0 = B.block();
    const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    B.call(b0, "malloc", Result, {MedVar::makeConst(16, TRI.PointerSize)});
    B.ret(b0,
          A == Arch::AArch64
              ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1, TRI.PointerSize)}
              : std::vector<MedVar>{Result});
    const std::vector<Finding> Fs = audit({B.F}, &Img);
    const Finding *Leak = find(Fs, VulnClass::HeapLeak);
    ASSERT_NE(Leak, nullptr);
    EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  }
}

TEST(AllocLifetime, HeuristicReturnTypeCannotPublishOwnedHeapSummary) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Wrap("untyped_factory", 0x200);
  // Mirrors MedTypePass's default integer backend type when no declaration is
  // available.  The explicit evidence intentionally remains Unknown.
  Wrap.F.ReturnType = NdType::makeInt(TRI.PointerSize, false);
  const int WrapperBlock = Wrap.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Wrap.call(WrapperBlock, "malloc", Result,
            {MedVar::makeConst(16, TRI.PointerSize)});
  Wrap.ret(WrapperBlock, {Result});

  FB User("user", 0x100);
  const int UserBlock = User.block();
  User.call(UserBlock, "untyped_factory", temp(9), {}, Wrap.F.Entry);
  User.ret(UserBlock, {});

  const std::vector<Finding> Findings = audit({Wrap.F, User.F}, &Img);
  const Finding *CallerLeak = nullptr;
  const Finding *WrapperLeak = nullptr;
  for (const Finding &Finding : Findings) {
    if (Finding.Class != VulnClass::HeapLeak)
      continue;
    if (Finding.FuncEntry == User.F.Entry)
      CallerLeak = &Finding;
    if (Finding.FuncEntry == Wrap.F.Entry)
      WrapperLeak = &Finding;
  }
  // The heuristic type cannot establish definite pointer ownership, but the
  // live ABI return carrier still makes ownership possible.  Preserve that
  // May fact for callers instead of collapsing it to No.
  ASSERT_NE(CallerLeak, nullptr);
  EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown);
  EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
            std::string::npos)
      << CallerLeak->Detail;
  ASSERT_NE(WrapperLeak, nullptr);
  EXPECT_EQ(WrapperLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, NarrowReturnDoesNotProveAllocationEscaped) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  const MedVar NarrowResult = mkReg(TRI.IntReturnReg, 1, 1);
  B.op(b0, NdOp::SUBBYTES, NarrowResult, {temp(1), MedVar::makeConst(0, 8)});
  B.ret(b0, {NarrowResult});

  const std::vector<Finding> Fs = audit({B.F}, &Img);
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low) << Leak->Detail;
}

TEST(AllocLifetime, OverlappingHighByteWriteKillsStaleX64ReturnCarrier) {
  constexpr va_t MallocVA = 0x110;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB B("f", 0x100);
  B.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  const int Block = B.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  B.call(Block, "malloc", Result, {MedVar::makeConst(16, TRI.PointerSize)},
         0x9000, MallocVA);
  // x86 models AH at the second byte of the RAX range.  It is not a complete
  // ABI result, but it is a newer overlapping definition that kills Result.
  const MedVar HighByte = mkReg(TRI.IntReturnReg + 1, 2, 1);
  B.op(Block, NdOp::COPY, HighByte, {MedVar::makeConst(0, 1)});
  B.ret(Block, {Result});

  const std::vector<Finding> Findings = auditWithLowIR(
      {B.F},
      {straightLineCallReturnPath(B.F.Entry, MallocVA, 0x9000, Img.Arch)},
      &Img);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ZeroExtendingLowWriteKillsStaleX64ReturnCarrier) {
  constexpr va_t MallocVA = 0x110;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  ASSERT_TRUE(TRI.writeZeroExtends(TRI.IntReturnReg, 4));
  FB B("f", 0x100);
  B.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  const int Block = B.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  B.call(Block, "malloc", Result, {MedVar::makeConst(16, TRI.PointerSize)},
         0x9000, MallocVA);
  const MedVar ZeroExtended = mkReg(TRI.IntReturnReg, 2, 4);
  B.op(Block, NdOp::COPY, ZeroExtended, {MedVar::makeConst(0, 4)});
  B.ret(Block, {Result});

  const std::vector<Finding> Findings = auditWithLowIR(
      {B.F},
      {straightLineCallReturnPath(B.F.Entry, MallocVA, 0x9000, Img.Arch)},
      &Img);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unsafe);
}

TEST(AllocLifetime, NarrowStoredValueDoesNotProveAllocationEscaped) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {MedVar::makeConst(0x8000, 8), temp(1, 1)});
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F}, &Img);
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low) << Leak->Detail;
}

TEST(AllocLifetime, RuntimeAdjustedReturnDoesNotProveAllocationEscaped) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::INT_ADD, temp(2), {temp(1), temp(9)});
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  B.op(b0, NdOp::COPY, Result, {temp(2)});
  B.ret(b0, {Result});

  const std::vector<Finding> Findings = audit({B.F}, &Img);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, RuntimeAdjustedWrapperReturnIsOnlyAPotentialHeapSummary) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Helper("helper", 0x200);
  Helper.F.Params.push_back(temp(9));
  const int HelperBlock = Helper.block();
  Helper.call(HelperBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  Helper.op(HelperBlock, NdOp::INT_ADD, temp(2), {temp(1), temp(9)});
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Helper.op(HelperBlock, NdOp::COPY, Result, {temp(2)});
  Helper.ret(HelperBlock, {Result});

  FB User("user", 0x100);
  const int UserBlock = User.block();
  User.call(UserBlock, "helper", temp(3), {temp(8)}, Helper.F.Entry);
  User.ret(UserBlock, {});

  const std::vector<Finding> Findings = audit({Helper.F, User.F}, &Img);
  const Finding *UserHeapFinding = nullptr;
  for (const Finding &Finding : Findings)
    if (Finding.FuncEntry == User.F.Entry &&
        Finding.Class == VulnClass::HeapLeak)
      UserHeapFinding = &Finding;
  ASSERT_NE(UserHeapFinding, nullptr);
  EXPECT_EQ(UserHeapFinding->TheVerdict, Verdict::Unknown);
  EXPECT_NE(UserHeapFinding->Detail.find("callee may return heap ownership"),
            std::string::npos)
      << UserHeapFinding->Detail;
  const Finding *HelperLeak = nullptr;
  for (const Finding &Finding : Findings)
    if (Finding.FuncEntry == Helper.F.Entry &&
        Finding.Class == VulnClass::HeapLeak) {
      HelperLeak = &Finding;
      break;
    }
  ASSERT_NE(HelperLeak, nullptr);
  EXPECT_EQ(HelperLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, NonEscapingHelperDoesNotHideLeak) {
  FB Helper("inspect", 0x200);
  Helper.F.Params.push_back(temp(0));
  int h0 = Helper.block();
  Helper.op(h0, NdOp::LOAD, temp(4), {temp(0)});
  Helper.ret(h0, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "inspect", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Helper.F, User.F});
  bool UserLeak = false;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == 0x100)
      UserLeak = true;
  EXPECT_TRUE(UserLeak);
}

TEST(AllocLifetime, MayAliasFreeWrapperDoesNotProveCallerReleased) {
  FB Helper("maybe_free", 0x200);
  Helper.F.Params = {temp(0), temp(1)};
  int hEntry = Helper.block();
  int hFirst = Helper.block();
  int hSecond = Helper.block();
  int hJoin = Helper.block();
  Helper.succ(hEntry, hFirst);
  Helper.succ(hEntry, hSecond);
  Helper.succ(hFirst, hJoin);
  Helper.succ(hSecond, hJoin);
  PhiNode Phi;
  Phi.Output = temp(2);
  Phi.Args = {{hFirst, temp(0)}, {hSecond, temp(1)}};
  Helper.F.Blocks[hJoin].Phis.push_back(std::move(Phi));
  Helper.call(hJoin, "free", MedVar{}, {temp(2)});
  Helper.ret(hJoin, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(3), {MedVar::makeConst(16, 8)});
  User.call(u0, "maybe_free", MedVar{}, {temp(3), temp(9)}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Helper.F, User.F});
  const Finding *UserLeak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = &F;
  ASSERT_NE(UserLeak, nullptr);
  EXPECT_EQ(UserLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ConditionalFreeWrapperDoesNotProveCallerReleased) {
  FB Helper("conditional_free", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hFree = Helper.block();
  int hSkip = Helper.block();
  int hJoin = Helper.block();
  Helper.succ(hEntry, hFree);
  Helper.succ(hEntry, hSkip);
  Helper.succ(hFree, hJoin);
  Helper.succ(hSkip, hJoin);
  Helper.call(hFree, "free", MedVar{}, {temp(0)});
  Helper.ret(hJoin, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "conditional_free", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Helper.F, User.F});
  const Finding *UserLeak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = &F;
  ASSERT_NE(UserLeak, nullptr);
  EXPECT_EQ(UserLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ConditionalFreeWrapperKeepsLaterUsesUncertain) {
  FB Helper("conditional_free", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hFree = Helper.block();
  int hSkip = Helper.block();
  int hJoin = Helper.block();
  Helper.succ(hEntry, hFree);
  Helper.succ(hEntry, hSkip);
  Helper.succ(hFree, hJoin);
  Helper.succ(hSkip, hJoin);
  Helper.call(hFree, "free", MedVar{}, {temp(0)});
  Helper.ret(hJoin, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "conditional_free", MedVar{}, {temp(1)}, 0x200, 0x400);
  User.op(u0, NdOp::LOAD, temp(2), {temp(1)}, 0x408);
  User.call(u0, "free", MedVar{}, {temp(1)}, 0x9100, 0x410);
  User.ret(u0, {});

  const auto Fs = audit({Helper.F, User.F});
  const Finding *UAF = nullptr;
  const Finding *Double = nullptr;
  for (const Finding &F : Fs) {
    if (F.FuncEntry != User.F.Entry)
      continue;
    if (F.Class == VulnClass::UseAfterFree)
      UAF = &F;
    if (F.Class == VulnClass::DoubleFree)
      Double = &F;
  }
  ASSERT_NE(UAF, nullptr);
  EXPECT_EQ(UAF->TheVerdict, Verdict::Unknown) << UAF->Detail;
  ASSERT_NE(Double, nullptr);
  EXPECT_EQ(Double->TheVerdict, Verdict::Unknown) << Double->Detail;
}

TEST(AllocLifetime, AlternateFreeSitesProveWrapperReleased) {
  FB Helper("always_free", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hLeft = Helper.block();
  int hRight = Helper.block();
  int hJoin = Helper.block();
  Helper.succ(hEntry, hLeft);
  Helper.succ(hEntry, hRight);
  Helper.succ(hLeft, hJoin);
  Helper.succ(hRight, hJoin);
  Helper.call(hLeft, "free", MedVar{}, {temp(0)});
  Helper.call(hRight, "free", MedVar{}, {temp(0)});
  Helper.ret(hJoin, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "always_free", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  EXPECT_FALSE(has(audit({Helper.F, User.F}), VulnClass::HeapLeak));
}

TEST(AllocLifetime, UncalledEntryUsesTheTransitiveReleaseSummary) {
  FB Release("release", 0x300);
  Release.F.Params = {temp(0)};
  const int ReleaseBlock = Release.block();
  Release.call(ReleaseBlock, "free", MedVar{}, {temp(0)});
  Release.ret(ReleaseBlock, {});

  FB Forward("forward", 0x200);
  Forward.F.Params = {temp(0)};
  const int ForwardBlock = Forward.block();
  Forward.call(ForwardBlock, "release", MedVar{}, {temp(0)}, Release.F.Entry);
  Forward.ret(ForwardBlock, {});

  FB Entry("entry", 0x100);
  const int EntryBlock = Entry.block();
  Entry.call(EntryBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000,
             0x104);
  Entry.call(EntryBlock, "forward", MedVar{}, {temp(1)}, Forward.F.Entry,
             0x108);
  Entry.call(EntryBlock, "malloc", temp(2), {MedVar::makeConst(16, 8)}, 0x9000,
             0x10c);
  Entry.ret(EntryBlock, {});

  // Caller-first order requires revisiting forward after release is known.
  for (auto Functions : {std::vector{Entry.F, Forward.F, Release.F},
                         std::vector{Release.F, Forward.F, Entry.F}}) {
    const auto Findings = audit(std::move(Functions));
    ASSERT_EQ(Findings.size(), 1u);
    EXPECT_EQ(Findings.front().Class, VulnClass::HeapLeak);
    EXPECT_EQ(Findings.front().FuncEntry, Entry.F.Entry);
    EXPECT_EQ(Findings.front().CallVA, 0x10cu);
  }
}

TEST(AllocLifetime, ConditionalEscapeWrapperDoesNotHideCallerLeak) {
  FB Helper("conditional_escape", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hPublish = Helper.block();
  int hSkip = Helper.block();
  int hJoin = Helper.block();
  Helper.succ(hEntry, hPublish);
  Helper.succ(hEntry, hSkip);
  Helper.succ(hPublish, hJoin);
  Helper.succ(hSkip, hJoin);
  Helper.op(hPublish, NdOp::STORE, MedVar{},
            {MedVar::makeConst(0x5000, 8), temp(0)});
  Helper.ret(hJoin, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "conditional_escape", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Helper.F, User.F});
  const Finding *UserLeak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = &F;
  ASSERT_NE(UserLeak, nullptr);
  EXPECT_EQ(UserLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, AlternateEscapeSitesProveWrapperEscaped) {
  FB Helper("always_escape", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hLeft = Helper.block();
  int hRight = Helper.block();
  int hJoin = Helper.block();
  Helper.succ(hEntry, hLeft);
  Helper.succ(hEntry, hRight);
  Helper.succ(hLeft, hJoin);
  Helper.succ(hRight, hJoin);
  Helper.op(hLeft, NdOp::STORE, MedVar{},
            {MedVar::makeConst(0x5000, 8), temp(0)});
  Helper.op(hRight, NdOp::STORE, MedVar{},
            {MedVar::makeConst(0x6000, 8), temp(0)});
  Helper.ret(hJoin, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "always_escape", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  EXPECT_FALSE(has(audit({Helper.F, User.F}), VulnClass::HeapLeak));
}

TEST(AllocLifetime, ExceptionalExitDoesNotProveWrapperEscaped) {
  FB Helper("exceptional_escape", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hPublish = Helper.block();
  int hHandler = Helper.block();
  Helper.succ(hEntry, hPublish);
  ExceptionalEdge Edge;
  Edge.BlockId = hHandler;
  Helper.F.Blocks[hEntry].ExceptionalSuccs.push_back(Edge);
  Helper.op(hPublish, NdOp::STORE, MedVar{},
            {MedVar::makeConst(0x5000, 8), temp(0)});
  Helper.ret(hPublish, {});
  Helper.ret(hHandler, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "exceptional_escape", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Helper.F, User.F});
  const Finding *UserLeak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = &F;
  ASSERT_NE(UserLeak, nullptr);
  EXPECT_EQ(UserLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ExceptionalExitDoesNotProveWrapperReleased) {
  FB Helper("exceptional_free", 0x200);
  Helper.F.Params = {temp(0)};
  int hEntry = Helper.block();
  int hFree = Helper.block();
  int hHandler = Helper.block();
  Helper.succ(hEntry, hFree);
  ExceptionalEdge Edge;
  Edge.BlockId = hHandler;
  Helper.F.Blocks[hEntry].ExceptionalSuccs.push_back(Edge);
  Helper.call(hFree, "free", MedVar{}, {temp(0)});
  Helper.ret(hFree, {});
  Helper.ret(hHandler, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "exceptional_free", MedVar{}, {temp(1)}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Helper.F, User.F});
  const Finding *UserLeak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = &F;
  ASSERT_NE(UserLeak, nullptr);
  EXPECT_EQ(UserLeak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ExceptionalUseAfterFreeFailsClosed) {
  FB B("f", 0x100);
  int Allocate = B.block();
  int MayThrow = B.block();
  int Handler = B.block();
  int Exit = B.block();
  B.call(Allocate, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(Allocate, "free", MedVar{}, {temp(1)});
  B.succ(Allocate, MayThrow);
  B.call(MayThrow, "opaque_may_throw", MedVar{}, {});
  B.succ(MayThrow, Exit);
  ExceptionalEdge Edge;
  Edge.BlockId = Handler;
  B.F.Blocks[MayThrow].ExceptionalSuccs.push_back(Edge);
  B.op(Handler, NdOp::LOAD, temp(2), {temp(1)}, 0x480);
  B.ret(Handler, {temp(2)});
  B.ret(Exit, {});

  auto Fs = audit({B.F});
  const Finding *UseAfterFree = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(UseAfterFree, nullptr);
  EXPECT_EQ(UseAfterFree->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(UseAfterFree->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, ExceptionalDoubleFreeFailsClosed) {
  FB B("f", 0x100);
  int Allocate = B.block();
  int MayThrow = B.block();
  int Handler = B.block();
  int Exit = B.block();
  B.call(Allocate, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(Allocate, "free", MedVar{}, {temp(1)});
  B.succ(Allocate, MayThrow);
  B.call(MayThrow, "opaque_may_throw", MedVar{}, {});
  B.succ(MayThrow, Exit);
  ExceptionalEdge Edge;
  Edge.BlockId = Handler;
  B.F.Blocks[MayThrow].ExceptionalSuccs.push_back(Edge);
  B.call(Handler, "free", MedVar{}, {temp(1)});
  B.ret(Handler, {});
  B.ret(Exit, {});

  auto Fs = audit({B.F});
  const Finding *DoubleFree = find(Fs, VulnClass::DoubleFree);
  ASSERT_NE(DoubleFree, nullptr);
  EXPECT_EQ(DoubleFree->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(DoubleFree->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, ExceptionalOnlyLeakSurvivesNormalPathCorroboration) {
  FB User("user", 0x100);
  int Allocate = User.block();
  int MayThrow = User.block();
  int Release = User.block();
  int Handler = User.block();
  User.call(Allocate, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000,
            0x400);
  User.succ(Allocate, MayThrow);
  User.call(MayThrow, "helper", MedVar{}, {}, 0x200, 0x408);
  User.succ(MayThrow, Release);
  ExceptionalEdge MedEdge;
  MedEdge.BlockId = Handler;
  User.F.Blocks[MayThrow].ExceptionalSuccs.push_back(MedEdge);
  User.call(Release, "free", MedVar{}, {temp(1)}, 0x9100, 0x410);
  User.ret(Release, {});
  User.ret(Handler, {});

  FB Helper("helper", 0x200);
  int HelperBlock = Helper.block();
  Helper.ret(HelperBlock, {});

  LowFunc Low;
  Low.Entry = User.F.Entry;
  Low.DecodedInstructionCount = 4;
  Low.LiftedInstructionCount = 4;
  Low.Blocks.resize(4);
  for (int I = 0; I < 4; ++I)
    Low.Blocks[I].Id = I;
  Low.Blocks[Allocate].StartAddr = 0x400;
  Low.Blocks[Allocate].EndAddr = 0x408;
  Low.Blocks[Allocate].Succs = {MayThrow};
  Low.Blocks[Allocate].Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, 0x400));
  Low.Blocks[MayThrow].StartAddr = 0x408;
  Low.Blocks[MayThrow].EndAddr = 0x410;
  Low.Blocks[MayThrow].Preds = {Allocate};
  Low.Blocks[MayThrow].Succs = {Release};
  Low.Blocks[MayThrow].ExceptionalSuccs.push_back(MedEdge);
  Low.Blocks[MayThrow].Ops.push_back(
      lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x200, 8)}, 0x408));
  Low.Blocks[Release].StartAddr = 0x410;
  Low.Blocks[Release].EndAddr = 0x418;
  Low.Blocks[Release].Preds = {MayThrow};
  Low.Blocks[Release].Ops.push_back(
      lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x9100, 8)}, 0x410));
  Low.Blocks[Release].Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}));
  Low.Blocks[Handler].StartAddr = 0x418;
  Low.Blocks[Handler].EndAddr = 0x420;
  ExceptionalEdge LowPred = MedEdge;
  LowPred.BlockId = MayThrow;
  Low.Blocks[Handler].ExceptionalPreds.push_back(LowPred);
  Low.Blocks[Handler].Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{User.F, Helper.F};
  std::vector<LowFunc> LowFuncs{std::move(Low)};
  AnalysisInput In;
  In.Img = &Img;
  In.LowFuncs = &LowFuncs;
  In.MedFuncs = &MedFuncs;
  auto Fs = auditMemory(In, SinkCatalog::defaults(), SafetyBudgets{});

  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, DoubleFreeSequential) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x408);
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::DoubleFree));
}

TEST(AllocLifetime, SiblingFreesAreNotDoubleFree) {
  FB B("f", 0x100);
  int b0 = B.block();
  int b1 = B.block();
  int b2 = B.block();
  int b3 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.succ(b0, b1);
  B.succ(b0, b2);
  B.call(b1, "free", MedVar{}, {temp(1)}, 0x9100, 0x410);
  B.call(b2, "free", MedVar{}, {temp(1)}, 0x9100, 0x420);
  B.succ(b1, b3);
  B.succ(b2, b3);
  B.ret(b3, {});
  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::DoubleFree));
}

TEST(AllocLifetime, RepeatedFreeSiteAcrossLoopBackedgeIsDoubleFree) {
  FB B("f", 0x100);
  int entry = B.block();
  int loop = B.block();
  int exit = B.block();
  B.call(entry, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.succ(entry, loop);
  B.call(loop, "free", MedVar{}, {temp(1)}, 0x9100, 0x408);
  B.succ(loop, loop);
  B.succ(loop, exit);
  B.ret(exit, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::DoubleFree));
}

TEST(AllocLifetime, ReallocationOnLoopBackedgePreventsSameSiteDoubleFree) {
  FB B("f", 0x100);
  int loop = B.block();
  int exit = B.block();
  B.call(loop, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(loop, "free", MedVar{}, {temp(1)}, 0x9100, 0x408);
  B.succ(loop, loop);
  B.succ(loop, exit);
  B.ret(exit, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::DoubleFree));
}

TEST(AllocLifetime, UseAfterFree) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
  // *p = load(p) after free.
  B.op(b0, NdOp::LOAD, temp(2), {temp(1)}, 0x408);
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, RuntimeAdjustedPointerUseAfterFreeFailsClosed) {
  constexpr va_t MallocVA = 0x400;
  constexpr va_t FreeVA = 0x408;
  constexpr va_t LoadVA = 0x410;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, MallocVA);
  B.op(b0, NdOp::INT_ADD, temp(2), {temp(1), temp(9)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, FreeVA);
  B.op(b0, NdOp::LOAD, temp(3), {temp(2)}, LoadVA);
  B.ret(b0, {});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 1;
  LF.LiftedInstructionCount = 1;
  LowBlock LB;
  LB.Id = b0;
  LB.StartAddr = B.F.Entry;
  LB.EndAddr = LoadVA + 8;
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, MallocVA));
  LB.Ops.push_back(lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x9100, 8)}, FreeVA));
  LB.Ops.push_back(
      lowOp(NdOp::LOAD, NdVar::reg(1, 8), {NdVar::reg(2, 8)}, LoadVA));
  LB.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, LoadVA + 4));
  LF.Blocks.push_back(std::move(LB));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.MedFuncs = &MedFuncs;
  In.LowFuncs = &LowFuncs;
  const std::vector<Finding> Findings =
      auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  const Finding *Use = find(Findings, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Use->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, StringDuplicationReadsFreedSource) {
  for (const char *Name : {"strdup", "strndup", "wcsdup", "_wcsdup"}) {
    SCOPED_TRACE(Name);
    FB B("f", 0x100);
    int b0 = B.block();
    B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
    std::vector<MedVar> Args = {temp(1)};
    if (llvm::StringRef(Name) == "strndup")
      Args.push_back(MedVar::makeConst(1, 8));
    B.call(b0, Name, temp(2), std::move(Args), 0x9200, 0x408);
    B.call(b0, "free", MedVar{}, {temp(2)});
    B.ret(b0, {});

    EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
  }
}

TEST(AllocLifetime, ZeroLengthStrndupDoesNotReadFreedSource) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
  B.call(b0, "strndup", temp(2), {temp(1), MedVar::makeConst(0, 8)}, 0x9200,
         0x408);
  B.call(b0, "free", MedVar{}, {temp(2)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, NarrowZeroStrndupLimitDoesNotSuppressPossibleUse) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(Block, "free", MedVar{}, {temp(1)});
  B.call(Block, "strndup", temp(2), {temp(1), MedVar::makeConst(0, 1)});
  B.ret(Block, {});

  const std::vector<Finding> Findings = audit({B.F}, &Img);
  const Finding *Use = find(Findings, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::Low) << Use->Detail;
}

TEST(AllocLifetime, RuntimeLengthStrndupUseAfterFreeFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
  B.call(b0, "strndup", temp(2), {temp(1), temp(8)}, 0x9200, 0x408);
  B.call(b0, "free", MedVar{}, {temp(2)});
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F});
  const Finding *Use = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Use->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, AtomicMemoryUseAfterFree) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
  B.op(b0, NdOp::ATOMIC_ADD, temp(2), {temp(1), MedVar::makeConst(1, 8)},
       0x408);
  B.ret(b0, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, AtomicValueDoesNotDereferenceFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x400);
  B.op(b0, NdOp::ATOMIC_XCHG, temp(2), {MedVar::makeConst(0x5000, 8), temp(1)},
       0x408);
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, ZeroLengthMemcpyDoesNotUseFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "memcpy", temp(2), {temp(1), temp(3), MedVar::makeConst(0, 8)});
  B.ret(b0, {});

  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, NarrowZeroCopyLengthDoesNotSuppressPossibleUse) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(Block, "free", MedVar{}, {temp(1)});
  B.call(Block, "memcpy", temp(2), {temp(3), temp(1), MedVar::makeConst(0, 1)});
  B.ret(Block, {});

  const std::vector<Finding> Findings = audit({B.F}, &Img);
  const Finding *Use = find(Findings, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::Low) << Use->Detail;
}

TEST(AllocLifetime, RelocatedZeroLengthDoesNotSuppressFreedStorageUse) {
  for (const Arch A : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(A));
    const uint16_t PointerSize = (A == Arch::X86 || A == Arch::ARM) ? 4 : 8;
    BinaryImage Img;
    Img.Arch = A;

    FB B("f", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1, PointerSize),
           {MedVar::makeConst(16, PointerSize)});
    B.call(Block, "free", MedVar{}, {temp(1, PointerSize)});
    B.call(Block, "memcpy", temp(2, PointerSize),
           {temp(3, PointerSize), temp(1, PointerSize),
            MedVar::makeConst(0, PointerSize,
                              ConstantAddressProvenance::DataAddress, 0)});
    B.ret(Block, {});

    const std::vector<Finding> Findings = audit({B.F}, &Img);
    const Finding *Use = find(Findings, VulnClass::UseAfterFree);
    ASSERT_NE(Use, nullptr);
    EXPECT_EQ(Use->TheVerdict, Verdict::Unknown);
  }
}

TEST(AllocLifetime, ArmEabiMemoryHelpersHonorZeroLength) {
  for (const char *Name : {"__aeabi_memcpy4", "__aeabi_memmove8",
                           "__aeabi_memset", "__aeabi_memclr"}) {
    for (uint64_t Count : {uint64_t(0), uint64_t(1)}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(Count);
      FB B("f", 0x100);
      int b0 = B.block();
      B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
      B.call(b0, "free", MedVar{}, {temp(1)});
      std::vector<MedVar> Args;
      if (llvm::StringRef(Name).contains("memcpy") ||
          llvm::StringRef(Name).contains("memmove"))
        Args = {temp(1), temp(3), MedVar::makeConst(Count, 8)};
      else if (llvm::StringRef(Name).contains("memset"))
        Args = {temp(1), MedVar::makeConst(Count, 8),
                MedVar::makeConst(0x5a, 8)};
      else
        Args = {temp(1), MedVar::makeConst(Count, 8)};
      B.call(b0, Name, temp(2), std::move(Args));
      B.ret(b0, {});

      EXPECT_EQ(has(audit({B.F}), VulnClass::UseAfterFree), Count != 0);
    }
  }
}

TEST(AllocLifetime, PositiveLengthMemcpyUsesFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "memcpy", temp(2), {temp(1), temp(3), MedVar::makeConst(1, 8)});
  B.ret(b0, {});

  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, RejectedFortifiedCopyDoesNotUseFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "memcpy_chk", temp(2),
         {temp(1), temp(1), MedVar::makeConst(8, 8), MedVar::makeConst(4, 8)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, AcceptedFortifiedCopyUsesFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "memcpy_chk", temp(2),
         {temp(1), temp(1), MedVar::makeConst(4, 8), MedVar::makeConst(8, 8)});
  B.ret(b0, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, NarrowFortifiedCapacityCannotSuppressPossibleUse) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(Block, "free", MedVar{}, {temp(1)});
  B.call(Block, "memcpy_chk", temp(2),
         {temp(3), temp(1), MedVar::makeConst(8, 8), MedVar::makeConst(4, 1)});
  B.ret(Block, {});

  const std::vector<Finding> Findings = audit({B.F}, &Img);
  const Finding *Use = find(Findings, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::Low) << Use->Detail;
}

TEST(AllocLifetime, RejectedFortifiedStringCopyDoesNotUseFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "strncpy_chk", temp(2),
         {temp(1), temp(1), MedVar::makeConst(8, 8), MedVar::makeConst(4, 8)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, AcceptedFortifiedStringCopyUsesFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "strncpy_chk", temp(2),
         {temp(1), temp(1), MedVar::makeConst(4, 8), MedVar::makeConst(8, 8)});
  B.ret(b0, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, ZeroLengthWideCopyDoesNotUseFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "wmemmove", temp(2), {temp(1), temp(3), MedVar::makeConst(0, 8)});
  B.ret(b0, {});

  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, RuntimeLengthMemcpyUseAfterFreeFailsClosed) {
  constexpr va_t MallocVA = 0x400;
  constexpr va_t FreeVA = 0x408;
  constexpr va_t MemcpyVA = 0x410;
  FB B("f", 0x100);
  B.F.Params.push_back(temp(8));
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, MallocVA);
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, FreeVA);
  B.call(b0, "memcpy", temp(2), {temp(1), temp(3), temp(8)}, 0x9200, MemcpyVA);
  B.ret(b0, {});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 1;
  LF.LiftedInstructionCount = 1;
  LowBlock LB;
  LB.Id = b0;
  LB.StartAddr = B.F.Entry;
  LB.EndAddr = MemcpyVA + 8;
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, MallocVA));
  LB.Ops.push_back(lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x9100, 8)}, FreeVA));
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9200, 8)}, MemcpyVA));
  LB.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, MemcpyVA + 4));
  LF.Blocks.push_back(std::move(LB));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.MedFuncs = &MedFuncs;
  In.LowFuncs = &LowFuncs;
  const std::vector<Finding> Fs =
      auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  const Finding *Use = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, ZeroLengthStrncpyDoesNotUseFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "strncpy", temp(2), {temp(1), temp(3), MedVar::makeConst(0, 8)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, ZeroSizeStrlOperationsUseOnlyTheirSource) {
  for (const char *Name : {"strlcpy", "strlcat"}) {
    FB FreedDst("freed_dst", 0x100);
    int d0 = FreedDst.block();
    FreedDst.call(d0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    FreedDst.call(d0, "free", MedVar{}, {temp(1)});
    FreedDst.call(d0, Name, temp(2),
                  {temp(1), temp(3), MedVar::makeConst(0, 8)});
    FreedDst.ret(d0, {});
    EXPECT_FALSE(has(audit({FreedDst.F}), VulnClass::UseAfterFree)) << Name;

    FB FreedSrc("freed_src", 0x200);
    int s0 = FreedSrc.block();
    FreedSrc.call(s0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    FreedSrc.call(s0, "free", MedVar{}, {temp(1)});
    FreedSrc.call(s0, Name, temp(2),
                  {temp(3), temp(1), MedVar::makeConst(0, 8)});
    FreedSrc.ret(s0, {});
    EXPECT_TRUE(has(audit({FreedSrc.F}), VulnClass::UseAfterFree)) << Name;
  }
}

TEST(AllocLifetime, ZeroCountStrncatUsesOnlyItsDestination) {
  FB FreedSrc("freed_src", 0x100);
  int s0 = FreedSrc.block();
  FreedSrc.call(s0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  FreedSrc.call(s0, "free", MedVar{}, {temp(1)});
  FreedSrc.call(s0, "strncat", temp(2),
                {temp(3), temp(1), MedVar::makeConst(0, 8)});
  FreedSrc.ret(s0, {});
  EXPECT_FALSE(has(audit({FreedSrc.F}), VulnClass::UseAfterFree));

  FB FreedDst("freed_dst", 0x200);
  int d0 = FreedDst.block();
  FreedDst.call(d0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  FreedDst.call(d0, "free", MedVar{}, {temp(1)});
  FreedDst.call(d0, "strncat", temp(2),
                {temp(1), temp(3), MedVar::makeConst(0, 8)});
  FreedDst.ret(d0, {});
  EXPECT_TRUE(has(audit({FreedDst.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, ZeroSizeSnprintfUsesOnlyItsFormat) {
  FB FreedDst("freed_dst", 0x100);
  int d0 = FreedDst.block();
  FreedDst.call(d0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  FreedDst.call(d0, "free", MedVar{}, {temp(1)});
  FreedDst.call(d0, "snprintf", temp(2),
                {temp(1), MedVar::makeConst(0, 8), temp(3)});
  FreedDst.ret(d0, {});
  EXPECT_FALSE(has(audit({FreedDst.F}), VulnClass::UseAfterFree));

  FB FreedFormat("freed_format", 0x200);
  int f0 = FreedFormat.block();
  FreedFormat.call(f0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  FreedFormat.call(f0, "free", MedVar{}, {temp(1)});
  FreedFormat.call(f0, "snprintf", temp(2),
                   {temp(3), MedVar::makeConst(0, 8), temp(1)});
  FreedFormat.ret(f0, {});
  EXPECT_TRUE(has(audit({FreedFormat.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, PositiveSizeSnprintfUsesFreedDestination) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "snprintf", temp(2), {temp(1), MedVar::makeConst(1, 8), temp(3)});
  B.ret(b0, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, RejectedFortifiedSnprintfDoesNotUseFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "snprintf_chk", temp(2),
         {temp(1), MedVar::makeConst(8, 8), MedVar::makeConst(2, 4),
          MedVar::makeConst(4, 8), temp(1)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, AcceptedFortifiedSnprintfUsesFreedStorage) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "snprintf_chk", temp(2),
         {temp(1), MedVar::makeConst(4, 8), MedVar::makeConst(2, 4),
          MedVar::makeConst(8, 8), temp(1)});
  B.ret(b0, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, AtomicReadResultPreservesHeapAlias) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), temp(1)});
  B.op(b0, NdOp::ATOMIC_XCHG, temp(2), {temp(10), MedVar::makeConst(0, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.op(b0, NdOp::LOAD, temp(3), {temp(2)});
  B.ret(b0, {});

  EXPECT_TRUE(
      has(audit({B.F}, nullptr, /*StackRegs=*/true), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, UseAfterFreeAcrossLoopBackedge) {
  FB B("f", 0x100);
  int entry = B.block();
  int loop = B.block();
  int exit = B.block();
  B.call(entry, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.succ(entry, loop);
  B.op(loop, NdOp::LOAD, temp(2), {temp(1)}, 0x400);
  B.call(loop, "free", MedVar{}, {temp(1)}, 0x9100, 0x408);
  B.succ(loop, loop);
  B.succ(loop, exit);
  B.ret(exit, {});

  EXPECT_TRUE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, UseBeforeFreeIsClean) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::LOAD, temp(2), {temp(1)}, 0x400); // use first
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x408);
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, FreedPointerUsedAsAllocatorSizeIsNotAUseAfterFree) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "malloc", temp(2), {temp(1)});
  B.call(b0, "free", MedVar{}, {temp(2)});
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}), VulnClass::UseAfterFree));
}

TEST(AllocLifetime, UnknownCallUseOfFreedPointerIsNotDefinite) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.call(b0, "observe_pointer", MedVar{}, {temp(1)}, 0x9200);
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F});
  const Finding *Use = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown);
  EXPECT_NE(Use->Detail.find("may access"), std::string::npos);
}

TEST(AllocLifetime, ZeroLengthInputSourcesDoNotUseFreedOutputBuffer) {
  struct SourceCase {
    const char *Name;
    std::vector<MedVar> Args;
  };
  const auto Buffer = temp(1);
  const std::vector<SourceCase> Cases = {
      {"read", {temp(3), Buffer, MedVar::makeConst(0, 8)}},
      {"pread",
       {temp(3), Buffer, MedVar::makeConst(0, 8), MedVar::makeConst(0, 8)}},
      {"recv",
       {temp(3), Buffer, MedVar::makeConst(0, 8), MedVar::makeConst(0, 8)}},
      {"recvfrom",
       {temp(3), Buffer, MedVar::makeConst(0, 8), MedVar::makeConst(0, 8),
        temp(4), temp(5)}},
      {"fread",
       {Buffer, MedVar::makeConst(0, 8), MedVar::makeConst(4, 8), temp(3)}},
      {"fread",
       {Buffer, MedVar::makeConst(4, 8), MedVar::makeConst(0, 8), temp(3)}},
      {"ReadFile",
       {temp(3), Buffer, MedVar::makeConst(0, 8), temp(4), temp(5)}},
      {"GetEnvironmentVariableA", {temp(3), Buffer, MedVar::makeConst(0, 8)}}};

  for (const SourceCase &C : Cases) {
    SCOPED_TRACE(C.Name);
    FB B("f", 0x100);
    int b0 = B.block();
    B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.call(b0, "free", MedVar{}, {temp(1)});
    B.call(b0, C.Name, temp(2), C.Args);
    B.ret(b0, {});

    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Format = llvm::StringRef(C.Name).starts_with("ReadFile") ||
                         llvm::StringRef(C.Name).starts_with("GetEnvironment")
                     ? BinaryFormat::COFF
                     : BinaryFormat::ELF;
    EXPECT_FALSE(has(audit({B.F}, &Img), VulnClass::UseAfterFree));
  }
}

TEST(AllocLifetime, NarrowZeroInputBoundDoesNotSuppressPossibleUse) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;

  struct SourceCase {
    const char *Name;
    std::vector<MedVar> Args;
  } Cases[] = {
      {"read", {temp(3), temp(1), MedVar::makeConst(0, 1)}},
      {"fread",
       {temp(1), MedVar::makeConst(0, 1), MedVar::makeConst(4, 8), temp(3)}},
  };

  for (const SourceCase &C : Cases) {
    SCOPED_TRACE(C.Name);
    FB B("f", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.call(Block, "free", MedVar{}, {temp(1)});
    B.call(Block, C.Name, temp(2), C.Args);
    B.ret(Block, {});

    const std::vector<Finding> Findings = audit({B.F}, &Img);
    const Finding *Use = find(Findings, VulnClass::UseAfterFree);
    ASSERT_NE(Use, nullptr);
    EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
    EXPECT_EQ(Use->TheConfidence, Confidence::Low) << Use->Detail;
  }
}

TEST(AllocLifetime, Win32SourceCountsUseTheirLowCarrierBits) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;

  struct SourceCase {
    const char *Name;
    std::vector<MedVar> Args;
  } Cases[] = {
      {"_read",
       {temp(3), temp(1), MedVar::makeConst(UINT64_C(0x100000000), 8)}},
      {"ReadFile",
       {temp(3), temp(1), MedVar::makeConst(UINT64_C(0x100000000), 8), temp(4),
        temp(5)}},
      {"GetEnvironmentVariableA",
       {temp(3), temp(1), MedVar::makeConst(UINT64_C(0x100000000), 8)}},
  };

  for (const SourceCase &C : Cases) {
    SCOPED_TRACE(C.Name);
    FB B("f", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.call(Block, "free", MedVar{}, {temp(1)});
    B.call(Block, C.Name, temp(2), C.Args);
    B.ret(Block, {});

    EXPECT_FALSE(has(audit({B.F}, &Img), VulnClass::UseAfterFree));
  }
}

TEST(AllocLifetime, FallibleInputSourceUseRemainsUnknown) {
  constexpr va_t MallocVA = 0x400;
  constexpr va_t FreeVA = 0x408;
  constexpr va_t SourceVA = 0x410;
  struct SourceCase {
    const char *Name;
    std::vector<MedVar> Args;
  };
  for (const SourceCase &C :
       {SourceCase{"read", {temp(3), temp(1), MedVar::makeConst(1, 8)}},
        SourceCase{"fgets", {temp(1), MedVar::makeConst(16, 8), temp(3)}},
        SourceCase{"gets", {temp(1)}}}) {
    SCOPED_TRACE(C.Name);
    FB B("f", 0x100);
    int b0 = B.block();
    B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, MallocVA);
    B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, FreeVA);
    B.call(b0, C.Name, temp(2), C.Args, 0x9200, SourceVA);
    B.ret(b0, {});

    LowFunc LF;
    LF.Entry = B.F.Entry;
    LF.DecodedInstructionCount = 1;
    LF.LiftedInstructionCount = 1;
    LowBlock LB;
    LB.Id = b0;
    LB.StartAddr = B.F.Entry;
    LB.EndAddr = SourceVA + 8;
    LB.Ops.push_back(
        lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, MallocVA));
    LB.Ops.push_back(
        lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x9100, 8)}, FreeVA));
    LB.Ops.push_back(
        lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9200, 8)}, SourceVA));
    LB.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, SourceVA + 4));
    LF.Blocks.push_back(std::move(LB));

    BinaryImage Img;
    Img.Arch = Arch::X64;
    std::vector<MedFunc> MedFuncs{B.F};
    std::vector<LowFunc> LowFuncs{std::move(LF)};
    AnalysisInput In;
    In.Img = &Img;
    In.MedFuncs = &MedFuncs;
    In.LowFuncs = &LowFuncs;
    const std::vector<Finding> Fs =
        auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
    const Finding *Use = find(Fs, VulnClass::UseAfterFree);
    ASSERT_NE(Use, nullptr);
    EXPECT_EQ(Use->TheVerdict, Verdict::Unknown);
    EXPECT_EQ(Use->TheConfidence, Confidence::Low);
    EXPECT_NE(Use->Detail.find("may access"), std::string::npos);
  }
}

TEST(AllocLifetime, StringLengthCallDefinitelyUsesFreedStorage) {
  constexpr va_t MallocVA = 0x400;
  constexpr va_t FreeVA = 0x408;
  constexpr va_t StrlenVA = 0x410;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, MallocVA);
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, FreeVA);
  B.call(b0, "strlen", temp(2), {temp(1)}, 0x9200, StrlenVA);
  B.ret(b0, {});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 1;
  LF.LiftedInstructionCount = 1;
  LowBlock LB;
  LB.Id = b0;
  LB.StartAddr = B.F.Entry;
  LB.EndAddr = StrlenVA + 8;
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, MallocVA));
  LB.Ops.push_back(lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x9100, 8)}, FreeVA));
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9200, 8)}, StrlenVA));
  LB.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, StrlenVA + 4));
  LF.Blocks.push_back(std::move(LB));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.MedFuncs = &MedFuncs;
  In.LowFuncs = &LowFuncs;
  const std::vector<Finding> Fs =
      auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  const Finding *Use = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unsafe) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::High);
  EXPECT_FALSE(Use->Corroboration.empty());
}

TEST(AllocLifetime, ScanfFixedPrefixDefinitelyUsesFreedStorage) {
  constexpr va_t MallocVA = 0x400;
  constexpr va_t FreeVA = 0x408;
  constexpr va_t ScanfVA = 0x410;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, MallocVA);
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, FreeVA);
  B.call(b0, "sscanf", temp(2),
         {temp(1), MedVar::makeConst(0x5000, 8), temp(3)}, 0x9200, ScanfVA);
  B.ret(b0, {});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 1;
  LF.LiftedInstructionCount = 1;
  LowBlock LB;
  LB.Id = b0;
  LB.StartAddr = B.F.Entry;
  LB.EndAddr = ScanfVA + 8;
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9000, 8)}, MallocVA));
  LB.Ops.push_back(lowOp(NdOp::CALL, NdVar{}, {NdVar::cst(0x9100, 8)}, FreeVA));
  LB.Ops.push_back(
      lowOp(NdOp::CALL, NdVar::reg(0, 8), {NdVar::cst(0x9200, 8)}, ScanfVA));
  LB.Ops.push_back(lowOp(NdOp::RETURN, NdVar{}, {}, ScanfVA + 4));
  LF.Blocks.push_back(std::move(LB));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.MedFuncs = &MedFuncs;
  In.LowFuncs = &LowFuncs;
  const std::vector<Finding> Fs =
      auditHeap(In, SinkCatalog::defaults(), SafetyBudgets{});
  const Finding *Use = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unsafe) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::High);
  EXPECT_FALSE(Use->Corroboration.empty());
}

TEST(AllocLifetime, OverwrittenSpillDoesNotRemainAHeapAlias) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), temp(1)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0, 8)});
  B.op(b0, NdOp::LOAD, temp(2), {temp(10)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.op(b0, NdOp::LOAD, temp(3), {temp(2)});
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, DeepUnknownFrameWriteInvalidatesAHeapSpill) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), temp(1)});

  MedVar DeepAddress = temp(10);
  for (int I = 0; I < 70; ++I) {
    const MedVar Next = temp(100 + I);
    B.op(b0, NdOp::COPY, Next, {DeepAddress});
    DeepAddress = Next;
  }
  B.op(b0, NdOp::STORE, MedVar{}, {DeepAddress, MedVar::makeConst(0, 8)});
  B.op(b0, NdOp::LOAD, temp(2), {temp(10)});
  B.call(b0, "free", MedVar{}, {temp(1)});
  B.op(b0, NdOp::LOAD, temp(3), {temp(2)});
  B.ret(b0, {});

  const auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, UninitializedLocalStackLoadIsReported) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::LOAD, temp(11), {temp(10)}, 0x408);
  B.ret(b0, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->FuncEntry, 0x100u);
  EXPECT_EQ(Read->CallVA, 0x408u);
}

TEST(AllocLifetime, DirectReadProofRequiresSameAddressAndFullConstantStore) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const MedVar Address = mkReg(0x38, 0);
  auto check = [&](const char *Case, MedVar Dest, MedVar Value,
                   NdMemoryAddressSpace Space, NdMemoryOrdering Order,
                   bool Expected) {
    SCOPED_TRACE(Case);
    FB B("read_field", 0x100);
    const int Block = B.block();
    B.op(Block, NdOp::STORE, MedVar{}, {Dest, Value});
    B.F.Blocks[Block].Ops.back().MemoryAddressSpace = Space;
    B.F.Blocks[Block].Ops.back().MemoryOrdering = Order;
    B.op(Block, NdOp::LOAD, temp(10, 4), {Address}, 0x104);
    B.ret(Block, {temp(10, 4)});
    DirectReadInitialization Reads;
    const auto Fs = audit({B.F}, &Img, true, true, nullptr, &Reads);
    EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
    EXPECT_EQ(Reads.PrecedingConstantStore, Expected ? 1u : 0u);
    EXPECT_EQ(Reads.OutsideOrUnresolved, Expected ? 0u : 1u);
    EXPECT_EQ(Reads.LocalStack, 0u);
  };
  const auto Space = NdMemoryAddressSpace::Default;
  const auto Order = NdMemoryOrdering::None;
  const MedVar Word = MedVar::makeConst(7, 4);
  check("exact", Address, Word, Space, Order, true);
  check("wider", Address, MedVar::makeConst(7, 8), Space, Order, true);
  check("partial", Address, MedVar::makeConst(7, 1), Space, Order, false);
  check("unspecified", Address, MedVar::makeUnspecified(4, Img.Arch), Space,
        Order, false);
  check("different SSA version", mkReg(Address.RegOff, 1), Word, Space, Order,
        false);
  MedVar OtherView = Address;
  OtherView.RegOff += 8;
  check("different register occurrence", OtherView, Word, Space, Order, false);
  check("different address space", Address, Word, NdMemoryAddressSpace::X86GS,
        Order, false);
  check("ordered access", Address, Word, Space, NdMemoryOrdering::Release,
        false);
}

TEST(AllocLifetime, DirectReadStoreMustPrecedeLoadInSameBlock) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("read_field", 0x100);
  const int Entry = B.block();
  const int Next = B.block();
  B.succ(Entry, Next);
  const MedVar Address = mkReg(0x38, 0);
  B.op(Entry, NdOp::LOAD, temp(10, 4), {Address});
  B.op(Entry, NdOp::STORE, MedVar{}, {Address, MedVar::makeConst(7, 4)});
  B.op(Next, NdOp::LOAD, temp(11, 4), {Address});
  B.ret(Next, {temp(11, 4)});
  DirectReadInitialization Reads;
  audit({B.F}, &Img, true, true, nullptr, &Reads);
  EXPECT_EQ(Reads.PrecedingConstantStore, 0u);
  EXPECT_EQ(Reads.OutsideOrUnresolved, 2u);
}

TEST(AllocLifetime, DirectReadUsesEntireLocalByteRange) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("read_field", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::INT_SUB, temp(10),
       {mkReg(kSP, 0), MedVar::makeConst(8, 8)});
  B.op(Block, NdOp::INT_ADD, temp(11), {temp(10), MedVar::makeConst(3, 8)});
  B.op(Block, NdOp::INT_ADD, temp(12), {temp(10), MedVar::makeConst(7, 8)});
  B.op(Block, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(7, 8)});
  B.op(Block, NdOp::LOAD, temp(13, 4), {temp(11)}, 0x108);
  B.op(Block, NdOp::LOAD, temp(14, 4), {temp(12)}, 0x10c);
  B.call(Block, "memcpy", temp(15),
         {temp(16), temp(12), MedVar::makeConst(4, 8)}, 0x9000, 0x110);
  B.ret(Block, {temp(14, 4)});
  DirectReadInitialization Reads;
  const auto Fs = audit({B.F}, &Img, true, true, nullptr, &Reads);
  EXPECT_EQ(Reads.PrecedingConstantStore, 1u);
  EXPECT_EQ(Reads.LocalStack, 0u);
  EXPECT_EQ(Reads.OutsideOrUnresolved, 1u);
  EXPECT_EQ(count(Fs, VulnClass::UninitializedRead), 2u);
  for (const auto &F : Fs) {
    if (F.Class != VulnClass::UninitializedRead)
      continue;
    EXPECT_TRUE(F.CallVA == 0x10c || F.CallVA == 0x110);
    EXPECT_EQ(F.TheVerdict, Verdict::Unknown) << F.Detail;
    EXPECT_NE(F.Detail.find("caller-owned"), std::string::npos);
  }
}

TEST(AllocLifetime, IndexedReadRequiresAllPossibleBytesWithinTheWrite) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const MedVar Base = mkReg(0x38, 0), Index = mkReg(0x30, 0);
  auto check = [&](const char *Case, NdOp Direction, int Bias, NdOp Bound,
                   MedVar Mask, unsigned ReadBytes, bool Expected) {
    SCOPED_TRACE(Case);
    FB B("lookup", 0x100);
    const int Block = B.block();
    B.op(Block, NdOp::STORE, MedVar{}, {Base, MedVar::makeConst(7, 4)});
    B.op(Block, NdOp::INT_ADD, temp(20), {Base, MedVar::makeConst(Bias, 8)});
    B.op(Block, Bound, temp(21, Mask.Size),
         {mkReg(Index.RegOff, 0, Mask.Size), Mask});
    B.op(Block, NdOp::INT_ZEXT, temp(22), {temp(21, Mask.Size)});
    B.op(Block, Direction, temp(23), {temp(20), temp(22)});
    B.op(Block, NdOp::LOAD, temp(24, ReadBytes), {temp(23)}, 0x108);
    B.op(Block, NdOp::INT_ZEXT, temp(25), {temp(24, ReadBytes)});
    B.ret(Block, {temp(25)});
    DirectReadInitialization Reads;
    audit({B.F}, &Img, true, true, nullptr, &Reads);
    EXPECT_EQ(Reads.BoundedIndexStore, Expected ? 1u : 0u);
    EXPECT_EQ(Reads.Indexed.ReturnedValue, Expected ? 1u : 0u);
    EXPECT_EQ(Reads.Indexed.WriteUnknown, Expected ? 0u : 1u);
    EXPECT_EQ(Reads.Indexed.OutputUnknown, 0u);
  };
  const auto Mask = MedVar::makeConst(3, 8);
  check("bounded byte", NdOp::INT_ADD, 0, NdOp::INT_AND, Mask, 1, true);
  check("last word crosses store", NdOp::INT_ADD, 0, NdOp::INT_AND, Mask, 2,
        false);
  check("backward", NdOp::INT_SUB, 3, NdOp::INT_AND, Mask, 1, true);
  check("before begin", NdOp::INT_SUB, 2, NdOp::INT_AND, Mask, 1, false);
  check("negative index", NdOp::INT_ADD, 4, NdOp::INT_OR,
        MedVar::makeConst(-4, 8), 1, true);
  check("negative word was zero extended", NdOp::INT_ADD, 4, NdOp::INT_OR,
        MedVar::makeConst(-4, 4), 1, false);
  check("address-valued mask", NdOp::INT_ADD, 0, NdOp::INT_AND,
        MedVar::makeConst(3, 8, ConstantAddressProvenance::DataAddress), 1,
        false);
}

TEST(AllocLifetime, IndexedAddressSurvivesWidthChangesOnlyAsAnUnknown) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const auto Base = mkReg(0x38, 0);
  FB B("narrow_address", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::STORE, MedVar{}, {Base, MedVar::makeConst(7, 4)});
  B.op(Block, NdOp::INT_AND, temp(10),
       {mkReg(0x30, 0), MedVar::makeConst(3, 8)});
  B.op(Block, NdOp::INT_ADD, temp(11), {Base, temp(10)});
  B.op(Block, NdOp::SUBBYTES, temp(12, 4), {temp(11), MedVar::makeConst(0, 4)});
  B.op(Block, NdOp::INT_SEXT, temp(13), {temp(12, 4)});
  B.op(Block, NdOp::LOAD, temp(14, 1), {temp(13)}, 0x108);
  B.ret(Block, {temp(14, 1)});
  DirectReadInitialization Reads;
  audit({B.F}, &Img, true, true, nullptr, &Reads);
  EXPECT_EQ(Reads.Indexed.WriteUnknown, 1u);
  EXPECT_EQ(Reads.Indexed.ReturnedValue, 0u);
  EXPECT_EQ(Reads.BoundedIndexStore, 0u);
}

TEST(AllocLifetime, IndexedWriteRequiresAnUninterruptedMatchingAddress) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  for (unsigned Case = 0; Case < 4; ++Case) {
    SCOPED_TRACE(Case);
    FB B("read_field", 0x100);
    const int Entry = B.block();
    MedVar Base = mkReg(0x38, 0);
    B.op(Entry, NdOp::STORE, MedVar{}, {Base, MedVar::makeConst(7, 4)});
    int Block = Entry;
    if (Case == 0)
      B.call(Entry, "callback", temp(25), {});
    if (Case == 1)
      B.op(Entry, NdOp::STORE, MedVar{}, {mkReg(0x10, 0), temp(26, 1)});
    if (Case == 2) {
      Block = B.block();
      B.succ(Entry, Block);
    }
    if (Case == 3)
      Base.RegOff += 8; // Same id/version, different physical register view.
    B.op(Block, NdOp::INT_AND, temp(10),
         {mkReg(0x30, 0), MedVar::makeConst(3, 8)});
    B.op(Block, NdOp::INT_ADD, temp(11), {Base, temp(10)});
    B.op(Block, NdOp::LOAD, temp(12, 1), {temp(11)}, 0x108);
    B.ret(Block, {temp(12, 1)});
    DirectReadInitialization Reads;
    audit({B.F}, &Img, true, true, nullptr, &Reads);
    EXPECT_EQ(Reads.Indexed.WriteUnknown, 1u);
    EXPECT_EQ(Reads.Indexed.ReturnedValue, 0u);
    EXPECT_EQ(Reads.BoundedIndexStore, 0u);
  }
}

TEST(AllocLifetime, IndexedReadCombinesOnlyCoveredBytes) {
  const auto Base = mkReg(0x38, 0);
  BinaryImage Img;
  Img.Arch = Arch::X64;
  for (unsigned Count : {3u, 4u}) {
    FB B("lookup", 0x100);
    int Block = B.block();
    // The middle bytes arrive first in the backward walk. Dropping offset
    // one leaves a hole even though both endpoints are initialized.
    constexpr unsigned Offsets[] = {1, 3, 0, 2};
    for (unsigned I = 4 - Count; I < 4; ++I) {
      B.op(Block, NdOp::INT_ADD, temp(10 + I),
           {Base, MedVar::makeConst(Offsets[I], 8)});
      B.op(Block, NdOp::STORE, {}, {temp(10 + I), MedVar::makeConst(42, 1)});
    }
    B.op(Block, NdOp::INT_AND, temp(20),
         {mkReg(0x30, 0), MedVar::makeConst(3, 8)});
    B.op(Block, NdOp::INT_ADD, temp(21), {Base, temp(20)});
    B.op(Block, NdOp::LOAD, temp(22, 1), {temp(21)});
    B.ret(Block, {temp(22, 1)});
    DirectReadInitialization Reads;
    audit({B.F}, &Img, true, true, nullptr, &Reads);
    EXPECT_EQ(Reads.Indexed.ReturnedValue, unsigned(Count == 4));
    EXPECT_EQ(Reads.Indexed.WriteUnknown, unsigned(Count == 3));
  }
}

TEST(AllocLifetime, IndexedCallWithoutACalleeStillHasAnUnknownObservation) {
  for (Arch A : {Arch::PPC32, Arch::RISCV32D, Arch::RISCV64D}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    Img.Format = BinaryFormat::ELF;
    const auto &TRI = getTargetRegInfo(A);
    const auto Regs = TRI.integerParamRegs(BinaryFormat::ELF);
    const auto W = TRI.FullRegWidth;
    const auto Base = mkReg(Regs[0], 0, W), Index = mkReg(Regs[1], 0, W);
    const auto Count = MedVar::makeConst(1, W);
    FB B("wrapper", 0x100);
    const int Entry = B.block();
    B.op(Entry, NdOp::INT_AND, temp(20, W), {Index, MedVar::makeConst(3, W)});
    B.op(Entry, NdOp::INT_ADD, temp(21, W), {Base, temp(20, W)});
    B.op(Entry, NdOp::COPY, mkReg(Regs[0], 1, W), {Base});
    B.op(Entry, NdOp::COPY, mkReg(Regs[1], 1, W), {temp(21, W)});
    B.op(Entry, NdOp::COPY, mkReg(Regs[2], 1, W), {Count});
    B.call(Entry, "external", temp(22, W), {Base, temp(21, W), Count}, 0x9000,
           0x118);
    B.ret(Entry, {temp(22, W)});
    std::vector<MedFunc> Med{B.F};
    std::vector<LowFunc> Low(1);
    Low.front().Entry = B.F.Entry;
    AnalysisInput In;
    In.Img = &Img;
    In.MedFuncs = &Med;
    In.LowFuncs = &Low;
    In.StackRegsKnown = true;
    In.StackPointerReg = TRI.StackPointer;
    DirectReadInitialization Reads;
    auditMemory(In, SinkCatalog::defaults(), {}, nullptr, Reads);
    ASSERT_EQ(Reads.Indexed.CallSites.size(), 1u);
    const auto &Site = Reads.Indexed.CallSites.front();
    EXPECT_EQ(Site.Call, 0x118u);
    EXPECT_FALSE(Site.WrittenBeforeRead);
    EXPECT_FALSE(Site.ReturnedStorage);
    EXPECT_TRUE(Site.Context.Bodies.empty());
    EXPECT_EQ(Reads.Indexed.WriteUnknown, 1u);
  }
}

TEST(AllocLifetime, IndexedReturnRequiresAnEstablishedDataCarrier) {
  BinaryImage Img;
  Img.Arch = Arch::PPC32;
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const auto Base = mkReg(TRI.IntReturnReg, 0, 4);
  FB B("incoming_buffer", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::COPY, Base, {Base}); // ABI argument on entry.
  B.op(Block, NdOp::STORE, {}, {Base, MedVar::makeConst(7, 4)});
  B.op(Block, NdOp::INT_AND, temp(20, 4),
       {mkReg(TRI.IntParamRegs[1], 0, 4), MedVar::makeConst(3, 4)});
  B.op(Block, NdOp::INT_ADD, temp(21, 4), {Base, temp(20, 4)});
  B.op(Block, NdOp::LOAD, temp(22, 1), {temp(21, 4)});
  B.op(Block, NdOp::STORE, {}, {Base, temp(22, 1)});
  B.ret(Block, {mkReg(TRI.LinkRegister, 0, 4)});
  DirectReadInitialization Reads;
  audit({B.F}, &Img, true, true, nullptr, &Reads);
  EXPECT_EQ(Reads.BoundedIndexStore, 1u);
  EXPECT_EQ(Reads.Indexed.ReturnedStorage, 0u);
  EXPECT_EQ(Reads.Indexed.OutputUnknown, 1u);
}

TEST(AllocLifetime, IndexedN32RequiresAllLanesAndCanonicalReturnedPointer) {
  enum Case {
    Complete,
    MissingHalf,
    WrongEnd,
    UnknownBytes,
    WideReturn,
    NoProcess,
    KernelMapping,
    ForeignOS
  };
  for (const Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    for (const auto C : {Complete, MissingHalf, WrongEnd, UnknownBytes,
                         WideReturn, NoProcess, KernelMapping, ForeignOS}) {
      SCOPED_TRACE(::testing::Message() << int(A) << " case " << C);
      BinaryImage Img;
      Img.Arch = A;
      Img.Format = BinaryFormat::ELF;
      auto &Meta = Img.ELFMetadata.emplace();
      Meta.Type = llvm::ELF::ET_EXEC;
      Meta.OSABI = C == ForeignOS ? llvm::ELF::ELFOSABI_FREEBSD
                                  : llvm::ELF::ELFOSABI_NONE;
      Meta.ProgramHeaders.push_back(
          {.Type = llvm::ELF::PT_LOAD,
           .VirtualAddress = C == KernelMapping ? 0x80000000ULL : 0x10000ULL,
           .MemorySize = 4096});
      if (C != NoProcess)
        Meta.ProgramHeaders.push_back({.Type = llvm::ELF::PT_GNU_STACK});
      const auto &TRI = getTargetRegInfo(A);
      const auto Base = mkReg(TRI.IntParamRegs[0], 0);
      const auto Index = mkReg(TRI.IntParamRegs[1], 0, 4);
      FB B("append", 0x100);
      const int Block = B.block();
      auto constant = [](uint64_t Value, uint16_t Size) {
        return MedVar::makeConst(Value, Size);
      };
      B.op(Block, NdOp::SUBBYTES, temp(20, 4), {Base, constant(0, 4)});
      B.op(Block, NdOp::INT_SEXT, temp(21), {temp(20, 4)});
      B.op(Block, NdOp::INT_ADD, temp(22),
           {temp(21), constant(C == WrongEnd ? 2 : 3, 8)});
      auto partial = [&](Intrinsic Id, MedVar Address, MedVar Source) {
        B.op(Block, NdOp::INTRINSIC, {},
             {constant(uint64_t(Id), 2), Address, Source});
      };
      const bool Little = archLittleEndian(A);
      partial(Intrinsic::MIPSSwl, Little ? temp(22) : temp(21),
              constant(17, 4));
      if (C != MissingHalf)
        partial(Intrinsic::MIPSSwr, Little ? temp(21) : temp(22),
                C == UnknownBytes ? Index : constant(34, 4));
      B.op(Block, NdOp::INT_AND, temp(23, 4), {Index, constant(3, 4)});
      B.op(Block, NdOp::INT_ADD, temp(24, 4), {temp(20, 4), temp(23, 4)});
      B.op(Block, NdOp::INT_SEXT, temp(25), {temp(24, 4)});
      B.op(Block, NdOp::LOAD, temp(26, 1), {temp(25)});
      B.op(Block, NdOp::INT_ADD, temp(27), {temp(21), constant(4, 8)});
      B.op(Block, NdOp::STORE, {}, {temp(27), temp(26, 1)});
      B.op(Block, NdOp::INT_ADD, temp(28, 4), {temp(20, 4), constant(4, 4)});
      // A wide value with identical low bits cannot authenticate the result.
      if (C == WideReturn)
        B.op(Block, NdOp::INT_ADD, temp(29), {Base, constant(4, 8)});
      else
        B.op(Block, NdOp::INT_SEXT, temp(29), {temp(28, 4)});
      B.op(Block, NdOp::COPY, mkReg(TRI.IntReturnReg, 1), {temp(29)});
      B.ret(Block, {mkReg(TRI.LinkRegister, 0)});
      DirectReadInitialization Reads;
      audit({B.F}, &Img, true, true, nullptr, &Reads);
      EXPECT_EQ(Reads.Indexed.ReturnedStorage, unsigned(C == Complete));
      EXPECT_EQ(Reads.Indexed.OutputUnknown, unsigned(C == WideReturn));
      EXPECT_EQ(Reads.Indexed.WriteUnknown,
                unsigned(C != Complete && C != WideReturn));
    }
  }
}

TEST(AllocLifetime, IndexedOutputDistinguishesFinalValueAndUncertainty) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  enum class Result {
    Returned,
    Stored,
    Replaced,
    Partial,
    IndexedDestination,
    Conflict,
    OtherPointer,
    Barrier,
    Constant
  };
  for (auto Case :
       {Result::Returned, Result::Stored, Result::Replaced, Result::Partial,
        Result::OtherPointer, Result::IndexedDestination, Result::Conflict,
        Result::Barrier, Result::Constant}) {
    SCOPED_TRACE(static_cast<int>(Case));
    FB B("select_word", 0x100);
    const int Block = B.block();
    const auto Base = mkReg(0x38, 0);
    auto Output = mkReg(0x10, 0);
    B.op(Block, NdOp::STORE, MedVar{}, {Base, MedVar::makeConst(7, 8)});
    B.op(Block, NdOp::INT_AND, temp(10),
         {mkReg(0x30, 0), MedVar::makeConst(3, 8)});
    B.op(Block, NdOp::INT_ADD, temp(11), {Base, temp(10)});
    B.op(Block, NdOp::LOAD, temp(12, 2), {temp(11)}, 0x108);
    if (Case == Result::IndexedDestination) {
      B.op(Block, NdOp::INT_ZEXT, temp(16), {temp(12, 2)});
      B.op(Block, NdOp::INT_ADD, temp(17), {Output, temp(16)});
      Output = temp(17);
    }
    MedVar Ret = Output;
    if (Case == Result::Returned || Case == Result::Conflict) {
      B.op(Block, NdOp::INT_ZEXT, temp(13), {temp(12, 2)});
      Ret = temp(13);
    } else if (Case == Result::Constant) {
      Ret = MedVar::makeConst(7, 4);
    } else {
      B.op(Block, NdOp::STORE, MedVar{}, {Output, temp(12, 2)});
      if (Case == Result::Replaced || Case == Result::Partial ||
          Case == Result::IndexedDestination)
        B.op(Block, NdOp::STORE, MedVar{},
             {Output, MedVar::makeConst(1, Case == Result::Partial ? 1 : 2)});
      if (Case == Result::OtherPointer)
        Ret = Base;
      if (Case == Result::Barrier)
        B.call(Block, "callback", temp(18), {});
    }
    B.ret(Block, {Ret});
    TypedFunctionDebug Debug(B.F.Entry, B.F.Name, {}, NdType::makeVoid());
    if (Case == Result::Conflict)
      B.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsValue;
    DirectReadInitialization Reads;
    audit({B.F}, &Img, true, true, Case == Result::Conflict ? &Debug : nullptr,
          &Reads);
    EXPECT_EQ(Reads.BoundedIndexStore, 1u);
    EXPECT_EQ(Reads.Indexed.ReturnedValue, unsigned(Case == Result::Returned));
    EXPECT_EQ(Reads.Indexed.ReturnedStorage, unsigned(Case == Result::Stored));
    EXPECT_EQ(Reads.Indexed.NoOutput,
              unsigned(Case == Result::Replaced || Case == Result::Constant));
    EXPECT_EQ(Reads.Indexed.OutputUnknown,
              unsigned(Case == Result::Partial ||
                       Case == Result::OtherPointer ||
                       Case == Result::IndexedDestination ||
                       Case == Result::Conflict || Case == Result::Barrier));
  }
}

TEST(AllocLifetime, NarrowStackLoadAddressFailsClosed) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(Block, NdOp::LOAD, temp(11), {temp(10, 1)}, 0x408);
  B.ret(Block, {temp(11)});

  const std::vector<Finding> Findings =
      audit({B.F}, &Img, /*StackRegs=*/true, /*IncludeStackReads=*/true);
  const Finding *Read = find(Findings, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown) << Read->Detail;
  EXPECT_EQ(Read->TheConfidence, Confidence::Low) << Read->Detail;
  EXPECT_EQ(Read->Detail,
            "memory address has incompatible target pointer width");
}

TEST(AllocLifetime, RelocatedZeroCannotInitializeAStackSlot) {
  FB B("f", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1),
        MedVar::makeConst(0, 8, ConstantAddressProvenance::DataAddress, 0)});
  B.op(Block, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(7, 8)});
  B.op(Block, NdOp::LOAD, temp(11), {mkReg(kSP, 1)}, 0x408);
  B.ret(Block, {temp(11)});

  const std::vector<Finding> Findings =
      audit({B.F}, nullptr, /*StackRegs=*/true,
            /*IncludeStackReads=*/true);
  const Finding *Read = find(Findings, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, UninitializedLocalStackLoadSurvivesPointerSpill) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x40, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::INT_ADD, temp(11),
       {mkReg(kSP, 1), MedVar::makeConst(0x28, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(11), temp(10)});
  B.op(b0, NdOp::LOAD, temp(12), {temp(11)});
  B.op(b0, NdOp::COPY, temp(13), {temp(12)});
  B.op(b0, NdOp::LOAD, temp(14), {temp(13)}, 0x408);
  B.ret(b0, {temp(14)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->CallVA, 0x408u);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, InitializedLocalStackLoadSurvivesPointerSpill) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x40, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});
  B.op(b0, NdOp::INT_ADD, temp(11),
       {mkReg(kSP, 1), MedVar::makeConst(0x28, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(11), temp(10)});
  B.op(b0, NdOp::LOAD, temp(12), {temp(11)});
  B.op(b0, NdOp::COPY, temp(13), {temp(12)});
  B.op(b0, NdOp::LOAD, temp(14), {temp(13)}, 0x408);
  B.ret(b0, {temp(14)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, UninitializedLocalStackMemcpySourceIsReported) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(10), MedVar::makeConst(8, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->Name, "memcpy");
  EXPECT_EQ(Read->CallVA, 0x408u);
}

TEST(AllocLifetime, NarrowStackCopySourceFailsClosed) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(Block, "memcpy", temp(11),
         {temp(12), temp(10, 1), MedVar::makeConst(8, 8)}, 0x9000, 0x408);
  B.ret(Block, {});

  const std::vector<Finding> Findings =
      audit({B.F}, &Img, /*StackRegs=*/true, /*IncludeStackReads=*/true);
  const Finding *Read = find(Findings, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown) << Read->Detail;
  EXPECT_EQ(Read->TheConfidence, Confidence::Low) << Read->Detail;
  EXPECT_EQ(Read->Detail, "call source pointer has incompatible target width");
}

TEST(AllocLifetime, StringDuplicationReadsUninitializedStackSource) {
  for (const char *Name : {"strdup", "strndup", "wcsdup", "_wcsdup"}) {
    SCOPED_TRACE(Name);
    FB B("f", 0x100);
    int b0 = B.block();
    B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
         {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
    B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
    std::vector<MedVar> Args = {temp(10)};
    if (llvm::StringRef(Name) == "strndup")
      Args.push_back(MedVar::makeConst(1, 8));
    B.call(b0, Name, temp(11), std::move(Args), 0x9000, 0x408);
    B.ret(b0, {});

    const std::vector<Finding> Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                                          /*IncludeStackReads=*/true);
    const Finding *Read = find(Fs, VulnClass::UninitializedRead);
    ASSERT_NE(Read, nullptr);
    EXPECT_EQ(Read->CallVA, 0x408u);
  }
}

TEST(AllocLifetime, WideStringDuplicationReadsPlatformSizedElement) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Img;
    Img.Format = Format;

    FB B("f", 0x100);
    int b0 = B.block();
    B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
         {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
    B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
    // A two-byte zero is a complete Windows wchar_t but only half of the
    // first wchar_t on the ELF and Mach-O ABIs.
    B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0, 2)});
    B.call(b0, Format == BinaryFormat::COFF ? "_wcsdup" : "wcsdup", temp(11),
           {temp(10)}, 0x9000, 0x408);
    B.ret(b0, {});

    const bool HasRead = has(audit({B.F}, &Img, /*StackRegs=*/true,
                                   /*IncludeStackReads=*/true),
                             VulnClass::UninitializedRead);
    EXPECT_EQ(HasRead, Format != BinaryFormat::COFF);
  }
}

TEST(AllocLifetime, ZeroLengthStrndupDoesNotReadUninitializedStackSource) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "strndup", temp(11), {temp(10), MedVar::makeConst(0, 8)}, 0x9000,
         0x408);
  B.ret(b0, {});

  EXPECT_FALSE(has(audit({B.F}, nullptr, /*StackRegs=*/true,
                         /*IncludeStackReads=*/true),
                   VulnClass::UninitializedRead));
}

TEST(AllocLifetime, RuntimeLengthStrndupStackReadFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "strndup", temp(11), {temp(10), temp(8)}, 0x9000, 0x408);
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                                        /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Read->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, InitializedLocalStackMemcpySourceIsClean) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(10), MedVar::makeConst(8, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, ZeroLengthMemcpyDoesNotReadUninitializedSource) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(10), MedVar::makeConst(0, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, NarrowZeroLengthDoesNotSuppressPossibleStackRead) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(Block, "memcpy", temp(11),
         {temp(12), temp(10), MedVar::makeConst(0, 1)}, 0x9000, 0x408);
  B.ret(Block, {});

  const std::vector<Finding> Findings =
      audit({B.F}, &Img, /*StackRegs=*/true, /*IncludeStackReads=*/true);
  const Finding *Read = find(Findings, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown) << Read->Detail;
  EXPECT_EQ(Read->TheConfidence, Confidence::Low) << Read->Detail;
  EXPECT_TRUE(Read->Corroboration.empty()) << Read->Corroboration;
}

TEST(AllocLifetime, RejectedFortifiedCopyDoesNotReadUninitializedSource) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "memcpy_chk", temp(11),
         {temp(12), temp(10), MedVar::makeConst(8, 8), MedVar::makeConst(4, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, AcceptedFortifiedCopyReadsUninitializedSource) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "memcpy_chk", temp(11),
         {temp(12), temp(10), MedVar::makeConst(4, 8), MedVar::makeConst(8, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_TRUE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, NarrowFortifiedCapacityMakesStackReadConditional) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB B("f", 0x100);
  const int Block = B.block();
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(Block, "memcpy_chk", temp(11),
         {temp(12), temp(10), MedVar::makeConst(8, 8), MedVar::makeConst(4, 1)},
         0x9000, 0x408);
  B.ret(Block, {});

  const std::vector<Finding> Findings =
      audit({B.F}, &Img, /*StackRegs=*/true, /*IncludeStackReads=*/true);
  const Finding *Read = find(Findings, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown) << Read->Detail;
  EXPECT_EQ(Read->TheConfidence, Confidence::Low) << Read->Detail;
  EXPECT_TRUE(Read->Corroboration.empty()) << Read->Corroboration;
  EXPECT_NE(Read->Detail.find("may read"), std::string::npos) << Read->Detail;
}

TEST(AllocLifetime, WideCopyReadsPlatformSizedElements) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    BinaryImage Img;
    Img.Format = Format;

    FB B("f", 0x100);
    int b0 = B.block();
    B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
         {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
    B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
    B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 4)});
    B.call(b0, "wmemcpy", temp(11),
           {temp(12), temp(10), MedVar::makeConst(4, 8)}, 0x9000, 0x408);
    B.ret(b0, {});

    auto Fs = audit({B.F}, &Img, /*StackRegs=*/true,
                    /*IncludeStackReads=*/true);
    const Finding *Read = find(Fs, VulnClass::UninitializedRead);
    ASSERT_NE(Read, nullptr) << static_cast<int>(Format);
    EXPECT_EQ(Read->TheVerdict, Verdict::Unknown) << static_cast<int>(Format);
  }
}

TEST(AllocLifetime, BoundedStringCopyIsNotTreatedAsAnExactMemoryRead) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0, 1)});
  B.call(b0, "strncpy", temp(11), {temp(12), temp(10), MedVar::makeConst(8, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, RuntimeLengthStackMemcpyReadFailsClosed) {
  FB B("f", 0x100);
  B.F.Params.push_back(temp(20));
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(10), temp(20)}, 0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Read->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, RuntimeLengthPastInitializedPrefixFailsClosed) {
  FB B("f", 0x100);
  B.F.Params.push_back(temp(20));
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x12, 1)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(10), temp(20)}, 0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Read->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, OverflowingWideCopyLengthFailsClosed) {
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;

  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x12, 1)});
  B.call(b0, "wmemcpy", temp(11),
         {temp(12), temp(10), MedVar::makeConst(0x4000000000000000ULL, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, &Img, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Read->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, RuntimeLengthStackMemcpyReadSurvivesPointerSpill) {
  FB B("f", 0x100);
  B.F.Params.push_back(temp(20));
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x40, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::INT_ADD, temp(13),
       {mkReg(kSP, 1), MedVar::makeConst(0x28, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(13), temp(10)});
  B.op(b0, NdOp::LOAD, temp(14), {temp(13)});
  B.op(b0, NdOp::COPY, temp(15), {temp(14)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(15), temp(20)}, 0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, InitializedStackMemcpyReadSurvivesPointerSpill) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x40, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});
  B.op(b0, NdOp::INT_ADD, temp(13),
       {mkReg(kSP, 1), MedVar::makeConst(0x28, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(13), temp(10)});
  B.op(b0, NdOp::LOAD, temp(14), {temp(13)});
  B.op(b0, NdOp::COPY, temp(15), {temp(14)});
  B.call(b0, "memcpy", temp(11), {temp(12), temp(15), MedVar::makeConst(8, 8)},
         0x9000, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, UninitializedLocalStackAtomicReadIsReported) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::ATOMIC_CMPXCHG, temp(11),
       {temp(10), MedVar::makeConst(0, 8), MedVar::makeConst(1, 8)}, 0x408);
  B.ret(b0, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->CallVA, 0x408u);
}

TEST(AllocLifetime, UninitializedLocalStackAtomicReadSurvivesPointerSpill) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x40, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::INT_ADD, temp(11),
       {mkReg(kSP, 1), MedVar::makeConst(0x28, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(11), temp(10)});
  B.op(b0, NdOp::LOAD, temp(12), {temp(11)});
  B.op(b0, NdOp::ATOMIC_CMPXCHG, temp(13),
       {temp(12), MedVar::makeConst(0, 8), MedVar::makeConst(1, 8)}, 0x408);
  B.ret(b0, {temp(13)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->CallVA, 0x408u);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, InitializedLocalStackAtomicReadIsClean) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});
  B.op(b0, NdOp::ATOMIC_ADD, temp(11), {temp(10), MedVar::makeConst(1, 8)},
       0x408);
  B.ret(b0, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, InitializedLocalStackLoadIsClean) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});
  B.op(b0, NdOp::LOAD, temp(11), {temp(10)}, 0x408);
  B.ret(b0, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, RepeatedSlotReadsKeepDistinctStackRegisterViews) {
  FB B("f", 0x100);
  const int Block = B.block();
  const MedVar Slot = temp(10);
  const MedVar Value = MedVar::makeConst(0x1234, 8);
  B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Block, NdOp::INT_ADD, Slot, {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(Block, NdOp::STORE, {}, {Slot, Value});
  B.op(Block, NdOp::STORE, {}, {mkReg(kSP, 1, 8), Value});
  B.op(Block, NdOp::LOAD, temp(11), {Slot}, 0x410);
  // This narrower occurrence has the same SSA identity. Its write cannot
  // be proved disjoint from the slot, unlike the full-width write above.
  B.op(Block, NdOp::STORE, {}, {mkReg(kSP, 1, 4), Value});
  B.op(Block, NdOp::LOAD, temp(12), {Slot}, 0x418);
  B.ret(Block, {temp(12)});

  const auto Findings =
      audit({B.F}, nullptr, /*StackRegs=*/true, /*IncludeStackReads=*/true);
  ASSERT_EQ(Findings.size(), 1u);
  EXPECT_EQ(Findings.front().Class, VulnClass::UninitializedRead);
  EXPECT_EQ(Findings.front().CallVA, 0x418u);
  EXPECT_EQ(Findings.front().TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, CanonicalIncomingRegisterDoesNotEscapeInitializedStack) {
  constexpr uint64_t Incoming = 0x3000;
  for (bool Marked : {false, true}) {
    SCOPED_TRACE(Marked);
    FB B("f", 0x100);
    const int Block = B.block();
    B.F.Blocks[Block].StartAddr = B.F.Entry;
    if (Marked)
      B.op(Block, NdOp::COPY, mkReg(Incoming, 0), {mkReg(Incoming, 0)});
    B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
         {mkReg(kSP, 0), MedVar::makeConst(8, 8)});
    B.op(Block, NdOp::STORE, MedVar{},
         {mkReg(kSP, 1), MedVar::makeConst(0x1234, 8)});
    B.call(Block, "opaque_external", MedVar{}, {mkReg(Incoming, 0)});
    B.op(Block, NdOp::LOAD, temp(11), {mkReg(kSP, 1)}, 0x408);
    B.ret(Block, {});

    const auto Findings = audit({B.F}, nullptr, /*StackRegs=*/true,
                                /*IncludeStackReads=*/true);
    EXPECT_FALSE(has(Findings, VulnClass::UninitializedRead));
  }
}

TEST(AllocLifetime, IncomingMarkerCannotHideCyclesFrameEscapesOrPartialWrites) {
  constexpr uint64_t Incoming = 0x3000;
  for (const std::string Scenario :
       {"late-self-copy", "conflicting-definition", "frame-argument",
        "partial-write", "deep-incoming", "cyclic-argument", "incomplete-phi",
        "mixed-frame-phi"}) {
    SCOPED_TRACE(Scenario);
    for (bool HeapSpill : {false, true}) {
      SCOPED_TRACE(HeapSpill);
      FB B("f", 0x100);
      const int Block = B.block();
      B.F.Blocks[Block].StartAddr = B.F.Entry;
      if (Scenario != "late-self-copy")
        B.op(Block, NdOp::COPY, mkReg(Incoming, 0), {mkReg(Incoming, 0)});
      B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
           {mkReg(kSP, 0), MedVar::makeConst(8, 8)});
      if (HeapSpill)
        B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
      B.op(Block, NdOp::STORE, MedVar{},
           {mkReg(kSP, 1), HeapSpill ? temp(1) : MedVar::makeConst(0x1234, 8)});
      if (Scenario == "late-self-copy")
        B.op(Block, NdOp::COPY, mkReg(Incoming, 0), {mkReg(Incoming, 0)});
      if (Scenario == "conflicting-definition")
        B.op(Block, NdOp::COPY, mkReg(Incoming, 0), {mkReg(kSP, 1)});
      MedVar Argument =
          Scenario == "frame-argument" ? mkReg(kSP, 1) : mkReg(Incoming, 0);
      int CallBlock = Block;
      if (Scenario == "deep-incoming") {
        for (int I = 0; I < 65; ++I) {
          const MedVar Next = temp(100 + I);
          B.op(Block, NdOp::COPY, Next, {Argument});
          Argument = Next;
        }
      } else if (Scenario == "cyclic-argument") {
        B.op(Block, NdOp::COPY, temp(50), {temp(51)});
        B.op(Block, NdOp::COPY, temp(51), {temp(50)});
        Argument = temp(50);
      } else if (Scenario == "incomplete-phi" ||
                 Scenario == "mixed-frame-phi") {
        const int Left = B.block(), Right = B.block(), Join = B.block();
        B.succ(Block, Left);
        B.succ(Block, Right);
        B.succ(Left, Join);
        B.succ(Right, Join);
        PhiNode Phi;
        Phi.Output = temp(50);
        Phi.Args = {{Left, Argument}};
        if (Scenario == "mixed-frame-phi")
          Phi.Args.emplace_back(Right, mkReg(kSP, 1));
        B.F.Blocks[Join].Phis.push_back(std::move(Phi));
        Argument = temp(50);
        CallBlock = Join;
      }
      B.call(CallBlock, "opaque_external", MedVar{}, {Argument});
      if (Scenario == "partial-write")
        B.op(CallBlock, NdOp::STORE, MedVar{},
             {mkReg(kSP, 1), MedVar::makeConst(7, 4)});
      B.op(CallBlock, NdOp::LOAD, temp(11), {mkReg(kSP, 1)}, 0x408);
      if (HeapSpill)
        B.call(CallBlock, "free", MedVar{}, {temp(11)});
      B.ret(CallBlock, {});

      const auto Findings = audit({B.F}, nullptr, /*StackRegs=*/true,
                                  /*IncludeStackReads=*/!HeapSpill);
      if (HeapSpill) {
        EXPECT_TRUE(has(Findings, VulnClass::HeapLeak));
      } else {
        const Finding *Read = find(Findings, VulnClass::UninitializedRead);
        ASSERT_NE(Read, nullptr);
        EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
      }
    }
  }
}

TEST(AllocLifetime, IncomingRegisterKeepsHeapSpillAcrossAnOpaqueCall) {
  constexpr uint64_t Incoming = 0x3000;
  for (bool Marked : {false, true}) {
    SCOPED_TRACE(Marked);
    FB B("f", 0x100);
    const int Block = B.block();
    B.F.Blocks[Block].StartAddr = B.F.Entry;
    if (Marked)
      B.op(Block, NdOp::COPY, mkReg(Incoming, 0), {mkReg(Incoming, 0)});
    B.op(Block, NdOp::INT_SUB, mkReg(kSP, 1),
         {mkReg(kSP, 0), MedVar::makeConst(8, 8)});
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.op(Block, NdOp::STORE, MedVar{}, {mkReg(kSP, 1), temp(1)});
    B.call(Block, "opaque_external", MedVar{}, {mkReg(Incoming, 0)});
    B.op(Block, NdOp::LOAD, temp(2), {mkReg(kSP, 1)});
    B.call(Block, "free", MedVar{}, {temp(2)});
    B.ret(Block, {});

    const auto Findings = audit({B.F}, nullptr, /*StackRegs=*/true);
    EXPECT_FALSE(has(Findings, VulnClass::HeapLeak));
    EXPECT_FALSE(has(Findings, VulnClass::UseAfterFree));
  }
}

TEST(AllocLifetime, DeepForwardedUninitializedStackLoadIsReported) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});

  MedVar DeepAddress = temp(10);
  for (int I = 0; I < 120; ++I) {
    const MedVar Next = temp(100 + I);
    B.op(b0, NdOp::COPY, Next, {DeepAddress});
    DeepAddress = Next;
  }
  B.op(b0, NdOp::LOAD, temp(11), {DeepAddress}, 0x408);
  B.ret(b0, {temp(11)});

  const auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                        /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->CallVA, 0x408u);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, DeepPartialFrameWriteInvalidatesInitializationProof) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});

  MedVar DeepAddress = temp(10);
  for (int I = 0; I < 120; ++I) {
    const MedVar Next = temp(100 + I);
    B.op(b0, NdOp::COPY, Next, {DeepAddress});
    DeepAddress = Next;
  }
  B.op(b0, NdOp::STORE, MedVar{}, {DeepAddress, MedVar::makeConst(0xAA, 1)});
  B.op(b0, NdOp::LOAD, temp(11), {temp(10)}, 0x408);
  B.ret(b0, {temp(11)});

  const auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                        /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ConditionalStackInitializationFailsClosed) {
  FB B("f", 0x100);
  int entry = B.block();
  int initialized = B.block();
  int uninitialized = B.block();
  int join = B.block();
  B.op(entry, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(entry, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.succ(entry, initialized);
  B.succ(entry, uninitialized);
  B.op(initialized, NdOp::STORE, MedVar{},
       {temp(10), MedVar::makeConst(0x1234, 8)});
  B.succ(initialized, join);
  B.succ(uninitialized, join);
  B.op(join, NdOp::LOAD, temp(11), {temp(10)}, 0x420);
  B.ret(join, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Read->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, ExceptionalEdgeDoesNotObserveLaterStackInitialization) {
  FB B("f", 0x100);
  const int Entry = B.block();
  const int NormalExit = B.block();
  const int Handler = B.block();
  B.op(Entry, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Entry, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.call(Entry, "may_throw", MedVar{}, {}, 0x9000, 0x408);
  B.op(Entry, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 8)});
  B.succ(Entry, NormalExit);
  B.ret(NormalExit, {});

  ExceptionalEdge ToHandler;
  ToHandler.BlockId = Handler;
  B.F.Blocks[Entry].ExceptionalSuccs.push_back(ToHandler);
  ExceptionalEdge FromEntry = ToHandler;
  FromEntry.BlockId = Entry;
  B.F.Blocks[Handler].ExceptionalPreds.push_back(FromEntry);
  B.op(Handler, NdOp::LOAD, temp(11), {temp(10)}, 0x420);
  B.ret(Handler, {temp(11)});

  const std::vector<Finding> Findings =
      audit({B.F}, nullptr, /*StackRegs=*/true, /*IncludeStackReads=*/true);
  const Finding *Read = find(Findings, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->CallVA, 0x420u);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, PartialStackInitializationFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(0x1234, 4)});
  B.op(b0, NdOp::LOAD, temp(11), {temp(10)}, 0x408);
  B.ret(b0, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Read->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, EveryBranchInitializingStackSlotIsClean) {
  FB B("f", 0x100);
  int entry = B.block();
  int left = B.block();
  int right = B.block();
  int join = B.block();
  B.op(entry, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(entry, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.succ(entry, left);
  B.succ(entry, right);
  B.op(left, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(1, 8)});
  B.op(right, NdOp::STORE, MedVar{}, {temp(10), MedVar::makeConst(2, 8)});
  B.succ(left, join);
  B.succ(right, join);
  B.op(join, NdOp::LOAD, temp(11), {temp(10)}, 0x420);
  B.ret(join, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, CallerStackArgumentIsNotTreatedAsUninitializedLocal) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 0), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::LOAD, temp(11), {temp(10)}, 0x408);
  B.ret(b0, {temp(11)});

  auto Fs = audit({B.F}, nullptr, /*StackRegs=*/true,
                  /*IncludeStackReads=*/true);
  EXPECT_FALSE(has(Fs, VulnClass::UninitializedRead));
}

TEST(AllocLifetime, ReachableUninitializedStackReadIsCorroborated) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.op(b0, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(b0, NdOp::INT_ADD, temp(10), {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.op(b0, NdOp::LOAD, temp(11), {temp(10)}, 0x408);
  B.ret(b0, {temp(11)});

  LowFunc LF;
  LF.Entry = B.F.Entry;
  LF.DecodedInstructionCount = 1;
  LF.LiftedInstructionCount = 1;
  LowBlock LB;
  LB.Id = b0;
  LB.StartAddr = B.F.Entry;
  LB.EndAddr = B.F.Entry + 0x10;
  LowOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = NdVar::tmp(0, 8);
  Load.Addr = 0x408;
  Load.Seq = 0;
  Load.addInput(NdVar::reg(kSP, 8));
  LB.Ops.push_back(Load);
  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.Addr = 0x410;
  LB.Ops.push_back(Ret);
  LF.Blocks.push_back(std::move(LB));

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{std::move(LF)};
  AnalysisInput In;
  In.Img = &Img;
  In.LowFuncs = &LowFuncs;
  In.MedFuncs = &MedFuncs;
  In.StackRegsKnown = true;
  In.StackPointerReg = kSP;
  auto Fs = auditMemory(In, SinkCatalog::defaults(), SafetyBudgets{});

  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unsafe);
  EXPECT_EQ(Read->TheConfidence, Confidence::High);
  EXPECT_FALSE(Read->Corroboration.empty());
}

TEST(AllocLifetime, SolverBudgetExhaustionIsReported) {
  FB B("f", 0x100);
  int Entry = B.block();
  int ReadBlock = B.block();
  int Exit = B.block();
  B.op(Entry, NdOp::INT_SUB, mkReg(kSP, 1),
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.op(Entry, NdOp::INT_ADD, temp(10),
       {mkReg(kSP, 1), MedVar::makeConst(8, 8)});
  B.succ(Entry, ReadBlock);
  B.succ(Entry, Exit);
  B.op(ReadBlock, NdOp::LOAD, temp(11), {temp(10)}, 0x118);
  B.ret(ReadBlock, {temp(11)});
  B.ret(Exit, {});

  BinaryImage Img;
  Img.Arch = Arch::X64;
  std::vector<MedFunc> MedFuncs{B.F};
  std::vector<LowFunc> LowFuncs{solverHeavyReturnedPath(B.F.Entry)};
  AnalysisInput In;
  In.Img = &Img;
  In.LowFuncs = &LowFuncs;
  In.MedFuncs = &MedFuncs;
  In.StackRegsKnown = true;
  In.StackPointerReg = kSP;
  SafetyBudgets Budgets;
  Budgets.SolverConflicts = 1;

  auto Fs = auditMemory(In, SinkCatalog::defaults(), Budgets);
  const Finding *Read = find(Fs, VulnClass::UninitializedRead);
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->TheVerdict, Verdict::Unknown);
  EXPECT_TRUE(Read->BudgetHit) << Read->Detail;
}

TEST(AllocLifetime, WrapperAllocationLeakIsInterprocedural) {
  // xmalloc(n){ return malloc(n); }  user(){ p = xmalloc(16); /* leak */ }
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
    FB Wrap("xmalloc", 0x200);
    Wrap.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    int w0 = Wrap.block();
    const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Wrap.call(w0, "malloc", Result, {MedVar::makeConst(16, TRI.PointerSize)});
    Wrap.ret(w0, A == Arch::AArch64 ? std::vector<MedVar>{mkReg(
                                          TRI.LinkRegister, 1, TRI.PointerSize)}
                                    : std::vector<MedVar>{Result});

    FB User("user", 0x100);
    int u0 = User.block();
    User.call(u0, "xmalloc", temp(9), {MedVar::makeConst(16, TRI.PointerSize)},
              /*Target=*/0x200);
    User.ret(u0, {});

    auto Fs = audit({Wrap.F, User.F}, &Img);
    const Finding *UserLeak = nullptr;
    const Finding *WrapperLeak = nullptr;
    for (const Finding &F : Fs) {
      if (F.Class != VulnClass::HeapLeak)
        continue;
      if (F.FuncEntry == User.F.Entry)
        UserLeak = &F;
      if (F.FuncEntry == Wrap.F.Entry)
        WrapperLeak = &F;
    }
    ASSERT_NE(UserLeak, nullptr);
    // This helper supplies no LowIR for the caller, so the otherwise definite
    // candidate is expected to fail closed during symbolic corroboration.  Its
    // presence is what proves the owned-heap summary reached the caller.
    EXPECT_EQ(UserLeak->TheVerdict, Verdict::Unknown);
    EXPECT_EQ(UserLeak->Corroboration,
              "no LowIR path was available for corroboration");
    EXPECT_EQ(UserLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << UserLeak->Detail;
    EXPECT_EQ(WrapperLeak, nullptr);
  }
}

TEST(AllocLifetime, UnknownArchitecturePointerReturnPropagatesAsMay) {
  BinaryImage Img;
  Img.Arch = Arch::Unknown;

  FB Wrapper("unknown_arch_factory", 0x200);
  Wrapper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  const int WrapperBlock = Wrapper.block();
  Wrapper.call(WrapperBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  Wrapper.ret(WrapperBlock, {});

  FB User("user", 0x100);
  const int UserBlock = User.block();
  User.call(UserBlock, "unknown_arch_factory", temp(9), {}, Wrapper.F.Entry);
  User.ret(UserBlock, {});

  const std::vector<Finding> Findings = audit({Wrapper.F, User.F}, &Img);
  const Finding *WrapperLeak =
      findInFunction(Findings, VulnClass::HeapLeak, Wrapper.F.Entry);
  ASSERT_NE(WrapperLeak, nullptr);
  EXPECT_EQ(WrapperLeak->TheVerdict, Verdict::Unknown);
  EXPECT_NE(WrapperLeak->Detail.find("heap handle may escape"),
            std::string::npos)
      << WrapperLeak->Detail;

  const Finding *CallerLeak =
      findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
  ASSERT_NE(CallerLeak, nullptr);
  EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown);
  EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
            std::string::npos)
      << CallerLeak->Detail;
}

TEST(AllocLifetime, ThumbWrapperAllocationUsesCanonicalCalleeEntry) {
  BinaryImage Img;
  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Thumb;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Wrap("xmalloc", 0x200);
  Wrap.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  int WrapperBlock = Wrap.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Wrap.call(WrapperBlock, "malloc", Result,
            {MedVar::makeConst(16, TRI.PointerSize)});
  Wrap.ret(WrapperBlock, {mkReg(TRI.LinkRegister, 1, TRI.PointerSize)});

  FB User("user", 0x100);
  int UserBlock = User.block();
  User.call(UserBlock, "xmalloc", temp(9, 4), {MedVar::makeConst(16, 4)},
            0x201);
  User.ret(UserBlock, {});

  auto Fs = audit({User.F, Wrap.F}, &Img);
  bool UserLeak = false;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = true;
  EXPECT_TRUE(UserLeak);
}

TEST(AllocLifetime, ExternalPlaceholderZeroDoesNotBorrowLocalSummary) {
  FB Local("local_zero", 0);
  Local.F.Params.push_back(temp(0));
  int LocalBlock = Local.block();
  Local.op(LocalBlock, NdOp::STORE, MedVar{},
           {MedVar::makeConst(0x8000, 8), temp(0)});
  Local.ret(LocalBlock, {});

  FB User("user", 0x100);
  int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "opaque_external", MedVar{}, {temp(1)}, 0);
  User.ret(UserBlock, {});

  auto Fs = audit({User.F, Local.F});
  const Finding *Leak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry) {
      Leak = &F;
      break;
    }
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, SyntheticExternalZeroDoesNotBorrowLocalSummary) {
  FB Local("local_zero", 0);
  Local.F.Params.push_back(temp(0));
  int LocalBlock = Local.block();
  Local.op(LocalBlock, NdOp::STORE, MedVar{},
           {MedVar::makeConst(0x8000, 8), temp(0)});
  Local.ret(LocalBlock, {});

  FB User("user", 0x100);
  int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "sub_0", MedVar{}, {temp(1)}, 0);
  User.ret(UserBlock, {});

  auto Fs = audit({User.F, Local.F});
  const Finding *Leak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry) {
      Leak = &F;
      break;
    }
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, ImportedZeroDoesNotBorrowSameNamedLocalSummary) {
  FB Local("ambiguous", 0);
  Local.F.Params.push_back(temp(0));
  int LocalBlock = Local.block();
  Local.op(LocalBlock, NdOp::STORE, MedVar{},
           {MedVar::makeConst(0x8000, 8), temp(0)});
  Local.ret(LocalBlock, {});

  FB User("user", 0x100);
  int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "ambiguous", MedVar{}, {temp(1)}, 0);
  User.ret(UserBlock, {});

  BinaryImage Img;
  Import External;
  External.Name = "ambiguous";
  External.IATAddr = 0;
  Img.Imports.push_back(std::move(External));

  auto Fs = audit({User.F, Local.F}, &Img);
  const Finding *Leak = nullptr;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry) {
      Leak = &F;
      break;
    }
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, ImportedAddressDoesNotBorrowSameAddressLocalSummary) {
  FB Local("ambiguous", 0x200);
  Local.F.Params.push_back(temp(0));
  const int LocalBlock = Local.block();
  Local.op(LocalBlock, NdOp::STORE, MedVar{},
           {MedVar::makeConst(0x8000, 8), temp(0)});
  Local.ret(LocalBlock, {});

  FB User("user", 0x100);
  const int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "ambiguous", MedVar{}, {temp(1)}, 0x200);
  User.ret(UserBlock, {});

  BinaryImage Img;
  Img.Imports.push_back({"runtime", "ambiguous", 0, 0x200});

  const std::vector<Finding> Findings = audit({User.F, Local.F}, &Img);
  const Finding *Leak = nullptr;
  for (const Finding &Finding : Findings)
    if (Finding.Class == VulnClass::HeapLeak &&
        Finding.FuncEntry == User.F.Entry) {
      Leak = &Finding;
      break;
    }
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, NamedLocalZeroEntryKeepsItsInternalSummary) {
  FB Local("local_zero", 0);
  Local.F.Params.push_back(temp(0));
  int LocalBlock = Local.block();
  Local.op(LocalBlock, NdOp::STORE, MedVar{},
           {MedVar::makeConst(0x8000, 8), temp(0)});
  Local.ret(LocalBlock, {});

  FB User("user", 0x100);
  int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "local_zero", MedVar{}, {temp(1)}, 0);
  User.ret(UserBlock, {});

  auto Fs = audit({User.F, Local.F});
  for (const Finding &F : Fs)
    EXPECT_FALSE(F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
        << F.Detail;
}

TEST(AllocLifetime, FreedAllocationIsNotReturnedAsOwnedHeap) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Wrap("released_factory", 0x200);
  Wrap.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  int w0 = Wrap.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Wrap.call(w0, "malloc", Result, {MedVar::makeConst(16, TRI.PointerSize)});
  Wrap.call(w0, "free", MedVar{}, {Result});
  Wrap.ret(w0, {Result});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "released_factory", temp(9), {}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Wrap.F, User.F}, &Img);
  for (const Finding &F : Fs)
    EXPECT_FALSE(F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
        << F.Detail;
}

TEST(AllocLifetime, PartiallyFreedAllocationMayStillReturnOwnedHeap) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Wrap("conditional_factory", 0x200);
  Wrap.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  int wEntry = Wrap.block();
  int wFree = Wrap.block();
  int wKeep = Wrap.block();
  int wJoin = Wrap.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Wrap.call(wEntry, "malloc", Result, {MedVar::makeConst(16, TRI.PointerSize)});
  Wrap.succ(wEntry, wFree);
  Wrap.succ(wEntry, wKeep);
  Wrap.succ(wFree, wJoin);
  Wrap.succ(wKeep, wJoin);
  Wrap.call(wFree, "free", MedVar{}, {Result});
  Wrap.ret(wJoin, {Result});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "conditional_factory", temp(9), {}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Wrap.F, User.F}, &Img);
  bool UserLeak = false;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == User.F.Entry)
      UserLeak = true;
  EXPECT_TRUE(UserLeak);
}

TEST(AllocLifetime,
     FreedMixedCarrierBranchDoesNotPublishOwnedHeapForSiblingReturn) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
    FB Wrap("conditional_factory", 0x200);
    Wrap.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    const int Entry = Wrap.block();
    const int Freed = Wrap.block();
    const int Other = Wrap.block();
    const int Join = Wrap.block();
    Wrap.succ(Entry, Freed);
    Wrap.succ(Entry, Other);
    Wrap.succ(Freed, Join);
    Wrap.succ(Other, Join);
    const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Wrap.call(Entry, "malloc", Result,
              {MedVar::makeConst(16, TRI.PointerSize)});
    Wrap.call(Freed, "free", MedVar{}, {Result});
    const MedVar FreedResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
    Wrap.op(Freed, NdOp::COPY, FreedResult, {Result});
    const MedVar OtherResult = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
    Wrap.op(Other, NdOp::COPY, OtherResult,
            {MedVar::makeConst(0, TRI.PointerSize)});
    Wrap.ret(Join, A == Arch::AArch64
                       ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                   TRI.PointerSize)}
                       : std::vector<MedVar>{OtherResult});

    FB User("user", 0x100);
    const int UserBlock = User.block();
    User.call(UserBlock, "conditional_factory", temp(9, TRI.PointerSize), {},
              Wrap.F.Entry);
    User.ret(UserBlock, {});

    const auto Findings = audit({Wrap.F, User.F}, &Img);
    for (const Finding &F : Findings)
      EXPECT_FALSE(F.Class == VulnClass::HeapLeak &&
                   F.FuncEntry == User.F.Entry)
          << F.Detail;
  }
}

TEST(AllocLifetime, HeapReturnCorrelatesCarrierAndFreeOnTheSameIncomingEdge) {
  enum class Case { UnfreedAliasEdge, FreedAliasEdge };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const Case C : {Case::UnfreedAliasEdge, Case::FreedAliasEdge}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(C));
      BinaryImage Img;
      Img.Arch = A;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("edge_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const int AliasEdge = Factory.block();
      const int ZeroEdge = Factory.block();
      const int Join = Factory.block();
      Factory.succ(Entry, AliasEdge);
      Factory.succ(Entry, ZeroEdge);
      Factory.succ(AliasEdge, Join);
      Factory.succ(ZeroEdge, Join);
      const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Factory.call(Entry, "malloc", Allocation,
                   {MedVar::makeConst(16, TRI.PointerSize)});
      if (C == Case::FreedAliasEdge)
        Factory.call(AliasEdge, "free", MedVar{}, {Allocation});
      const MedVar AliasResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
      Factory.op(AliasEdge, NdOp::COPY, AliasResult, {Allocation});

      if (C == Case::UnfreedAliasEdge)
        Factory.call(ZeroEdge, "free", MedVar{}, {Allocation});
      const MedVar ZeroResult = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
      Factory.op(ZeroEdge, NdOp::COPY, ZeroResult,
                 {MedVar::makeConst(0, TRI.PointerSize)});
      Factory.ret(Join, A == Arch::AArch64
                            ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                        TRI.PointerSize)}
                            : std::vector<MedVar>{ZeroResult});

      FB User("user", 0x100);
      const int UserBlock = User.block();
      User.call(UserBlock, "edge_factory", temp(9, TRI.PointerSize), {},
                Factory.F.Entry);
      User.ret(UserBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, User.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
      if (C == Case::UnfreedAliasEdge) {
        ASSERT_NE(CallerLeak, nullptr);
        EXPECT_EQ(CallerLeak->Detail.find("callee may return heap ownership"),
                  std::string::npos)
            << CallerLeak->Detail;
      } else {
        EXPECT_EQ(CallerLeak, nullptr);
      }
    }
  }
}

TEST(AllocLifetime, FreedAliasReturnDowngradesHeapSummaryToMay) {
  enum class FreeKind { Guaranteed, Fallible, MayAlias };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const FreeKind Kind :
         {FreeKind::Guaranteed, FreeKind::Fallible, FreeKind::MayAlias}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Kind));
      BinaryImage Img;
      Img.Arch = A;
      if (Kind == FreeKind::Fallible)
        Img.Format = BinaryFormat::COFF;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("partially_dangling_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const int Owned = Factory.block();
      const int Freed = Factory.block();
      Factory.succ(Entry, Owned);
      Factory.succ(Entry, Freed);
      const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Factory.call(Entry, "malloc", Allocation,
                   {MedVar::makeConst(16, TRI.PointerSize)});

      const MedVar OwnedResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
      Factory.op(Owned, NdOp::COPY, OwnedResult, {Allocation});
      Factory.ret(Owned, A == Arch::AArch64
                             ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                         TRI.PointerSize)}
                             : std::vector<MedVar>{OwnedResult});

      MedVar FreedArgument = Allocation;
      if (Kind == FreeKind::MayAlias) {
        FreedArgument = temp(20, TRI.PointerSize);
        Factory.op(Freed, NdOp::SELECT, FreedArgument,
                   {temp(21, 1), Allocation, temp(22, TRI.PointerSize)});
      }
      Factory.call(Freed, Kind == FreeKind::Fallible ? "LocalFree" : "free",
                   MedVar{}, {FreedArgument});
      const MedVar FreedResult = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
      Factory.op(Freed, NdOp::COPY, FreedResult, {Allocation});
      Factory.ret(Freed, A == Arch::AArch64
                             ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 2,
                                                         TRI.PointerSize)}
                             : std::vector<MedVar>{FreedResult});

      FB Caller("caller", 0x100);
      Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
      const int CallerBlock = Caller.block();
      Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                  Factory.F.Entry);
      Caller.ret(CallerBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
      EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, PotentialFreeOnZeroSiblingKeepsOwnedReturnStrong) {
  enum class FreeKind { Fallible, MayAlias };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const FreeKind Kind : {FreeKind::Fallible, FreeKind::MayAlias}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Kind));
      BinaryImage Img;
      Img.Arch = A;
      if (Kind == FreeKind::Fallible)
        Img.Format = BinaryFormat::COFF;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("zero_sibling_free_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const int Owned = Factory.block();
      const int Zero = Factory.block();
      Factory.succ(Entry, Owned);
      Factory.succ(Entry, Zero);
      const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Factory.call(Entry, "malloc", Allocation,
                   {MedVar::makeConst(16, TRI.PointerSize)});
      const MedVar OwnedResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
      Factory.op(Owned, NdOp::COPY, OwnedResult, {Allocation});
      Factory.ret(Owned, A == Arch::AArch64
                             ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                         TRI.PointerSize)}
                             : std::vector<MedVar>{OwnedResult});

      MedVar FreeArgument = Allocation;
      if (Kind == FreeKind::MayAlias) {
        FreeArgument = temp(20, TRI.PointerSize);
        Factory.op(Zero, NdOp::SELECT, FreeArgument,
                   {temp(21, 1), Allocation, temp(22, TRI.PointerSize)});
      }
      Factory.call(Zero, Kind == FreeKind::Fallible ? "LocalFree" : "free",
                   MedVar{}, {FreeArgument});
      const MedVar ZeroResult = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
      Factory.op(Zero, NdOp::COPY, ZeroResult,
                 {MedVar::makeConst(0, TRI.PointerSize)});
      Factory.ret(Zero, A == Arch::AArch64
                            ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 2,
                                                        TRI.PointerSize)}
                            : std::vector<MedVar>{ZeroResult});

      FB Caller("caller", 0x100);
      Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
      const int CallerBlock = Caller.block();
      Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                  Factory.F.Entry);
      Caller.ret(CallerBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->Detail.find("callee may return heap ownership"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, NullablePhiKeepsOwnedHeapReturnStrong) {
  enum class ZeroEdgeRelease { None, Guaranteed };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const ZeroEdgeRelease Release :
         {ZeroEdgeRelease::None, ZeroEdgeRelease::Guaranteed}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Release));
      BinaryImage Img;
      Img.Arch = A;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("nullable_phi_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const int Owned = Factory.block();
      const int Zero = Factory.block();
      const int Join = Factory.block();
      Factory.succ(Entry, Owned);
      Factory.succ(Entry, Zero);
      Factory.succ(Owned, Join);
      Factory.succ(Zero, Join);

      const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Factory.call(Entry, "malloc", Allocation,
                   {MedVar::makeConst(16, TRI.PointerSize)});
      const MedVar OwnedValue = temp(20, TRI.PointerSize);
      Factory.op(Owned, NdOp::COPY, OwnedValue, {Allocation});
      if (Release == ZeroEdgeRelease::Guaranteed)
        Factory.call(Zero, "free", MedVar{}, {Allocation});
      const MedVar ZeroValue = temp(21, TRI.PointerSize);
      Factory.op(Zero, NdOp::COPY, ZeroValue,
                 {MedVar::makeConst(0, TRI.PointerSize)});

      PhiNode Returned;
      Returned.Output = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
      Returned.Args = {{Owned, OwnedValue}, {Zero, ZeroValue}};
      Factory.F.Blocks[Join].Phis.push_back(std::move(Returned));
      Factory.ret(Join, A == Arch::AArch64
                            ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                        TRI.PointerSize)}
                            : std::vector<MedVar>{
                                  Factory.F.Blocks[Join].Phis.front().Output});

      FB Caller("caller", 0x100);
      Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
      const int CallerBlock = Caller.block();
      Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                  Factory.F.Entry);
      Caller.ret(CallerBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->Detail.find("callee may return heap ownership"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, DuplicateSSAHeapReturnFailsClosedToMay) {
  enum class DuplicateDefinition { Operation, Phi };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const DuplicateDefinition Duplicate :
         {DuplicateDefinition::Operation, DuplicateDefinition::Phi}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Duplicate));
      BinaryImage Img;
      Img.Arch = A;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("duplicate_ssa_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      const MedVar Returned = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
      Factory.call(Entry, "malloc", Allocation,
                   {MedVar::makeConst(16, TRI.PointerSize)});
      Factory.op(Entry, NdOp::COPY, Returned, {Allocation});

      int ReturnBlock = Entry;
      if (Duplicate == DuplicateDefinition::Operation) {
        Factory.op(Entry, NdOp::COPY, Returned,
                   {MedVar::makeConst(0, TRI.PointerSize)});
      } else {
        const int Left = Factory.block();
        const int Right = Factory.block();
        const int Join = Factory.block();
        Factory.succ(Entry, Left);
        Factory.succ(Entry, Right);
        Factory.succ(Left, Join);
        Factory.succ(Right, Join);
        const MedVar LeftZero = temp(20, TRI.PointerSize);
        const MedVar RightZero = temp(21, TRI.PointerSize);
        Factory.op(Left, NdOp::COPY, LeftZero,
                   {MedVar::makeConst(0, TRI.PointerSize)});
        Factory.op(Right, NdOp::COPY, RightZero,
                   {MedVar::makeConst(0, TRI.PointerSize)});
        PhiNode DuplicatePhi;
        DuplicatePhi.Output = Returned;
        DuplicatePhi.Args = {{Left, LeftZero}, {Right, RightZero}};
        Factory.F.Blocks[Join].Phis.push_back(std::move(DuplicatePhi));
        ReturnBlock = Join;
      }
      Factory.ret(ReturnBlock, A == Arch::AArch64
                                   ? std::vector<MedVar>{mkReg(
                                         TRI.LinkRegister, 1, TRI.PointerSize)}
                                   : std::vector<MedVar>{Returned});

      FB Caller("caller", 0x100);
      Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
      const int CallerBlock = Caller.block();
      Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                  Factory.F.Entry);
      Caller.ret(CallerBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
      EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, IncompletePhiCannotProveHeapReturnMustAlias) {
  enum class MalformedPhi {
    MissingArgument,
    DuplicateArgumentPredecessor,
    UnknownArgumentPredecessor,
    DuplicateBlockPredecessor,
    UnknownBlockPredecessor,
    ExistingNonPredecessor,
    DuplicatePredecessorSuccessor,
  };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const MalformedPhi Kind :
         {MalformedPhi::MissingArgument,
          MalformedPhi::DuplicateArgumentPredecessor,
          MalformedPhi::UnknownArgumentPredecessor,
          MalformedPhi::DuplicateBlockPredecessor,
          MalformedPhi::UnknownBlockPredecessor,
          MalformedPhi::ExistingNonPredecessor,
          MalformedPhi::DuplicatePredecessorSuccessor}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Kind));
      BinaryImage Img;
      Img.Arch = A;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("malformed_phi_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const int Left = Factory.block();
      const int Right = Factory.block();
      const int Extra = Factory.block();
      const int Join = Factory.block();
      Factory.succ(Entry, Left);
      Factory.succ(Entry, Right);
      Factory.succ(Left, Join);
      Factory.succ(Right, Join);
      const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Factory.call(Entry, "malloc", Allocation,
                   {MedVar::makeConst(16, TRI.PointerSize)});

      PhiNode Returned;
      Returned.Output = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
      Returned.Args = {{Left, Allocation}, {Right, Allocation}};
      switch (Kind) {
      case MalformedPhi::MissingArgument:
        Returned.Args.pop_back();
        break;
      case MalformedPhi::DuplicateArgumentPredecessor:
        Returned.Args[1].first = Left;
        break;
      case MalformedPhi::UnknownArgumentPredecessor:
        Returned.Args[1].first = 999;
        break;
      case MalformedPhi::DuplicateBlockPredecessor:
        Factory.F.Blocks[Join].Preds.push_back(Left);
        break;
      case MalformedPhi::UnknownBlockPredecessor:
        Factory.F.Blocks[Join].Preds[1] = 999;
        Returned.Args[1].first = 999;
        break;
      case MalformedPhi::ExistingNonPredecessor:
        Factory.F.Blocks[Join].Preds[1] = Extra;
        Returned.Args[1].first = Extra;
        break;
      case MalformedPhi::DuplicatePredecessorSuccessor:
        Factory.F.Blocks[Left].Succs.push_back(Join);
        break;
      }
      Factory.F.Blocks[Join].Phis.push_back(std::move(Returned));
      Factory.ret(Join, A == Arch::AArch64
                            ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                        TRI.PointerSize)}
                            : std::vector<MedVar>{
                                  Factory.F.Blocks[Join].Phis.front().Output});

      FB Caller("caller", 0x100);
      Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
      const int CallerBlock = Caller.block();
      Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                  Factory.F.Entry);
      Caller.ret(CallerBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
      EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, IncompletePhiCannotProveZeroSiblingReturn) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(A);

    FB Factory("malformed_zero_factory", 0x200);
    Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    const int Entry = Factory.block();
    const int Owned = Factory.block();
    const int ZeroLeft = Factory.block();
    const int ZeroRight = Factory.block();
    const int ZeroJoin = Factory.block();
    Factory.succ(Entry, Owned);
    Factory.succ(Entry, ZeroLeft);
    Factory.succ(Entry, ZeroRight);
    Factory.succ(ZeroLeft, ZeroJoin);
    Factory.succ(ZeroRight, ZeroJoin);
    const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Factory.call(Entry, "malloc", Allocation,
                 {MedVar::makeConst(16, TRI.PointerSize)});
    const MedVar OwnedResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
    Factory.op(Owned, NdOp::COPY, OwnedResult, {Allocation});
    Factory.ret(Owned, A == Arch::AArch64
                           ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                       TRI.PointerSize)}
                           : std::vector<MedVar>{OwnedResult});

    PhiNode ZeroReturned;
    ZeroReturned.Output = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
    ZeroReturned.Args = {{ZeroLeft, MedVar::makeConst(0, TRI.PointerSize)}};
    Factory.F.Blocks[ZeroJoin].Phis.push_back(std::move(ZeroReturned));
    Factory.ret(
        ZeroJoin,
        A == Arch::AArch64
            ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 2, TRI.PointerSize)}
            : std::vector<MedVar>{
                  Factory.F.Blocks[ZeroJoin].Phis.front().Output});

    FB Caller("caller", 0x100);
    Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    const int CallerBlock = Caller.block();
    Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                Factory.F.Entry);
    Caller.ret(CallerBlock, {});

    const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
    const Finding *CallerLeak =
        findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
    ASSERT_NE(CallerLeak, nullptr);
    EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
    EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << CallerLeak->Detail;
  }
}

TEST(AllocLifetime, IncompleteSharedReturnPredecessorsCannotProveHeapSummary) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(A);

    FB Factory("incomplete_return_predecessors", 0x200);
    Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    const int Entry = Factory.block();
    const int Owned = Factory.block();
    const int Borrowed = Factory.block();
    const int Join = Factory.block();
    Factory.succ(Entry, Owned);
    Factory.succ(Entry, Borrowed);
    Factory.succ(Owned, Join);
    Factory.succ(Borrowed, Join);
    const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Factory.call(Entry, "malloc", Allocation,
                 {MedVar::makeConst(16, TRI.PointerSize)});
    const MedVar OwnedResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
    Factory.op(Owned, NdOp::COPY, OwnedResult, {Allocation});
    const MedVar BorrowedResult = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
    Factory.op(Borrowed, NdOp::COPY, BorrowedResult,
               {MedVar::makeConst(0x8000, TRI.PointerSize)});
    ASSERT_EQ(Factory.F.Blocks[Join].Preds.size(), 2u);
    Factory.F.Blocks[Join].Preds.pop_back();
    Factory.ret(Join, A == Arch::AArch64
                          ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                      TRI.PointerSize)}
                          : std::vector<MedVar>{OwnedResult});

    FB Caller("caller", 0x100);
    Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    const int CallerBlock = Caller.block();
    Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                Factory.F.Entry);
    Caller.ret(CallerBlock, {});

    const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
    const Finding *CallerLeak =
        findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
    ASSERT_NE(CallerLeak, nullptr);
    EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
    EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << CallerLeak->Detail;
  }
}

TEST(AllocLifetime, MultipleHeapReturnCandidatesKeepUncertaintyAbsorbing) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    BinaryImage Img;
    Img.Arch = A;
    Img.Format = BinaryFormat::COFF;
    const TargetRegInfo &TRI = getTargetRegInfo(A);

    FB Factory("ambiguous_multi_allocator", 0x200);
    Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    const int Block = Factory.block();
    const MedVar SharedCarrier = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Factory.call(Block, "malloc", SharedCarrier,
                 {MedVar::makeConst(16, TRI.PointerSize)});
    Factory.call(Block, "LocalFree", MedVar{}, {SharedCarrier});
    // Reused SSA identity is malformed input, but the safety summary must
    // still fail closed: the first allocation candidate is May while this
    // later allocation candidate is Yes.
    Factory.call(Block, "malloc", SharedCarrier,
                 {MedVar::makeConst(32, TRI.PointerSize)});
    Factory.ret(Block, A == Arch::AArch64
                           ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                       TRI.PointerSize)}
                           : std::vector<MedVar>{SharedCarrier});

    FB Caller("caller", 0x100);
    Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    const int CallerBlock = Caller.block();
    Caller.call(CallerBlock, Factory.F.Name, temp(30, TRI.PointerSize), {},
                Factory.F.Entry);
    Caller.ret(CallerBlock, {});

    const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
    const Finding *CallerLeak =
        findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
    ASSERT_NE(CallerLeak, nullptr);
    EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
    EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << CallerLeak->Detail;
  }
}

TEST(AllocLifetime, BorrowedNonNullSiblingReturnDowngradesHeapSummaryToMay) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(A);

    FB Factory("mixed_owner_factory", 0x200);
    Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    const int Entry = Factory.block();
    const int Owned = Factory.block();
    const int Borrowed = Factory.block();
    Factory.succ(Entry, Owned);
    Factory.succ(Entry, Borrowed);
    const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Factory.call(Entry, "malloc", Allocation,
                 {MedVar::makeConst(16, TRI.PointerSize)});
    const MedVar OwnedResult = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
    Factory.op(Owned, NdOp::COPY, OwnedResult, {Allocation});
    Factory.ret(Owned, A == Arch::AArch64
                           ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                       TRI.PointerSize)}
                           : std::vector<MedVar>{OwnedResult});
    const MedVar BorrowedResult = mkReg(TRI.IntReturnReg, 3, TRI.PointerSize);
    Factory.op(Borrowed, NdOp::COPY, BorrowedResult,
               {MedVar::makeConst(0x8000, TRI.PointerSize)});
    Factory.ret(Borrowed, A == Arch::AArch64
                              ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 2,
                                                          TRI.PointerSize)}
                              : std::vector<MedVar>{BorrowedResult});

    FB User("user", 0x100);
    const int UserBlock = User.block();
    User.call(UserBlock, "mixed_owner_factory", temp(9, TRI.PointerSize), {},
              Factory.F.Entry);
    User.ret(UserBlock, {});

    const std::vector<Finding> Findings = audit({Factory.F, User.F}, &Img);
    const Finding *CallerLeak =
        findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
    ASSERT_NE(CallerLeak, nullptr);
    EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown);
    EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << CallerLeak->Detail;
  }
}

TEST(AllocLifetime, NestedWrapperAllocationLeak) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Inner("xmalloc", 0x200);
  Inner.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  int i0 = Inner.block();
  const MedVar InnerResult = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Inner.call(i0, "malloc", InnerResult,
             {MedVar::makeConst(16, TRI.PointerSize)});
  Inner.ret(i0, {InnerResult});

  FB Outer("ymalloc", 0x300);
  Outer.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
  int o0 = Outer.block();
  const MedVar OuterResult = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Outer.call(o0, "xmalloc", OuterResult,
             {MedVar::makeConst(16, TRI.PointerSize)}, 0x200);
  Outer.ret(o0, {OuterResult});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "ymalloc", temp(9), {MedVar::makeConst(16, 8)}, 0x300);
  User.ret(u0, {});

  auto Fs = audit({User.F, Outer.F, Inner.F}, &Img);
  bool UserLeak = false;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == 0x100)
      UserLeak = true;
  EXPECT_TRUE(UserLeak);
}

TEST(AllocLifetime, DeepWrapperAllocationLeakReachesTopLevelCaller) {
  constexpr int kWrapperDepth = 40;
  constexpr va_t kUserEntry = 0x100;
  constexpr va_t kFirstWrapperEntry = 0x200;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);

  std::vector<MedFunc> Funcs;
  FB User("user", kUserEntry);
  int UserBlock = User.block();
  User.call(UserBlock, "wrapper_0", temp(9), {MedVar::makeConst(16, 8)},
            kFirstWrapperEntry);
  User.ret(UserBlock, {});
  Funcs.push_back(std::move(User.F));

  for (int I = 0; I < kWrapperDepth; ++I) {
    const va_t Entry = kFirstWrapperEntry + static_cast<va_t>(I) * 0x100;
    FB Wrapper("wrapper_" + std::to_string(I), Entry);
    Wrapper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    int Block = Wrapper.block();
    const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    if (I + 1 == kWrapperDepth) {
      Wrapper.call(Block, "malloc", Result,
                   {MedVar::makeConst(16, TRI.PointerSize)});
    } else {
      const va_t CalleeEntry = Entry + 0x100;
      Wrapper.call(Block, "wrapper_" + std::to_string(I + 1), Result,
                   {MedVar::makeConst(16, TRI.PointerSize)}, CalleeEntry);
    }
    Wrapper.ret(Block, {Result});
    Funcs.push_back(std::move(Wrapper.F));
  }

  auto Fs = audit(std::move(Funcs), &Img);
  bool UserLeak = false;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::HeapLeak && F.FuncEntry == kUserEntry)
      UserLeak = true;
  EXPECT_TRUE(UserLeak);
}

TEST(AllocLifetime, DeepFreeWrapperUseAfterFreeReachesTopLevelCaller) {
  constexpr int kWrapperDepth = 40;
  constexpr va_t kUserEntry = 0x100;
  constexpr va_t kFirstWrapperEntry = 0x200;

  std::vector<MedFunc> Funcs;
  FB User("user", kUserEntry);
  int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(9), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "release_0", MedVar{}, {temp(9)}, kFirstWrapperEntry);
  User.op(UserBlock, NdOp::LOAD, temp(10), {temp(9)}, 0x480);
  User.ret(UserBlock, {});
  Funcs.push_back(std::move(User.F));

  for (int I = 0; I < kWrapperDepth; ++I) {
    const va_t Entry = kFirstWrapperEntry + static_cast<va_t>(I) * 0x100;
    FB Wrapper("release_" + std::to_string(I), Entry);
    Wrapper.F.Params.push_back(temp(0));
    int Block = Wrapper.block();
    if (I + 1 == kWrapperDepth) {
      Wrapper.call(Block, "free", MedVar{}, {temp(0)});
    } else {
      Wrapper.call(Block, "release_" + std::to_string(I + 1), MedVar{},
                   {temp(0)}, Entry + 0x100);
    }
    Wrapper.ret(Block, {});
    Funcs.push_back(std::move(Wrapper.F));
  }

  auto Fs = audit(std::move(Funcs));
  bool UserUseAfterFree = false;
  for (const Finding &F : Fs)
    if (F.Class == VulnClass::UseAfterFree && F.FuncEntry == kUserEntry)
      UserUseAfterFree = true;
  EXPECT_TRUE(UserUseAfterFree);
}

TEST(AllocLifetime, DeepEscapeWrapperSuppressesTopLevelLeak) {
  constexpr int kWrapperDepth = 40;
  constexpr va_t kUserEntry = 0x100;
  constexpr va_t kFirstWrapperEntry = 0x200;

  std::vector<MedFunc> Funcs;
  FB User("user", kUserEntry);
  int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(9), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, "escape_0", MedVar{}, {temp(9)}, kFirstWrapperEntry);
  User.ret(UserBlock, {});
  Funcs.push_back(std::move(User.F));

  for (int I = 0; I < kWrapperDepth; ++I) {
    const va_t Entry = kFirstWrapperEntry + static_cast<va_t>(I) * 0x100;
    FB Wrapper("escape_" + std::to_string(I), Entry);
    Wrapper.F.Params.push_back(temp(0));
    int Block = Wrapper.block();
    if (I + 1 == kWrapperDepth) {
      Wrapper.op(Block, NdOp::STORE, MedVar{},
                 {MedVar::makeConst(0x8000, 8), temp(0)});
    } else {
      Wrapper.call(Block, "escape_" + std::to_string(I + 1), MedVar{},
                   {temp(0)}, Entry + 0x100);
    }
    Wrapper.ret(Block, {});
    Funcs.push_back(std::move(Wrapper.F));
  }

  auto Fs = audit(std::move(Funcs));
  for (const Finding &F : Fs)
    EXPECT_FALSE(F.Class == VulnClass::HeapLeak && F.FuncEntry == kUserEntry)
        << F.Detail;
}

TEST(AllocLifetime, OutParameterAllocatorStatusIsNotAHeapReturn) {
  FB Wrap("aligned_status", 0x200);
  int w0 = Wrap.block();
  Wrap.call(w0, "posix_memalign", temp(1),
            {temp(0), MedVar::makeConst(16, 8), MedVar::makeConst(64, 8)});
  Wrap.ret(w0, {temp(1)});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "aligned_status", temp(9), {}, 0x200);
  User.ret(u0, {});

  auto Fs = audit({Wrap.F, User.F});
  ASSERT_EQ(Fs.size(), 1u);
  EXPECT_EQ(Fs[0].FuncEntry, 0x200u);
  EXPECT_EQ(Fs[0].Class, VulnClass::HeapLeak);
  EXPECT_EQ(Fs[0].TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Fs[0].Detail, "allocation output handle was not recovered");
}

TEST(AllocLifetime, VoidFunctionDoesNotReturnStaleAllocationRegister) {
  constexpr va_t MallocVA = 0x210;
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
    FB Helper("work", 0x200);
    Helper.F.ReturnType = NdType::makeVoid();
    Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    int h0 = Helper.block();
    const MedVar StaleResult = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Helper.call(h0, "malloc", StaleResult,
                {MedVar::makeConst(16, TRI.PointerSize)}, 0x9000, MallocVA);
    Helper.ret(h0, A == Arch::AArch64
                       ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                   TRI.PointerSize)}
                       : std::vector<MedVar>{StaleResult});

    FB User("user", 0x100);
    int u0 = User.block();
    User.call(u0, "work", temp(9, TRI.PointerSize), {}, 0x200);
    User.ret(u0, {});

    auto Fs = auditWithLowIR({Helper.F, User.F},
                             {straightLineCallReturnPath(
                                 Helper.F.Entry, MallocVA, 0x9000, Img.Arch)},
                             &Img);
    const Finding *HelperLeak = nullptr;
    const Finding *UserLeak = nullptr;
    for (const Finding &F : Fs) {
      if (F.Class != VulnClass::HeapLeak)
        continue;
      if (F.FuncEntry == Helper.F.Entry)
        HelperLeak = &F;
      if (F.FuncEntry == User.F.Entry)
        UserLeak = &F;
    }
    ASSERT_NE(HelperLeak, nullptr);
    EXPECT_EQ(HelperLeak->TheVerdict, Verdict::Unsafe);
    EXPECT_EQ(UserLeak, nullptr);
  }
}

TEST(AllocLifetime, DebugReturnTypeRequiresAuthenticatedSignatureCapability) {
  constexpr va_t MallocVA = 0x210;
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
    FB Helper("work", 0x200);
    // This is the backend's heuristic type and is deliberately not evidence.
    Helper.F.ReturnType = NdType::makeVoid();
    int h0 = Helper.block();
    const MedVar StaleResult = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Helper.call(h0, "malloc", StaleResult,
                {MedVar::makeConst(16, TRI.PointerSize)}, 0x9000, MallocVA);
    Helper.ret(h0, A == Arch::AArch64
                       ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                   TRI.PointerSize)}
                       : std::vector<MedVar>{StaleResult});

    TypedFunctionDebug Unauthenticated(Helper.F.Entry, Helper.F.Name, {},
                                       NdType::makeVoid(), false);
    const auto UnauthenticatedFindings =
        auditWithLowIR({Helper.F},
                       {straightLineCallReturnPath(Helper.F.Entry, MallocVA,
                                                   0x9000, Img.Arch)},
                       &Img, &Unauthenticated);
    const Finding *UntrustedLeak =
        find(UnauthenticatedFindings, VulnClass::HeapLeak);
    ASSERT_NE(UntrustedLeak, nullptr);
    EXPECT_EQ(UntrustedLeak->TheVerdict, Verdict::Unknown);

    TypedFunctionDebug Authenticated(Helper.F.Entry, Helper.F.Name, {},
                                     NdType::makeVoid(), true);
    const auto AuthenticatedFindings =
        auditWithLowIR({Helper.F},
                       {straightLineCallReturnPath(Helper.F.Entry, MallocVA,
                                                   0x9000, Img.Arch)},
                       &Img, &Authenticated);
    const Finding *TrustedLeak =
        find(AuthenticatedFindings, VulnClass::HeapLeak);
    ASSERT_NE(TrustedLeak, nullptr);
    EXPECT_EQ(TrustedLeak->TheVerdict, Verdict::Unsafe);
  }
}

TEST(AllocLifetime, UnauthenticatedResolverCannotPublishPointerContract) {
  class InconsistentDebug final : public NullDebugContext {
  public:
    bool hasAuthenticatedFunctionSignatures() const override { return false; }
    AuthenticatedReturnValueState
    resolveAuthenticatedReturnValueState(va_t) const override {
      return {AuthenticatedReturnKind::Pointer, 8};
    }
  } Debug;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Wrapper("untrusted_debug_factory", 0x200);
  const int WrapperBlock = Wrapper.block();
  const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Wrapper.call(WrapperBlock, "malloc", Result,
               {MedVar::makeConst(16, TRI.PointerSize)});
  Wrapper.ret(WrapperBlock, {Result});

  FB User("user", 0x100);
  const int UserBlock = User.block();
  User.call(UserBlock, "untrusted_debug_factory", temp(9), {}, Wrapper.F.Entry);
  User.ret(UserBlock, {});

  const std::vector<Finding> Findings =
      audit({Wrapper.F, User.F}, &Img, false, false, &Debug);
  const Finding *CallerLeak =
      findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
  ASSERT_NE(CallerLeak, nullptr);
  EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown);
  EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
            std::string::npos)
      << CallerLeak->Detail;
}

TEST(AllocLifetime,
     AuthenticatedFloatingReturnDoesNotBorrowStaleIntegerCarrier) {
  constexpr va_t MallocVA = 0x210;
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(A);
    ASSERT_NE(TRI.fpReturnModelReg(), 0u);

    FB Helper("floating_work", 0x200);
    const int Block = Helper.block();
    const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Helper.call(Block, "malloc", Allocation,
                {MedVar::makeConst(16, TRI.PointerSize)}, 0x9000, MallocVA);
    const MedVar FloatingResult = mkReg(TRI.fpReturnModelReg(), 2, 8);
    Helper.op(Block, NdOp::COPY, FloatingResult, {MedVar::makeConst(0, 8)});
    Helper.ret(Block, A == Arch::AArch64
                          ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                      TRI.PointerSize)}
                          : std::vector<MedVar>{FloatingResult});

    FB User("user", 0x100);
    const int UserBlock = User.block();
    User.call(UserBlock, "floating_work", temp(9, 8), {}, Helper.F.Entry);
    User.ret(UserBlock, {});

    TypedFunctionDebug Debug(Helper.F.Entry, Helper.F.Name, {},
                             NdType::makeFloat(8));
    const std::vector<Finding> Findings = auditWithLowIR(
        {Helper.F, User.F},
        {straightLineCallReturnPath(Helper.F.Entry, MallocVA, 0x9000, A)}, &Img,
        &Debug);
    const Finding *HelperLeak =
        findInFunction(Findings, VulnClass::HeapLeak, Helper.F.Entry);
    ASSERT_NE(HelperLeak, nullptr);
    EXPECT_EQ(HelperLeak->TheVerdict, Verdict::Unsafe) << HelperLeak->Detail;
    EXPECT_EQ(findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry),
              nullptr);
  }
}

TEST(AllocLifetime,
     NonPointerOrWidthMismatchedReturnCannotPublishStrongHeapSummary) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);

  auto Aggregate = std::make_shared<NdType>();
  Aggregate->Kind = NdTypeKind::Struct;
  Aggregate->Size = 16;
  TypeRef NarrowPointer = NdType::makePtr();
  NarrowPointer->Size = 4;
  const std::array<TypeRef, 3> ReturnTypes = {NdType::makeInt(TRI.PointerSize),
                                              Aggregate, NarrowPointer};

  for (const TypeRef &ReturnType : ReturnTypes) {
    SCOPED_TRACE(static_cast<int>(ReturnType->Kind));
    SCOPED_TRACE(ReturnType->Size);
    FB Helper("not_pointer_factory", 0x200);
    const int Block = Helper.block();
    const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Helper.call(Block, "malloc", Allocation,
                {MedVar::makeConst(16, TRI.PointerSize)});
    Helper.ret(Block, {Allocation});

    FB User("user", 0x100);
    const int UserBlock = User.block();
    User.call(UserBlock, "not_pointer_factory", temp(9, TRI.PointerSize), {},
              Helper.F.Entry);
    User.ret(UserBlock, {});

    TypedFunctionDebug Debug(Helper.F.Entry, Helper.F.Name, {}, ReturnType);
    const std::vector<Finding> Findings =
        audit({Helper.F, User.F}, &Img, false, false, &Debug);
    const Finding *CallerLeak =
        findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
    ASSERT_NE(CallerLeak, nullptr);
    EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown);
    EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << CallerLeak->Detail;
  }
}

TEST(AllocLifetime, ConflictingVoidAndGenericValueEvidenceFailsClosed) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  FB Helper("conflicting_contract", 0x200);
  Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsValue;
  const int Block = Helper.block();
  const MedVar Allocation = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
  Helper.call(Block, "malloc", Allocation,
              {MedVar::makeConst(16, TRI.PointerSize)});
  Helper.ret(Block, {Allocation});

  TypedFunctionDebug Debug(Helper.F.Entry, Helper.F.Name, {},
                           NdType::makeVoid());
  const std::vector<Finding> Findings =
      audit({Helper.F}, &Img, false, false, &Debug);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_NE(Leak->Detail.find("heap handle may escape"), std::string::npos)
      << Leak->Detail;
}

TEST(AllocLifetime, UnauthenticatedHeapReturnPropagatesAsMayAcrossCallers) {
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    const TargetRegInfo &TRI = getTargetRegInfo(A);

    FB Source("maybe_factory", 0x300);
    const int SourceBlock = Source.block();
    const MedVar SourceResult = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Source.call(SourceBlock, "malloc", SourceResult,
                {MedVar::makeConst(16, TRI.PointerSize)});
    Source.ret(SourceBlock, A == Arch::AArch64
                                ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                            TRI.PointerSize)}
                                : std::vector<MedVar>{SourceResult});

    FB Wrapper("wrapper", 0x200);
    Wrapper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
    const int WrapperBlock = Wrapper.block();
    const MedVar WrapperResult = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
    Wrapper.call(WrapperBlock, "maybe_factory", WrapperResult, {},
                 Source.F.Entry);
    Wrapper.ret(WrapperBlock, A == Arch::AArch64
                                  ? std::vector<MedVar>{mkReg(
                                        TRI.LinkRegister, 1, TRI.PointerSize)}
                                  : std::vector<MedVar>{WrapperResult});

    FB LeakingCaller("leaking_caller", 0x100);
    const int LeakingBlock = LeakingCaller.block();
    LeakingCaller.call(LeakingBlock, "wrapper", temp(9, TRI.PointerSize), {},
                       Wrapper.F.Entry);
    LeakingCaller.ret(LeakingBlock, {});

    const std::vector<Finding> LeakingFindings =
        audit({Source.F, Wrapper.F, LeakingCaller.F}, &Img);
    const Finding *CallerLeak = findInFunction(
        LeakingFindings, VulnClass::HeapLeak, LeakingCaller.F.Entry);
    ASSERT_NE(CallerLeak, nullptr);
    EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown);
    EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
              std::string::npos)
        << CallerLeak->Detail;

    FB FreeingCaller("freeing_caller", 0x100);
    const int FreeingBlock = FreeingCaller.block();
    const MedVar CallResult = temp(9, TRI.PointerSize);
    FreeingCaller.call(FreeingBlock, "wrapper", CallResult, {},
                       Wrapper.F.Entry);
    FreeingCaller.call(FreeingBlock, "free", MedVar{}, {CallResult});
    FreeingCaller.ret(FreeingBlock, {});

    const std::vector<Finding> FreeingFindings =
        audit({Source.F, Wrapper.F, FreeingCaller.F}, &Img);
    EXPECT_EQ(findInFunction(FreeingFindings, VulnClass::HeapLeak,
                             FreeingCaller.F.Entry),
              nullptr);
    EXPECT_EQ(findInFunction(FreeingFindings, VulnClass::DoubleFree,
                             FreeingCaller.F.Entry),
              nullptr);
    EXPECT_EQ(findInFunction(FreeingFindings, VulnClass::UseAfterFree,
                             FreeingCaller.F.Entry),
              nullptr);

    FB MisusingCaller("misusing_caller", 0x100);
    const int MisusingBlock = MisusingCaller.block();
    const MedVar MisusedResult = temp(9, TRI.PointerSize);
    MisusingCaller.call(MisusingBlock, "wrapper", MisusedResult, {},
                        Wrapper.F.Entry);
    MisusingCaller.call(MisusingBlock, "free", MedVar{}, {MisusedResult});
    MisusingCaller.call(MisusingBlock, "free", MedVar{}, {MisusedResult});
    MisusingCaller.op(MisusingBlock, NdOp::LOAD, temp(10), {MisusedResult});
    MisusingCaller.ret(MisusingBlock, {});

    const std::vector<Finding> MisusingFindings =
        audit({Source.F, Wrapper.F, MisusingCaller.F}, &Img);
    const Finding *Double = findInFunction(
        MisusingFindings, VulnClass::DoubleFree, MisusingCaller.F.Entry);
    const Finding *Use = findInFunction(
        MisusingFindings, VulnClass::UseAfterFree, MisusingCaller.F.Entry);
    ASSERT_NE(Double, nullptr);
    ASSERT_NE(Use, nullptr);
    EXPECT_EQ(Double->TheVerdict, Verdict::Unknown) << Double->Detail;
    EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
  }
}

TEST(AllocLifetime, NonDefaultAddressSpaceStoreIsNotALocalHeapSpill) {
  constexpr va_t MallocVA = 0x210;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("segmented_publish", 0x100);
  const int Block = B.block();
  const MedVar StackAddress = mkReg(kSP, 1);
  B.op(Block, NdOp::INT_SUB, StackAddress,
       {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
  B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000,
         MallocVA);
  B.op(Block, NdOp::STORE, MedVar{}, {StackAddress, temp(1)});
  B.F.Blocks[Block].Ops.back().MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  B.ret(Block, {});

  const std::vector<Finding> Findings = auditWithLowIR(
      {B.F},
      {straightLineCallReturnPath(B.F.Entry, MallocVA, 0x9000, Img.Arch)}, &Img,
      nullptr, /*StackRegs=*/true);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
}

TEST(AllocLifetime, NonDefaultAddressSpaceHeapUseIsPotential) {
  struct Case {
    NdOp Opcode;
    NdMemoryAddressSpace AddressSpace;
  } Cases[] = {
      {NdOp::LOAD, NdMemoryAddressSpace::X86FS},
      {NdOp::STORE, NdMemoryAddressSpace::X86GS},
      {NdOp::ATOMIC_XCHG, NdMemoryAddressSpace::X86FS},
      {NdOp::ATOMIC_ADD, NdMemoryAddressSpace::X86GS},
      {NdOp::ATOMIC_CMPXCHG, NdMemoryAddressSpace::X86GS},
  };

  BinaryImage Img;
  Img.Arch = Arch::X64;
  for (const Case &C : Cases) {
    SCOPED_TRACE(static_cast<unsigned>(C.Opcode));
    FB B("segmented_use", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    B.call(Block, "free", MedVar{}, {temp(1)});
    switch (C.Opcode) {
    case NdOp::LOAD:
      B.op(Block, C.Opcode, temp(2), {temp(1)});
      break;
    case NdOp::STORE:
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
      B.op(Block, C.Opcode, C.Opcode == NdOp::STORE ? MedVar{} : temp(2),
           {temp(1), MedVar::makeConst(0, 8)});
      break;
    case NdOp::ATOMIC_CMPXCHG:
      B.op(Block, C.Opcode, temp(2),
           {temp(1), MedVar::makeConst(0, 8), MedVar::makeConst(0, 8)});
      break;
    default:
      FAIL() << "unexpected memory opcode";
    }
    B.F.Blocks[Block].Ops.back().MemoryAddressSpace = C.AddressSpace;
    B.ret(Block, {});

    const std::vector<Finding> Findings = audit({B.F}, &Img);
    const Finding *Use = find(Findings, VulnClass::UseAfterFree);
    ASSERT_NE(Use, nullptr);
    EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
    EXPECT_EQ(Use->TheConfidence, Confidence::Low) << Use->Detail;
  }
}

TEST(AllocLifetime, NonDefaultAddressSpaceDoesNotCrossDefaultStackDomain) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  for (const NdOp Opcode : {NdOp::LOAD, NdOp::STORE, NdOp::ATOMIC_XCHG,
                            NdOp::ATOMIC_ADD, NdOp::ATOMIC_CMPXCHG}) {
    SCOPED_TRACE(static_cast<unsigned>(Opcode));
    FB B("segmented_stack_domain", 0x100);
    const int Block = B.block();
    const MedVar StackAddress = mkReg(kSP, 1);
    B.op(Block, NdOp::INT_SUB, StackAddress,
         {mkReg(kSP, 0), MedVar::makeConst(0x20, 8)});
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)});

    if (Opcode == NdOp::STORE) {
      B.op(Block, Opcode, MedVar{}, {StackAddress, temp(1)});
      B.F.Blocks[Block].Ops.back().MemoryAddressSpace =
          NdMemoryAddressSpace::X86GS;
      B.op(Block, NdOp::LOAD, temp(2), {StackAddress});
    } else {
      B.op(Block, NdOp::STORE, MedVar{}, {StackAddress, temp(1)});
      if (Opcode == NdOp::LOAD) {
        B.op(Block, Opcode, temp(2), {StackAddress});
      } else if (Opcode == NdOp::ATOMIC_CMPXCHG) {
        B.op(Block, Opcode, temp(2),
             {StackAddress, MedVar::makeConst(0, 8), MedVar::makeConst(0, 8)});
      } else {
        B.op(Block, Opcode, temp(2), {StackAddress, MedVar::makeConst(0, 8)});
      }
      B.F.Blocks[Block].Ops.back().MemoryAddressSpace =
          NdMemoryAddressSpace::X86FS;
    }

    B.call(Block, "free", MedVar{}, {temp(2)});
    B.op(Block, NdOp::LOAD, temp(3), {temp(1)});
    B.ret(Block, {});

    EXPECT_FALSE(
        has(audit({B.F}, &Img, /*StackRegs=*/true), VulnClass::UseAfterFree));
  }
}

TEST(AllocLifetime, NonDefaultAddressSpaceAtomicPublicationIsPotential) {
  constexpr va_t MallocVA = 0x210;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  for (const NdOp Opcode : {NdOp::ATOMIC_XCHG, NdOp::ATOMIC_CMPXCHG}) {
    SCOPED_TRACE(static_cast<unsigned>(Opcode));
    FB B("segmented_atomic_publish", 0x100);
    const int Block = B.block();
    B.call(Block, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000,
           MallocVA);
    if (Opcode == NdOp::ATOMIC_XCHG) {
      B.op(Block, Opcode, temp(2), {MedVar::makeConst(0x8000, 8), temp(1)});
    } else {
      B.op(Block, Opcode, temp(2),
           {MedVar::makeConst(0x8000, 8), MedVar::makeConst(0, 8), temp(1)});
    }
    B.F.Blocks[Block].Ops.back().MemoryAddressSpace =
        NdMemoryAddressSpace::X86FS;
    B.ret(Block, {});

    const std::vector<Finding> Findings = auditWithLowIR(
        {B.F},
        {straightLineCallReturnPath(B.F.Entry, MallocVA, 0x9000, Img.Arch)},
        &Img);
    const Finding *Leak = find(Findings, VulnClass::HeapLeak);
    ASSERT_NE(Leak, nullptr);
    EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  }
}

TEST(AllocLifetime, NonDefaultAddressSpacePublicationSummaryIsPotential) {
  BinaryImage Img;
  Img.Arch = Arch::X64;

  FB Publish("segmented_publish", 0x200);
  Publish.F.Params = {temp(0)};
  Publish.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
  const int PublishBlock = Publish.block();
  Publish.op(PublishBlock, NdOp::STORE, MedVar{},
             {MedVar::makeConst(0x8000, 8), Publish.F.Params.front()});
  Publish.F.Blocks[PublishBlock].Ops.back().MemoryAddressSpace =
      NdMemoryAddressSpace::X86GS;
  Publish.ret(PublishBlock, {});

  FB User("user", 0x100);
  const int UserBlock = User.block();
  User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(UserBlock, Publish.F.Name, MedVar{}, {temp(1)}, Publish.F.Entry);
  User.ret(UserBlock, {});

  const std::vector<Finding> Findings = audit({Publish.F, User.F}, &Img);
  const Finding *CallerLeak =
      findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
  ASSERT_NE(CallerLeak, nullptr);
  EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
}

TEST(AllocLifetime, AtomicOwnershipPublicationDistinguishesCertaintyAndPaths) {
  enum class Case {
    XchgAllExits,
    CmpXchgAllExits,
    XchgSibling,
    XchgUnknownDst
  };
  for (const Case C : {Case::XchgAllExits, Case::CmpXchgAllExits,
                       Case::XchgSibling, Case::XchgUnknownDst}) {
    SCOPED_TRACE(static_cast<int>(C));
    FB Helper("atomic_publish", 0x200);
    Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    const int Entry = Helper.block();
    const MedVar Allocation = temp(1);
    Helper.call(Entry, "malloc", Allocation, {MedVar::makeConst(16, 8)});

    int Publish = Entry;
    if (C == Case::XchgSibling) {
      Publish = Helper.block();
      const int Leak = Helper.block();
      Helper.succ(Entry, Publish);
      Helper.succ(Entry, Leak);
      Helper.ret(Leak, {});
    }
    const MedVar Address =
        C == Case::XchgUnknownDst ? temp(20) : MedVar::makeConst(0x8000, 8);
    if (C == Case::CmpXchgAllExits) {
      Helper.op(Publish, NdOp::ATOMIC_CMPXCHG, temp(3),
                {Address, MedVar::makeConst(0, 8), Allocation});
    } else {
      Helper.op(Publish, NdOp::ATOMIC_XCHG, temp(3), {Address, Allocation});
    }
    Helper.ret(Publish, {});

    const std::vector<Finding> Findings = audit({Helper.F});
    const Finding *Leak = find(Findings, VulnClass::HeapLeak);
    if (C == Case::XchgAllExits) {
      EXPECT_EQ(Leak, nullptr);
    } else {
      ASSERT_NE(Leak, nullptr);
      EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
      EXPECT_NE(Leak->Detail.find("heap handle may escape"), std::string::npos)
          << Leak->Detail;
    }
  }
}

TEST(AllocLifetime, AtomicCmpXchgExpectedValueIsNotPublished) {
  constexpr va_t MallocVA = 0x210;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB Helper("cmpxchg_expected", 0x200);
  Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
  const int Block = Helper.block();
  const MedVar Allocation = temp(1);
  Helper.call(Block, "malloc", Allocation, {MedVar::makeConst(16, 8)}, 0x9000,
              MallocVA);
  Helper.op(
      Block, NdOp::ATOMIC_CMPXCHG, temp(3),
      {MedVar::makeConst(0x8000, 8), Allocation, MedVar::makeConst(0, 8)});
  Helper.ret(Block, {});

  const std::vector<Finding> Findings = auditWithLowIR(
      {Helper.F},
      {straightLineCallReturnPath(Helper.F.Entry, MallocVA, 0x9000, Img.Arch)},
      &Img);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unsafe) << Leak->Detail;
}

TEST(AllocLifetime, NarrowAtomicXchgValueIsOnlyPotentialPublication) {
  FB Helper("narrow_xchg", 0x200);
  Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
  const int Block = Helper.block();
  const MedVar Allocation = temp(1);
  Helper.call(Block, "malloc", Allocation, {MedVar::makeConst(16, 8)});
  const MedVar Narrow = temp(2, 4);
  Helper.op(Block, NdOp::COPY, Narrow, {Allocation});
  Helper.op(Block, NdOp::ATOMIC_XCHG, temp(3),
            {MedVar::makeConst(0x8000, 8), Narrow});
  Helper.ret(Block, {});

  const std::vector<Finding> Findings = audit({Helper.F});
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  EXPECT_NE(Leak->Detail.find("heap handle may escape"), std::string::npos)
      << Leak->Detail;
}

TEST(AllocLifetime,
     PublicationRequiresPointerAddressAndCompleteAtomicAccessWidth) {
  enum class Case { StoreNarrowAddress, XchgNarrowAddress, XchgNarrowOutput };
  for (const Case C : {Case::StoreNarrowAddress, Case::XchgNarrowAddress,
                       Case::XchgNarrowOutput}) {
    SCOPED_TRACE(static_cast<int>(C));
    BinaryImage Img;
    Img.Arch = Arch::X64;
    FB Helper("width_checked_publish", 0x200);
    Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    const int Block = Helper.block();
    const MedVar Allocation = temp(1, 8);
    Helper.call(Block, "malloc", Allocation, {MedVar::makeConst(16, 8)});
    const MedVar Address = MedVar::makeConst(
        0x8000,
        C == Case::XchgNarrowAddress || C == Case::StoreNarrowAddress ? 4 : 8);
    if (C == Case::StoreNarrowAddress) {
      Helper.op(Block, NdOp::STORE, MedVar{}, {Address, Allocation});
    } else {
      Helper.op(Block, NdOp::ATOMIC_XCHG,
                temp(3, C == Case::XchgNarrowOutput ? 4 : 8),
                {Address, Allocation});
    }
    Helper.ret(Block, {});

    const std::vector<Finding> Findings = audit({Helper.F}, &Img);
    const Finding *Leak = find(Findings, VulnClass::HeapLeak);
    ASSERT_NE(Leak, nullptr);
    EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
    EXPECT_NE(Leak->Detail.find("heap handle may escape"), std::string::npos)
        << Leak->Detail;
  }
}

TEST(AllocLifetime, AtomicParameterPublicationUsesAllExitSummary) {
  enum class Case { XchgAllExits, CmpXchgAllExits, XchgSibling };
  for (const Case C :
       {Case::XchgAllExits, Case::CmpXchgAllExits, Case::XchgSibling}) {
    SCOPED_TRACE(static_cast<int>(C));
    FB Publish("atomic_publish", 0x200);
    Publish.F.Params = {temp(0)};
    Publish.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
    const int Entry = Publish.block();
    int Transfer = Entry;
    if (C == Case::XchgSibling) {
      Transfer = Publish.block();
      const int Other = Publish.block();
      Publish.succ(Entry, Transfer);
      Publish.succ(Entry, Other);
      Publish.ret(Other, {});
    }
    if (C == Case::CmpXchgAllExits) {
      Publish.op(Transfer, NdOp::ATOMIC_CMPXCHG, temp(3),
                 {MedVar::makeConst(0x8000, 8), MedVar::makeConst(0, 8),
                  Publish.F.Params.front()});
    } else {
      Publish.op(Transfer, NdOp::ATOMIC_XCHG, temp(3),
                 {MedVar::makeConst(0x8000, 8), Publish.F.Params.front()});
    }
    Publish.ret(Transfer, {});

    FB User("user", 0x100);
    const int UserBlock = User.block();
    User.call(UserBlock, "malloc", temp(1), {MedVar::makeConst(16, 8)});
    User.call(UserBlock, "atomic_publish", MedVar{}, {temp(1)},
              Publish.F.Entry);
    User.ret(UserBlock, {});

    const std::vector<Finding> Findings = audit({Publish.F, User.F});
    const Finding *CallerLeak =
        findInFunction(Findings, VulnClass::HeapLeak, User.F.Entry);
    if (C == Case::XchgAllExits) {
      EXPECT_EQ(CallerLeak, nullptr);
    } else {
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
      EXPECT_NE(CallerLeak->Detail.find("heap handle may escape"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, MissingSuccessorCannotCompleteAllExitPublicationProof) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB Helper("malformed_cfg_publish", 0x200);
  Helper.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
  const int Entry = Helper.block();
  const int Publish = Helper.block();
  Helper.succ(Entry, Publish);
  Helper.F.Blocks[Entry].Succs.push_back(999);
  const MedVar Allocation = temp(1, 8);
  Helper.call(Entry, "malloc", Allocation, {MedVar::makeConst(16, 8)});
  Helper.op(Publish, NdOp::STORE, MedVar{},
            {MedVar::makeConst(0x8000, 8), Allocation});
  Helper.ret(Publish, {});

  const std::vector<Finding> Findings = audit({Helper.F}, &Img);
  const Finding *Leak = find(Findings, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  EXPECT_NE(Leak->Detail.find("heap handle may escape"), std::string::npos)
      << Leak->Detail;
}

TEST(AllocLifetime, UnresolvedCFGEdgeDowngradesHeapReturnSummaryToMay) {
  enum class EdgeKind {
    OrdinaryMissingBlock,
    ExternalExceptionalTarget,
    TerminalWithoutReturn,
  };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const EdgeKind Kind :
         {EdgeKind::OrdinaryMissingBlock, EdgeKind::ExternalExceptionalTarget,
          EdgeKind::TerminalWithoutReturn}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(static_cast<unsigned>(Kind));
      BinaryImage Img;
      Img.Arch = A;
      const TargetRegInfo &TRI = getTargetRegInfo(A);

      FB Factory("malformed_factory", 0x200);
      Factory.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsPointer;
      const int Entry = Factory.block();
      const int Returned = Factory.block();
      Factory.succ(Entry, Returned);
      if (Kind == EdgeKind::OrdinaryMissingBlock) {
        Factory.F.Blocks[Entry].Succs.push_back(999);
      } else if (Kind == EdgeKind::ExternalExceptionalTarget) {
        ExceptionalEdge Edge;
        Edge.BlockId = -1;
        Edge.TargetVA = 0xdead;
        Factory.F.Blocks[Entry].ExceptionalSuccs.push_back(Edge);
      } else {
        const int Unterminated = Factory.block();
        Factory.succ(Entry, Unterminated);
      }
      const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Factory.call(Entry, "malloc", Result,
                   {MedVar::makeConst(16, TRI.PointerSize)});
      Factory.ret(Returned, A == Arch::AArch64
                                ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 1,
                                                            TRI.PointerSize)}
                                : std::vector<MedVar>{Result});

      FB Caller("caller", 0x100);
      Caller.F.ReturnValueEvidence = MedReturnValueEvidence::ReturnsNoValue;
      const int CallerBlock = Caller.block();
      Caller.call(CallerBlock, Factory.F.Name, temp(9, TRI.PointerSize), {},
                  Factory.F.Entry);
      Caller.ret(CallerBlock, {});

      const std::vector<Finding> Findings = audit({Factory.F, Caller.F}, &Img);
      const Finding *CallerLeak =
          findInFunction(Findings, VulnClass::HeapLeak, Caller.F.Entry);
      ASSERT_NE(CallerLeak, nullptr);
      EXPECT_EQ(CallerLeak->TheVerdict, Verdict::Unknown) << CallerLeak->Detail;
      EXPECT_NE(CallerLeak->Detail.find("callee may return heap ownership"),
                std::string::npos)
          << CallerLeak->Detail;
    }
  }
}

TEST(AllocLifetime, OwnershipTransferOnOneBranchDoesNotHideSiblingLeak) {
  enum class TransferKind { Return, Store, CalleeCapture };
  for (const Arch A : {Arch::X64, Arch::AArch64}) {
    for (const TransferKind Kind : {TransferKind::Return, TransferKind::Store,
                                    TransferKind::CalleeCapture}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(Kind));
      BinaryImage Img;
      Img.Arch = A;
      const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);

      FB Helper("partial_transfer", 0x200);
      Helper.F.ReturnValueEvidence =
          Kind == TransferKind::Return ? MedReturnValueEvidence::ReturnsPointer
                                       : MedReturnValueEvidence::ReturnsNoValue;
      const int Entry = Helper.block();
      const int Transfer = Helper.block();
      const int Leak = Helper.block();
      Helper.succ(Entry, Transfer);
      Helper.succ(Entry, Leak);
      const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.PointerSize);
      Helper.call(Entry, "malloc", Result,
                  {MedVar::makeConst(16, TRI.PointerSize)});

      std::vector<MedFunc> Functions;
      switch (Kind) {
      case TransferKind::Return:
        Helper.ret(Transfer, A == Arch::AArch64
                                 ? std::vector<MedVar>{mkReg(
                                       TRI.LinkRegister, 1, TRI.PointerSize)}
                                 : std::vector<MedVar>{Result});
        break;
      case TransferKind::Store:
        Helper.op(Transfer, NdOp::STORE, MedVar{},
                  {MedVar::makeConst(0x8000, TRI.PointerSize), Result});
        Helper.ret(Transfer, {});
        break;
      case TransferKind::CalleeCapture: {
        FB Capture("capture", 0x300);
        Capture.F.Params = {temp(0, TRI.PointerSize)};
        const int CaptureBlock = Capture.block();
        Capture.op(CaptureBlock, NdOp::STORE, MedVar{},
                   {MedVar::makeConst(0x8000, TRI.PointerSize),
                    Capture.F.Params.front()});
        Capture.ret(CaptureBlock, {});
        Helper.call(Transfer, "capture", MedVar{}, {Result}, Capture.F.Entry);
        Helper.ret(Transfer, {});
        Functions.push_back(std::move(Capture.F));
        break;
      }
      }

      if (Kind == TransferKind::Return) {
        const MedVar Other = mkReg(TRI.IntReturnReg, 2, TRI.PointerSize);
        Helper.op(Leak, NdOp::COPY, Other,
                  {MedVar::makeConst(0, TRI.PointerSize)});
        Helper.ret(Leak, A == Arch::AArch64
                             ? std::vector<MedVar>{mkReg(TRI.LinkRegister, 2,
                                                         TRI.PointerSize)}
                             : std::vector<MedVar>{Other});
      } else {
        Helper.ret(Leak, {});
      }
      Functions.insert(Functions.begin(), std::move(Helper.F));

      const auto Findings = audit(std::move(Functions), &Img);
      const Finding *HelperLeak = nullptr;
      for (const Finding &F : Findings)
        if (F.Class == VulnClass::HeapLeak && F.FuncEntry == 0x200)
          HelperLeak = &F;
      ASSERT_NE(HelperLeak, nullptr);
      EXPECT_EQ(HelperLeak->TheVerdict, Verdict::Unknown) << HelperLeak->Detail;
    }
  }
}

TEST(AllocLifetime, LeakOnOneExitPath) {
  FB B("f", 0x100);
  int b0 = B.block();
  int b1 = B.block();
  int b2 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.succ(b0, b1);
  B.succ(b0, b2);
  B.ret(b1, {});
  B.call(b2, "free", MedVar{}, {temp(1)});
  B.ret(b2, {});
  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::HeapLeak));
}

TEST(AllocLifetime, GuardedFreeWithoutLowIRFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  int b1 = B.block();
  int b2 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.op(b0, NdOp::INT_NOTEQUAL, temp(3), {temp(1), MedVar::makeConst(0, 8)});
  B.succ(b0, b1);
  B.succ(b0, b2);
  B.call(b1, "free", MedVar{}, {temp(1)});
  B.ret(b1, {});
  B.ret(b2, {});
  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
}

TEST(AllocLifetime, ReallocResultLeak) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "realloc", temp(2), {temp(1), MedVar::makeConst(32, 8)});
  B.ret(b0, {});
  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::HeapLeak));
}

TEST(AllocLifetime, ReallocIsNotAnUnconditionalRelease) {
  FB B("f", 0x100);
  int b0 = B.block();
  int failure = B.block();
  int success = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "realloc", temp(2), {temp(1), MedVar::makeConst(32, 8)});
  B.op(b0, NdOp::INT_EQUAL, temp(3), {temp(2), MedVar::makeConst(0, 8)});
  B.succ(b0, failure);
  B.succ(b0, success);
  B.op(failure, NdOp::LOAD, temp(4), {temp(1)});
  B.call(failure, "free", MedVar{}, {temp(1)});
  B.ret(failure, {});
  B.call(success, "free", MedVar{}, {temp(2)});
  B.ret(success, {});

  auto Fs = audit({B.F});
  EXPECT_FALSE(has(Fs, VulnClass::UseAfterFree));
  EXPECT_FALSE(has(Fs, VulnClass::DoubleFree));
}

TEST(AllocLifetime, ReallocfAlwaysReleasesOriginalAllocation) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  B.call(b0, "reallocf", temp(2), {temp(1), MedVar::makeConst(32, 8)});
  B.op(b0, NdOp::LOAD, temp(3), {temp(1)}, 0x408);
  B.call(b0, "free", MedVar{}, {temp(2)});
  B.ret(b0, {});

  auto Fs = audit({B.F});
  EXPECT_TRUE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, FreeWrapperUseAfterFree) {
  FB Wrap("xfree", 0x200);
  Wrap.F.Params.push_back(temp(0));
  int w0 = Wrap.block();
  Wrap.call(w0, "free", MedVar{}, {temp(0)});
  Wrap.ret(w0, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "xfree", MedVar{}, {temp(1)}, 0x200, 0x400);
  User.op(u0, NdOp::LOAD, temp(2), {temp(1)}, 0x408);
  User.ret(u0, {});

  auto Fs = audit({Wrap.F, User.F});
  EXPECT_TRUE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, FreeWrapperSummaryFollowsForwardedParameter) {
  FB Wrap("xfree", 0x200);
  Wrap.F.Params.push_back(temp(0));
  int w0 = Wrap.block();
  Wrap.op(w0, NdOp::COPY, temp(4), {temp(0)});
  Wrap.call(w0, "free", MedVar{}, {temp(4)});
  Wrap.ret(w0, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(1), {MedVar::makeConst(16, 8)});
  User.call(u0, "xfree", MedVar{}, {temp(1)}, 0x200, 0x400);
  User.op(u0, NdOp::LOAD, temp(2), {temp(1)}, 0x408);
  User.ret(u0, {});

  auto Fs = audit({Wrap.F, User.F});
  EXPECT_TRUE(has(Fs, VulnClass::UseAfterFree));
}

TEST(AllocLifetime, FreeWrapperSummaryPreservesEveryReleasedParameter) {
  FB Wrap("release_pair", 0x200);
  Wrap.F.Params.push_back(temp(0));
  Wrap.F.Params.push_back(temp(1));
  int w0 = Wrap.block();
  Wrap.call(w0, "free", MedVar{}, {temp(0)});
  Wrap.call(w0, "free", MedVar{}, {temp(1)});
  Wrap.ret(w0, {});

  FB User("user", 0x100);
  int u0 = User.block();
  User.call(u0, "malloc", temp(10), {MedVar::makeConst(16, 8)});
  User.call(u0, "malloc", temp(11), {MedVar::makeConst(16, 8)});
  User.call(u0, "release_pair", MedVar{}, {temp(10), temp(11)}, 0x200, 0x400);
  User.op(u0, NdOp::LOAD, temp(12), {temp(10)}, 0x408);
  User.op(u0, NdOp::LOAD, temp(13), {temp(11)}, 0x410);
  User.ret(u0, {});

  auto Fs = audit({Wrap.F, User.F});
  EXPECT_EQ(count(Fs, VulnClass::UseAfterFree), 2u);
}

TEST(AllocLifetime, UnknownCalleeReceivingHandleFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.call(b0, "opaque_runtime", MedVar{}, {temp(1)}, 0x9200, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, UnknownCallBeforeAllocationOnLoopBackedgeFailsClosed) {
  FB B("f", 0x100);
  int Loop = B.block();
  int Exit = B.block();
  B.call(Loop, "opaque_runtime", MedVar{}, {}, 0x9200, 0x400);
  B.call(Loop, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x408);
  B.succ(Loop, Loop);
  B.succ(Loop, Exit);
  B.ret(Exit, {});

  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
  EXPECT_EQ(Leak->Detail,
            "heap lifetime depends on a call with unrecovered arguments");
}

TEST(AllocLifetime, MissingFreeArgumentFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.call(b0, "free", MedVar{}, {}, 0x9100, 0x408);
  B.ret(b0, {});

  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, MissingAllocationResultFailsClosed) {
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", MedVar{}, {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.ret(b0, {});

  auto Fs = audit({B.F});
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low);
}

TEST(AllocLifetime, N32OnlyTheABIResultRegisterCarriesAWideHeapHandle) {
  for (const Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    BinaryImage Img;
    Img.Arch = A;
    Img.Format = BinaryFormat::ELF;
    const auto &TRI = getTargetRegInfo(A);
    const MedVar Result = mkReg(TRI.IntReturnReg, 1, TRI.FullRegWidth);
    const MedVar Argument =
        mkReg(TRI.integerParamRegs(Img.Format).front(), 1, TRI.FullRegWidth);
    for (const MedVar &Output : {Result, Argument, temp(1, 8)}) {
      FB B("f", 0x100);
      const int Block = B.block();
      B.call(Block, "malloc", Output, {MedVar::makeConst(16, 4)});
      const MedVar Passed = mkReg(Argument.RegOff, 2, TRI.FullRegWidth);
      B.op(Block, NdOp::COPY, Passed, {Output});
      B.call(Block, "free", {}, {Passed});
      B.ret(Block, {});
      const auto Findings = audit({B.F}, &Img);
      const Finding *Leak = find(Findings, VulnClass::HeapLeak);
      if (Output.Kind == MedVar::Reg && Output.RegOff == TRI.IntReturnReg) {
        EXPECT_EQ(Leak, nullptr);
      } else {
        ASSERT_NE(Leak, nullptr);
        EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
        EXPECT_EQ(Leak->Detail,
                  "allocation result has incompatible target pointer width");
      }
    }
  }
}

TEST(AllocLifetime, N32UnprovenReleaseConstantsKeepHeapLifetimeUnknown) {
  using Provenance = ConstantAddressProvenance;
  for (const Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(static_cast<int>(A));
    BinaryImage Img;
    Img.Arch = A;
    Img.Format = BinaryFormat::ELF;
    const auto &TRI = getTargetRegInfo(A);
    for (const MedVar &Argument :
         {MedVar::makeConst(1ULL << 32, 8, Provenance::Scalar),
          MedVar::makeConst(0, 8, Provenance::DataAddress),
          MedVar::makeConst(0, 8),
          MedVar::makeConst(0, 2, Provenance::Scalar)}) {
      FB B("f", 0x100);
      const int Block = B.block();
      B.call(Block, "malloc", mkReg(TRI.IntReturnReg, 1, TRI.FullRegWidth),
             {MedVar::makeConst(16, TRI.PointerSize)});
      B.call(Block, "free", {}, {Argument});
      B.ret(Block, {});
      const auto Findings = audit({B.F}, &Img);
      const Finding *Leak = find(Findings, VulnClass::HeapLeak);
      ASSERT_NE(Leak, nullptr);
      EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown);
      EXPECT_EQ(Leak->Detail,
                "heap lifetime depends on a call with unrecovered arguments");
    }
  }
}

TEST(AllocLifetime, NarrowAllocationResultFailsClosed) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1, 1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F}, &Img);
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low) << Leak->Detail;
  EXPECT_EQ(Leak->Detail,
            "allocation result has incompatible target pointer width");
}

TEST(AllocLifetime, NarrowFreeArgumentFailsClosed) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.call(b0, "free", MedVar{}, {temp(1, 1)}, 0x9100, 0x408);
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F}, &Img);
  const Finding *Leak = find(Fs, VulnClass::HeapLeak);
  ASSERT_NE(Leak, nullptr);
  EXPECT_EQ(Leak->TheVerdict, Verdict::Unknown) << Leak->Detail;
  EXPECT_EQ(Leak->TheConfidence, Confidence::Low) << Leak->Detail;
  EXPECT_EQ(Leak->Detail,
            "heap lifetime depends on a call with unrecovered arguments");
}

TEST(AllocLifetime, NarrowMemoryAddressDoesNotProveUseAfterFree) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  FB B("f", 0x100);
  int b0 = B.block();
  B.call(b0, "malloc", temp(1), {MedVar::makeConst(16, 8)}, 0x9000, 0x400);
  B.call(b0, "free", MedVar{}, {temp(1)}, 0x9100, 0x408);
  B.op(b0, NdOp::LOAD, temp(2), {temp(1, 1)}, 0x410);
  B.ret(b0, {});

  const std::vector<Finding> Fs = audit({B.F}, &Img);
  const Finding *Use = find(Fs, VulnClass::UseAfterFree);
  ASSERT_NE(Use, nullptr);
  EXPECT_EQ(Use->TheVerdict, Verdict::Unknown) << Use->Detail;
  EXPECT_EQ(Use->TheConfidence, Confidence::Low) << Use->Detail;
  EXPECT_NE(Use->Detail.find("derived address may access"), std::string::npos)
      << Use->Detail;
}
