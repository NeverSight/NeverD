//===- MedParameterEntryTests.cpp - Pointer entry-value identity ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Local and forwarded pointer roles require an actual incoming value.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedSourceParameterUses.h"
#include "neverd/ir/med/MedTypePass.h"

#include <algorithm>
#include <initializer_list>
#include <vector>

using namespace neverd;

namespace {
void checkEntryIdentity(bool Forwarded) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (unsigned Mutation = 0; Mutation != 16; ++Mutation)
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(unsigned(Architecture));
        SCOPED_TRACE(Mutation);
        SCOPED_TRACE(Reverse);
        const auto &Registers = getTargetRegInfo(Architecture);
        const auto Bytes = Registers.PointerSize;
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.Id = 1;
        Parameter.TheArch = Architecture;
        Parameter.RegOff = Registers.IntParamRegs[0];
        Parameter.Size = Bytes;
        auto Incoming = Parameter;
        Incoming.Kind = MedVar::Reg;
        Incoming.Id = 100;
        auto Value = Incoming;
        MedFunc Function;
        Function.Entry = 0x1000;
        Function.Params = {Parameter};
        Function.Blocks.resize(1);
        auto &Block = Function.Blocks.front();
        Block.Id = 0;
        if (Mutation == 1 || Mutation == 10) {
          MedCallClobber Clobber;
          Clobber.Value = Incoming;
          if (Mutation == 10)
            ++Clobber.Value.Id;
          Function.CallClobbers.push_back(Clobber);
        } else if (Mutation == 2 || Mutation == 7 || Mutation == 8 ||
                   Mutation == 9) {
          MedOp Copy;
          Copy.Opcode = NdOp::COPY;
          Copy.Output = Incoming;
          if (Mutation == 7) {
            ++Copy.Output.Id;
            Copy.Output.Size = Bytes / 2;
          } else if (Mutation == 9) {
            Copy.Output.Kind = MedVar::Temp;
          }
          Copy.addInput(Mutation == 8 ? Incoming
                                      : MedVar::makeConst(7, Copy.Output.Size));
          Block.Ops.push_back(Copy);
        } else if (Mutation == 3) {
          PhiNode Phi;
          Phi.Output = Incoming;
          Phi.Args = {{1, MedVar::makeConst(7, Bytes)},
                      {2, MedVar::makeConst(11, Bytes)}};
          Block.Phis.push_back(Phi);
        } else if (Mutation == 4) {
          ++Value.SSAVer;
        } else if (Mutation == 5) {
          Value.Size /= 2;
        } else if (Mutation == 6 || Mutation == 11 || Mutation >= 14) {
          Value = Parameter;
          if (Mutation == 6)
            ++Value.Id;
          else if (Mutation == 11)
            Value.RegOff = Registers.IntParamRegs[1];
          else if (Mutation == 15)
            Value.Size /= 2;
        } else if (Mutation == 12) {
          auto Duplicate = Parameter;
          ++Duplicate.Id;
          Function.Params.push_back(Duplicate);
        } else if (Mutation == 13) {
          Value.Kind = MedVar::Temp;
        }

        MedOp Load;
        Load.Opcode = NdOp::LOAD;
        Load.addInput(Value);
        if (!Forwarded)
          Block.Ops.push_back(Load);
        MedFunc Leaf;
        Leaf.Entry = 0x2000;
        Leaf.Params = {Parameter};
        Leaf.Blocks.resize(1);
        Load.Inputs[0] = Incoming;
        Leaf.Blocks[0].Ops.push_back(Load);
        if (Forwarded) {
          MedCallInfo Call;
          Call.TargetAddr = Leaf.Entry;
          Call.Args = {Value};
          Function.CallInfos.push_back(Call);
        }
        MedFunc Outer;
        Outer.Entry = 0x3000;
        Outer.Params = Function.Params;
        MedCallInfo Call;
        Call.TargetAddr = Function.Entry;
        Call.Args = {Incoming};
        Outer.CallInfos.push_back(Call);
        std::vector<MedFunc> Functions{Outer, Function, Leaf};
        if (Reverse)
          std::reverse(Functions.begin(), Functions.end());
        propagateForwardedPointerParams(Functions, Architecture);
        const bool Pointer = Mutation == 0 || Mutation == 7 || Mutation == 8 ||
                             Mutation == 9 || Mutation == 10 || Mutation == 14;
        for (const auto &F : Functions) {
          ASSERT_FALSE(F.TypedParams.empty());
          EXPECT_EQ(F.TypedParams[0].Type->Size, Bytes);
          EXPECT_EQ(F.TypedParams[0].Type->Kind,
                    Pointer || F.Entry == Leaf.Entry ? NdTypeKind::Ptr
                                                     : NdTypeKind::Int);
        }
      }
}
} // namespace

TEST(MedParameterEntry, AddressUsesNeedTheIncomingValue) {
  checkEntryIdentity(false);
}

TEST(MedParameterEntry, ForwardedUsesNeedTheIncomingValue) {
  checkEntryIdentity(true);
}

TEST(MedParameterEntry, AlternativeLoadUsesOnlyTheSharedAddress) {
  MedOp Op;
  Op.Opcode = NdOp::INTRINSIC;
  Op.Output.Kind = MedVar::Temp;
  Op.Output.Size = 8;
  MedVar Address;
  Address.Kind = MedVar::Reg;
  Address.Size = 8;
  Op.addInput(
      MedVar::makeConst(unsigned(Intrinsic::A64_LinuxAlternativeLoad), 2));
  Op.addInput(Address);
  Op.addInput(MedVar::makeConst(8, 2));
  Op.addInput(MedVar::makeConst(59, 4));
  Op.addInput(MedVar::makeConst(1, 4));

  std::map<std::pair<int, int>, const MedOp *> Defs;
  const auto Check = [&](unsigned Expected) {
    unsigned Seen = 0;
    EXPECT_TRUE(
        visitOriginalMemoryPointerInputs(Op, Defs, [&](const MedVar &Input) {
          EXPECT_EQ(&Input, &Op.Inputs[1]);
          ++Seen;
        }));
    EXPECT_EQ(Seen, Expected);
  };
  Check(1);
  Op.Inputs[4] = MedVar::makeConst(0, 4);
  Check(1);
  Op.Inputs[4] = MedVar::makeConst(2, 4);
  Check(0);
  Op.Inputs[4] = MedVar::makeConst(1, 4);
  Op.Inputs[1].Size = 4;
  Check(0);
  Op.Inputs[1] = Address;
  Op.Output.Size = 4;
  Check(0);
  Op.Inputs[2] = MedVar::makeConst(4, 2);
  Check(1);
  Op.MemoryOrdering = NdMemoryOrdering::Acquire;
  Check(0);
  Op.MemoryOrdering = NdMemoryOrdering::None;
  Op.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  Check(0);
  Op.MemoryAddressSpace = NdMemoryAddressSpace::Default;
  Op.DoesNotReturn = true;
  Check(0);
  Op.DoesNotReturn = false;
  Op.IntrinsicOutputs.push_back(Op.Output);
  Check(0);
  Op.IntrinsicOutputs.clear();
  Op.Inputs[3] = Address;
  Check(0);
  Op.Inputs[3] = MedVar::makeConst(59, 4);
  Check(1);
  Op.NumInputs = 4;
  Check(0);

  Op.NumInputs = 5;
  Op.Inputs[1].SSAVer = 2;
  MedOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = Op.Inputs[1];
  Add.addInput(Address);
  Add.addInput(MedVar::makeConst(0xD38, 4));
  Defs[{Address.Id, 2}] = &Add;
  const auto Count = [&] {
    unsigned Seen = 0;
    EXPECT_TRUE(
        visitOriginalMemoryPointerInputs(Op, Defs, [&](const MedVar &Input) {
          EXPECT_EQ(&Input, Seen ? &Add.Inputs[0] : &Op.Inputs[1]);
          ++Seen;
        }));
    return Seen;
  };
  EXPECT_EQ(Count(), 2u);
  Add.Output.SSAVer = 1;
  Check(1);
  Add.Output = Op.Inputs[1];
  Add.Inputs[0].Size = 4;
  Check(1);
  Add.Inputs[0] = Address;
  Add.Inputs[1] = Address;
  Check(1);

  // X9 is defined here for the first time. Its zero SSA version has
  // a producer, unlike an incoming parameter with the same version.
  ++Op.Inputs[1].Id;
  Op.Inputs[1].RegOff += 8;
  Op.Inputs[1].SSAVer = 0;
  Add.Output = Op.Inputs[1];
  Add.Inputs[1] = MedVar::makeConst(0xD38, 4);
  Check(1);
  Defs[{Add.Output.Id, 0}] = &Add;
  EXPECT_EQ(Count(), 2u);
  Add.Inputs[0] = Add.Output;
  Check(1);
}

TEST(MedParameterEntry, AByteCursorStartsAtOneIntactParameter) {
  enum Shape {
    Read,
    Write,
    Preincrement,
    Wider,
    Mixed,
    MixedField,
    DifferentStep,
    MissingSeed,
    Clobbered,
    Narrow,
    Exceptional,
    NotSSA
  };
  for (auto A : {Arch::X64, Arch::ARM, Arch::X86, Arch::AArch64})
    for (auto Mode :
         {Read, Write, Preincrement, Wider, Mixed, MixedField, DifferentStep,
          MissingSeed, Clobbered, Narrow, Exceptional, NotSSA})
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << unsigned(A) << " " << Mode << " " << Reverse);
        const auto &TRI = getTargetRegInfo(A);
        const auto Word = TRI.PointerSize;
        MedVar P;
        P.Kind = MedVar::Param;
        P.Id = 0;
        P.Size = Word;
        P.TheArch = A;
        P.RegOff = A == Arch::X86 ? kNoParamReg : TRI.IntParamRegs.front();
        auto Entry = P;
        if (A != Arch::X86) {
          Entry.Kind = MedVar::Reg;
          Entry.Id = 1;
        }
        auto Cursor = Entry;
        Cursor.Kind = MedVar::Reg;
        Cursor.Id = 2;
        Cursor.SSAVer = 1;
        auto Step = Cursor;
        Step.SSAVer = 2;
        auto Latch = Step;
        Latch.SSAVer = 3;
        MedFunc F;
        F.Params = {P};
        F.SkippedSSA = Mode == NotSSA;
        F.Blocks.resize(2);
        F.Blocks[0].Id = 0;
        F.Blocks[0].Succs = {1};
        auto &Loop = F.Blocks[1];
        Loop.Id = 1;
        Loop.Preds = {0, 1};
        Loop.Succs = {1};
        PhiNode Phi;
        Phi.Output = Cursor;
        if (Mode == Clobbered) {
          MedCallClobber Kill;
          Kill.Value = Entry;
          F.CallClobbers.push_back(Kill);
        }
        if (Mode == Exceptional)
          Phi.ExceptionalEntry = Entry;
        if (Mode == MissingSeed)
          Entry = MedVar::makeConst(0, Word);
        if (Mode == Narrow)
          Entry.Size /= 2;
        Phi.Args = {{0, Entry}, {1, Latch}};
        if (Reverse)
          std::reverse(Phi.Args.begin(), Phi.Args.end());
        Loop.Phis.push_back(Phi);
        MedOp Add;
        Add.Opcode = NdOp::INT_ADD;
        Add.Output = Step;
        Add.addInput(Cursor);
        Add.addInput(MedVar::makeConst(Mode == DifferentStep ? 2 : 1, Word));
        MedOp Copy;
        Copy.Opcode = NdOp::COPY;
        Copy.Output = Latch;
        Copy.addInput(Step);
        MedOp Access;
        if (Mode == Write) {
          Access.Opcode = NdOp::STORE;
          Access.addInput(Cursor);
          Access.addInput(MedVar::makeConst(0, 1));
        } else {
          Access.Opcode = NdOp::LOAD;
          Access.Output.Id = 3;
          Access.Output.Size = Mode == Wider ? 4 : 1;
          Access.addInput(Mode == Preincrement ? Step : Cursor);
        }
        Loop.Ops = {Add, Copy, Access};
        if (Mode == Mixed || Mode == MixedField) {
          Access.Output.Id = 4;
          Access.Output.Size = 2;
          Access.Inputs[0] = Entry;
          if (Mode == MixedField) {
            Add.Output.Kind = MedVar::Temp;
            Add.Output.Id = 5;
            Add.Inputs[0] = Entry;
            Add.Inputs[1] = MedVar::makeConst(8, Word);
            F.Blocks.front().Ops.push_back(Add);
            Access.Inputs[0] = Add.Output;
          }
          F.Blocks.front().Ops.push_back(Access);
        }
        refreshInferredMedParameters(F, A);
        ASSERT_EQ(F.TypedParams.size(), 1u);
        const auto &T = F.TypedParams[0].Type;
        ASSERT_TRUE(T);
        EXPECT_EQ(T->Size, Word);
        const bool Byte = T->Kind == NdTypeKind::Ptr && T->Pointee &&
                          T->Pointee->Kind == NdTypeKind::Int &&
                          T->Pointee->Size == 1;
        EXPECT_EQ(Byte, Mode == Read || Mode == Write || Mode == Preincrement);
      }
}

TEST(MedParameterEntry, AStackArgumentCanAdvanceInItsIncomingSlot) {
  enum Shape {
    Plain,
    Extended,
    NoHome,
    NoAdvance,
    DifferentSlot,
    DoubleStep,
    Halfword,
    Overlap,
    OtherWrite,
    DifferentValue,
    AtOffset,
    Observed,
    IndependentSlot,
    OtherReload,
    OtherAccess,
    UnknownStore,
    ViaCall,
    UnrelatedByte,
    NoSSA
  };
  for (auto Mode : {Plain, Extended, NoHome, NoAdvance, DifferentSlot,
                    DoubleStep, Halfword, Overlap, OtherWrite, DifferentValue,
                    AtOffset, Observed, IndependentSlot, OtherReload,
                    OtherAccess, UnknownStore, ViaCall, UnrelatedByte, NoSSA}) {
    SCOPED_TRACE(Mode);
    const auto A = Arch::X86;
    const auto &TRI = getTargetRegInfo(A);
    MedVar P;
    P.Kind = MedVar::Param;
    P.Size = 4;
    P.Id = 0;
    P.TheArch = A;
    P.RegOff = kNoParamReg;
    MedFunc F;
    F.Params = {P};
    F.SkippedSSA = Mode == NoSSA;
    if (Mode != NoHome)
      F.MutableStackParamHomes = {{0, 4}};
    F.Blocks.resize(1);
    auto &Ops = F.Blocks.front().Ops;
    int NextId = 10;
    auto SP = P;
    SP.Kind = MedVar::Reg;
    SP.Id = NextId++;
    SP.RegOff = TRI.StackPointer;
    auto Value = [&](NdOp Code, std::initializer_list<MedVar> Args,
                     uint16_t Size = 4) {
      MedOp Op;
      Op.Opcode = Code;
      Op.Output.Kind = MedVar::Temp;
      Op.Output.Id = NextId++;
      Op.Output.Size = Size;
      Op.Output.TheArch = A;
      for (const auto &V : Args)
        Op.addInput(V);
      Ops.push_back(Op);
      return Op.Output;
    };
    auto Add = [&](MedVar V, int N) {
      return Value(NdOp::INT_ADD, {V, MedVar::makeConst(N, 4)});
    };
    auto Address = [&](MedVar V) {
      return Mode == Extended ? Value(NdOp::INT_ZEXT, {V}, 8) : V;
    };
    auto Store = [&](MedVar At, MedVar V) {
      MedOp Op;
      Op.Opcode = NdOp::STORE;
      Op.addInput(At);
      Op.addInput(V);
      Ops.push_back(Op);
    };
    auto Home = Address(Add(SP, 4));
    auto Cursor = Value(NdOp::LOAD, {Home});
    auto Next =
        Add(Mode == DifferentValue ? SP : Cursor, Mode == DoubleStep ? 2 : 1);
    if (Mode == Extended)
      Next = Value(NdOp::SUBBYTES, {Address(Next), MedVar::makeConst(0, 4)});
    if (Mode != NoAdvance)
      Store(Address(Add(SP, Mode == DifferentSlot ? 8 : 4)), Next);
    auto Dereferenced =
        Mode == UnrelatedByte ? Value(NdOp::LOAD, {Home}) : Cursor;
    Value(NdOp::LOAD,
          {Address(Mode == AtOffset ? Add(Cursor, 2) : Dereferenced)},
          Mode == Halfword ? 2 : 1);
    Ops.back().SourceObserved = Mode == Observed;
    if (Mode == Overlap)
      Store(Add(SP, 6), MedVar::makeConst(0, 2));
    if (Mode == OtherWrite)
      Store(Home, MedVar::makeConst(0, 4));
    if (Mode == IndependentSlot) {
      auto Q = P;
      Q.Id = 1;
      F.Params.push_back(Q);
      F.MutableStackParamHomes.emplace_back(1, 8);
      Store(Add(SP, 8), MedVar::makeConst(3, 4));
    }
    if (Mode == OtherReload)
      Value(NdOp::LOAD, {Value(NdOp::LOAD, {Home})}, 2);
    if (Mode == OtherAccess)
      Value(NdOp::LOAD, {Add(Cursor, 4)}, 2);
    if (Mode == UnknownStore) {
      auto Unknown = SP;
      Unknown.RegOff = TRI.IntReturnReg;
      Unknown.Id = NextId++;
      Store(Unknown, MedVar::makeConst(7, 4));
    }
    if (Mode == ViaCall)
      Value(NdOp::CALL, {MedVar::makeConst(0x2000, 4)});
    refreshInferredMedParameters(F, A);
    ASSERT_EQ(F.TypedParams.size(), F.Params.size());
    const auto &T = F.TypedParams.front().Type;
    ASSERT_TRUE(T);
    EXPECT_EQ(T->Kind == NdTypeKind::Ptr && T->Pointee &&
                  T->Pointee->Kind == NdTypeKind::Int && T->Pointee->Size == 1,
              Mode == Plain || Mode == Extended || Mode == IndependentSlot);
    EXPECT_EQ(F.Params.front(), P);
  }
}

TEST(MedParameterEntry, AnIndexedByteScanCanStartAtASpilledParameter) {
  enum Case {
    Plain,
    Views,
    Unsigned,
    Reversed,
    WideRead,
    OtherSlot,
    OtherStep,
    OtherSeed,
    Overlap,
    Clobber,
    UnknownWrite,
    Observed,
    DifferentIndex,
    WiderField,
    IndependentCall,
    Redefined,
    Exceptional,
    Shifted
  };
  for (auto Mode :
       {Plain, Views, Unsigned, Reversed, WideRead, OtherSlot, OtherStep,
        OtherSeed, Overlap, Clobber, UnknownWrite, Observed, DifferentIndex,
        WiderField, IndependentCall, Redefined, Exceptional, Shifted}) {
    SCOPED_TRACE(Mode);
    constexpr auto A = Arch::X64;
    const auto &TRI = getTargetRegInfo(A);
    MedVar P;
    P.Id = 0;
    P.Kind = MedVar::Param;
    P.Size = 8;
    P.TheArch = A;
    P.RegOff = TRI.IntParamRegs.front();
    auto SP = P;
    SP.Id = 1;
    SP.Kind = MedVar::Reg;
    SP.RegOff = TRI.StackPointer;
    auto Incoming = P;
    Incoming.Id = 2;
    Incoming.Kind = MedVar::Reg;
    Incoming.SSAVer = Mode == Redefined;
    MedFunc F;
    F.Params = {P};
    F.Blocks.resize(4);
    for (int I = 0; I != 4; ++I)
      F.Blocks[I].Id = I;
    auto Edge = [&](int From, int To) {
      F.Blocks[From].Succs.push_back(To);
      F.Blocks[To].Preds.push_back(From);
    };
    Edge(0, 1);
    Edge(1, 2);
    Edge(2, 1);
    Edge(1, 3);
    if (Mode == Exceptional)
      F.Blocks[1].ExceptionalPreds.emplace_back();
    int Block = 0, NextId = 10;
    auto Op = [&](NdOp Code, std::initializer_list<MedVar> Args,
                  uint16_t Size = 8) {
      auto &O = F.Blocks[Block].Ops.emplace_back();
      O.Opcode = Code;
      if (Size) {
        O.Output.Id = NextId++;
        O.Output.Size = Size;
        O.Output.Kind = MedVar::Temp;
        O.Output.TheArch = A;
      }
      for (const auto &V : Args)
        O.addInput(V);
      return O.Output;
    };
    auto Slot = [&](int Offset) {
      return Op(NdOp::INT_ADD, {SP, MedVar::makeConst(Offset, 8)});
    };
    auto Constant = [](unsigned V) { return MedVar::makeConst(V, 4); };
    Op(NdOp::STORE, {Slot(-32), Incoming}, 0);
    Op(NdOp::STORE, {Slot(-16), Constant(Mode == OtherSeed)}, 0);
    if (Mode == Overlap)
      Op(NdOp::STORE, {Slot(-28), Constant(1)}, 0);
    if (Mode == Clobber)
      Op(NdOp::CALL, {MedVar::makeConst(0x1000, 8)});
    Block = 1;
    if (Mode == UnknownWrite)
      Op(NdOp::STORE, {Incoming, Constant(0)}, 0);
    auto I = Op(NdOp::LOAD, {Slot(-16)}, 4);
    if (Mode == Views)
      I = Op(NdOp::SUBBYTES, {Op(NdOp::INT_ZEXT, {I}), Constant(0)}, 4);
    auto Index = Op(Mode == Unsigned ? NdOp::INT_ZEXT : NdOp::INT_SEXT, {I});
    if (Mode == Shifted)
      Index = Op(NdOp::INT_LEFT, {Index, Constant(1)});
    auto Base = Op(NdOp::LOAD, {Slot(Mode == OtherSlot ? -40 : -32)});
    if (Mode == Reversed)
      std::swap(Index, Base);
    auto Address = Op(NdOp::INT_ADD, {Base, Index});
    Op(NdOp::LOAD, {Address}, Mode == WideRead ? 2 : 1);
    F.Blocks[Block].Ops.back().SourceObserved = Mode == Observed;
    if (Mode == WiderField)
      Op(NdOp::LOAD, {Op(NdOp::INT_ADD, {Base, MedVar::makeConst(4, 8)})}, 4);
    Block = 2;
    if (Mode == IndependentCall)
      Op(NdOp::CALL, {MedVar::makeConst(0x2000, 8)});
    auto Old = Op(NdOp::LOAD, {Slot(Mode == DifferentIndex ? -12 : -16)}, 4);
    auto Step =
        Op(NdOp::INT_ADD, {Old, Constant(Mode == OtherStep ? 2 : 1)}, 4);
    Op(NdOp::STORE, {Slot(-16), Step}, 0);
    refreshInferredMedParameters(F, A);
    ASSERT_EQ(F.TypedParams.size(), 1u);
    const auto &T = F.TypedParams.front().Type;
    ASSERT_TRUE(T);
    EXPECT_EQ(T->Kind == NdTypeKind::Ptr && T->Pointee &&
                  T->Pointee->Kind == NdTypeKind::Int && T->Pointee->Size == 1,
              Mode == Plain || Mode == Views || Mode == Unsigned ||
                  Mode == Reversed || Mode == IndependentCall);
    EXPECT_EQ(F.Params.front(), P);
    EXPECT_EQ(F.Blocks[2].Ops.back().Opcode, NdOp::STORE);
  }
}

TEST(MedParameterEntry, ACountedLoopCanReadBytesThroughAWordSpill) {
  enum Case {
    Plain,
    Bridge,
    Reversed,
    ChangedBase,
    OtherIndex,
    OtherSeed,
    StepTwo,
    Wide,
    BadPredicate,
    NoAdvance,
    Escaped,
    UnknownWrite,
    ReloadBase,
    SplitLatch,
    OtherEntry,
    Exceptional,
    Redefined,
    Volatile,
    Aliased,
    NoInfo,
    StackArg,
    Foreign,
    Copied,
    Alternate,
    Overlaid,
    Indirect,
    TestBase,
    DeadRead,
    DisplacedCall,
    WrongTarget,
    OnStack
  };
  for (auto Mode :
       {Plain,       Bridge,       Reversed,   ChangedBase,   OtherIndex,
        OtherSeed,   StepTwo,      Wide,       BadPredicate,  NoAdvance,
        Escaped,     UnknownWrite, ReloadBase, SplitLatch,    OtherEntry,
        Exceptional, Redefined,    Volatile,   Aliased,       NoInfo,
        StackArg,    Foreign,      Copied,     Alternate,     Overlaid,
        Indirect,    TestBase,     DeadRead,   DisplacedCall, WrongTarget,
        OnStack}) {
    SCOPED_TRACE(Mode);
    constexpr auto A = Arch::ARM;
    const auto &TRI = getTargetRegInfo(A);
    MedVar P;
    P.Kind = MedVar::Param;
    P.Size = 4;
    P.TheArch = A;
    P.Id = 0;
    P.RegOff = TRI.IntParamRegs.front();
    auto SP = P, V = P;
    SP.Kind = V.Kind = MedVar::Reg;
    SP.RegOff = TRI.StackPointer;
    SP.Id = 1;
    V.Id = 2;
    V.SSAVer = Mode == Redefined;
    MedFunc F;
    F.Params = {P};
    F.Blocks.resize(Mode == Bridge ? 6 : 5);
    for (unsigned J = 0; J < F.Blocks.size(); ++J)
      F.Blocks[J].Id = J;
    auto Edge = [&](int I, int J) {
      F.Blocks[I].Succs.push_back(J);
      F.Blocks[J].Preds.push_back(I);
    };
    Edge(0, 1);
    Edge(0, 4);
    Edge(1, 2);
    Edge(2, 4);
    if (Mode == Bridge) {
      Edge(2, 5);
      Edge(5, 3);
    } else
      Edge(2, 3);
    Edge(3, 2);
    if (Mode == SplitLatch)
      Edge(3, 4);
    if (Mode == OtherEntry)
      Edge(0, 3);
    if (Mode == Exceptional)
      F.Blocks[3].ExceptionalPreds.emplace_back();
    int I = 0, Next = 10;
    auto Op = [&](NdOp Code, std::initializer_list<MedVar> Args,
                  uint16_t Bytes = 4) {
      auto &O = F.Blocks[I].Ops.emplace_back();
      O.Opcode = Code;
      if (Bytes) {
        O.Output.Id = Next++;
        O.Output.Size = Bytes;
        O.Output.Kind = MedVar::Temp;
        O.Output.TheArch = A;
      }
      for (const auto &Arg : Args)
        O.addInput(Arg);
      return O.Output;
    };
    auto K = [](int N) { return MedVar::makeConst(N, 4); };
    auto Slot = [&](int Off) { return Op(NdOp::INT_ADD, {SP, K(Off)}); };
    auto Read = [&](int Off) { return Op(NdOp::LOAD, {Slot(Off)}); };
    auto Call = [&](MedVar Param) {
      auto &C = F.CallInfos.emplace_back();
      C.BlockId = I;
      C.OpIdx = F.Blocks[I].Ops.size();
      C.Args = {Param};
      C.TargetAddr = 0x3000;
      Op(NdOp::CALL, {K(C.TargetAddr)});
    };
    Op(NdOp::STORE, {Slot(-32), V}, 0);
    auto Argument = Mode == Escaped ? Slot(-32) : K(9);
    if (Mode == Copied)
      Argument = Op(NdOp::COPY, {Argument});
    if (Mode == Foreign)
      Argument = Op(NdOp::LOAD, {Slot(-8)});
    if (Mode == Alternate)
      Argument = Op(NdOp::INT_OR, {Slot(-32), K(1)});
    Call(Argument);
    if (Mode == StackArg)
      F.CallInfos.front().Args.resize(5);
    if (Mode == Indirect)
      F.CallInfos.front().IsIndirect = true;
    if (Mode == DisplacedCall)
      --F.CallInfos.front().OpIdx;
    if (Mode == WrongTarget)
      ++F.CallInfos.front().TargetAddr;
    if (Mode == OnStack)
      F.CallInfos.front().StackArgumentOffsets.push_back(0);
    if (Mode == NoInfo)
      F.CallInfos.clear();
    if (Mode == Overlaid)
      Op(NdOp::STORE, {Slot(-30), MedVar::makeConst(0, 1)}, 0);
    I = 1;
    if (Mode == ChangedBase)
      Op(NdOp::STORE, {Slot(-32), K(0)}, 0);
    if (Mode == UnknownWrite)
      Op(NdOp::STORE, {V, K(0)}, 0);
    const int Counter = Mode == Aliased ? -32 : -12;
    Op(NdOp::STORE, {Slot(Counter), K(Mode == OtherSeed)}, 0);
    I = 2;
    auto Index = Read(Mode == BadPredicate ? -16 : Counter);
    auto Less =
        Op(NdOp::INT_LESS, {Index, Mode == TestBase ? Read(-32) : K(128)}, 1);
    Op(NdOp::COND_BR, {K(0x2000), Less}, 0);
    I = 3;
    auto Base = Read(-32), Offset = Read(Mode == OtherIndex ? -16 : Counter);
    if (Mode == Reversed)
      std::swap(Base, Offset);
    auto Addr = Op(NdOp::INT_ADD, {Base, Offset});
    auto Byte = Op(NdOp::LOAD, {Addr}, Mode == Wide ? 2 : 1);
    F.Blocks[I].Ops.back().SourceObserved = Mode == Volatile;
    F.Blocks[I].Ops.back().Dead = Mode == DeadRead;
    Call(Op(NdOp::INT_ZEXT, {Byte}));
    if (Mode == ReloadBase)
      Read(-32);
    auto NextIndex =
        Op(NdOp::INT_ADD, {Read(Counter), K(Mode == StepTwo ? 2 : 1)});
    if (Mode != NoAdvance)
      Op(NdOp::STORE, {Slot(Counter), NextIndex}, 0);
    refreshInferredMedParameters(F, A);
    ASSERT_EQ(F.TypedParams.size(), 1u);
    const auto &T = F.TypedParams.front().Type;
    ASSERT_TRUE(T);
    EXPECT_EQ(T->Kind == NdTypeKind::Ptr && T->Pointee &&
                  T->Pointee->Kind == NdTypeKind::Int && T->Pointee->Size == 1,
              Mode == Plain || Mode == Copied || Mode == Bridge ||
                  Mode == Reversed);
    EXPECT_EQ(F.Params.front(), P);
  }
}

TEST(MedParameterEntry, AWordReadBackThroughAnIntegerUpdateHasOneElementType) {
  for (auto A : {Arch::X86, Arch::X64})
    for (uint16_t Width : {1, 2, 4, 8})
      for (unsigned Mode = 0; Mode < 8; ++Mode) {
        SCOPED_TRACE(::testing::Message()
                     << unsigned(A) << " " << Width << " " << Mode);
        const auto &TRI = getTargetRegInfo(A);
        MedVar P;
        P.Kind = MedVar::Param;
        P.RegOff = A == Arch::X86 ? kNoParamReg : TRI.IntParamRegs.front();
        P.TheArch = A;
        P.Id = 0;
        P.Size = TRI.PointerSize;
        MedFunc F;
        F.Params = {P};
        F.Blocks.resize(1);
        auto &Ops = F.Blocks.front().Ops;
        auto Base = P;
        if (A == Arch::X64) {
          Base.Kind = MedVar::Reg;
          Base.Id = 1;
        } else {
          MedOp Extend;
          Extend.Opcode = NdOp::INT_ZEXT;
          Extend.Output.Kind = MedVar::Temp;
          Extend.Output.Id = 2;
          Extend.Output.Size = 8;
          Extend.addInput(P);
          Ops.push_back(Extend);
          Base = Extend.Output;
        }
        MedOp Load, Update, Store;
        Load.Opcode = NdOp::LOAD;
        Load.Output.Kind = MedVar::Temp;
        Load.Output.Id = 3;
        Load.Output.Size = Width;
        Load.SourceObserved = Mode == 6;
        Load.addInput(Base);
        Ops.push_back(Load);
        Update.Opcode = Mode == 7 ? NdOp::INT_ADD : NdOp::INT_XOR;
        Update.Output = Load.Output;
        Update.Output.Id = 4;
        Update.addInput(Load.Output);
        Update.addInput(MedVar::makeConst(42, Width));
        Ops.push_back(Update);
        Store.Opcode = NdOp::STORE;
        Store.addInput(Base);
        Store.addInput(Mode == 1 ? MedVar::makeConst(42, Width)
                                 : Update.Output);
        if (Mode != 2)
          Ops.push_back(Store);
        if (Mode == 3 || Mode == 4) {
          Load.Output.Id = 5;
          Load.Output.Size = Mode == 3 ? Width == 1 ? 2 : 1 : Width;
          if (Mode == 4) {
            MedOp Offset;
            Offset.Opcode = NdOp::INT_ADD;
            Offset.Output = Base;
            Offset.Output.Kind = MedVar::Temp;
            Offset.Output.Id = 6;
            Offset.addInput(Base);
            Offset.addInput(MedVar::makeConst(4, Base.Size));
            Ops.push_back(Offset);
            Load.Inputs[0] = Offset.Output;
          }
          Ops.push_back(Load);
        }
        if (Mode == 5)
          F.SkippedSSA = true;
        refreshInferredMedParameters(F, A);
        ASSERT_EQ(F.TypedParams.size(), 1u);
        const auto &T = F.TypedParams.front().Type;
        ASSERT_TRUE(T);
        EXPECT_EQ(T->Kind == NdTypeKind::Ptr && T->Pointee &&
                      T->Pointee->Kind == NdTypeKind::Int &&
                      T->Pointee->Size == Width,
                  Mode == 0);
      }
}

TEST(MedParameterEntry, AConstantFallthroughStillProvesALocalLeaf) {
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(3);
  for (unsigned I = 0; I != 3; ++I) {
    auto &B = F.Blocks[I];
    B.Id = I;
    B.StartAddr = F.Entry + I * 8;
    B.EndAddr = B.StartAddr + 8;
  }
  auto &Entry = F.Blocks[0];
  auto &Edge = F.Blocks[1];
  auto &Join = F.Blocks[2];
  Entry.Succs = {1, 2};
  MedOp Branch;
  Branch.Opcode = NdOp::COND_BR;
  Branch.addInput(MedVar::makeConst(Join.StartAddr, 8));
  Branch.addInput(MedVar::makeConst(1, 1));
  Entry.Ops.push_back(Branch);
  Edge.Preds = {0};
  Edge.Succs = {2};
  Join.Preds = {0, 1};
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Join.Ops.push_back(Return);
  auto Local = [&] {
    return findFrameLocalLeafCallees({F}, Arch::X64).count(F.Entry) == 1;
  };
  EXPECT_FALSE(Local());
  PhiNode Phi;
  Phi.Output.Id = 5;
  Phi.Output.Size = 4;
  Phi.Args = {{0, MedVar::makeConst(1, 4)}, {1, MedVar::makeConst(0, 4)}};
  Join.Phis.push_back(Phi);
  EXPECT_TRUE(Local());
  --Edge.EndAddr;
  EXPECT_FALSE(Local());
  ++Edge.EndAddr;
  Edge.Succs = {0};
  EXPECT_FALSE(Local());
}

TEST(MedParameterEntry, OnlyAnIntactSpillCarriesAPointerRole) {
  enum Case {
    Exact,
    DisjointStore,
    DifferentSlot,
    NarrowRead,
    PartialOverwrite,
    UnknownWrite,
    AcrossCall,
    AcrossLocalLeaf,
    BelowCallSP,
    SegmentedRead,
    ThreadGuard,
    DisjointByte,
    Split,
    SplitOverwrite,
    SplitCall,
    SplitJoin,
    SplitExceptional,
    CrossesBeginning,
    GuardOverwritesSpill,
    WrongSegment,
    OrderedGuard,
    TableIndex
  };
  for (Arch Target : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (bool Forward : {false, true})
      for (auto Mode : {Exact,
                        DisjointStore,
                        DifferentSlot,
                        NarrowRead,
                        PartialOverwrite,
                        UnknownWrite,
                        AcrossCall,
                        AcrossLocalLeaf,
                        BelowCallSP,
                        SegmentedRead,
                        ThreadGuard,
                        DisjointByte,
                        Split,
                        SplitOverwrite,
                        SplitCall,
                        SplitJoin,
                        SplitExceptional,
                        CrossesBeginning,
                        GuardOverwritesSpill,
                        WrongSegment,
                        OrderedGuard,
                        TableIndex}) {
        if ((Forward && Mode == TableIndex) ||
            (Target != Arch::X64 &&
             (Mode == SegmentedRead || Mode == ThreadGuard ||
              Mode == GuardOverwritesSpill || Mode == WrongSegment ||
              Mode == OrderedGuard)))
          continue;
        SCOPED_TRACE(unsigned(Target));
        SCOPED_TRACE(Forward);
        SCOPED_TRACE(Mode);
        const auto &TRI = getTargetRegInfo(Target);
        const auto Word = TRI.PointerSize;
        MedVar Arg;
        Arg.Kind = MedVar::Reg;
        Arg.TheArch = Target;
        Arg.Id = 1;
        Arg.Size = Word;
        Arg.RegOff = TRI.IntParamRegs[0];
        MedVar SP = Arg;
        SP.Id = 2;
        SP.RegOff = TRI.StackPointer;
        MedFunc Caller;
        Caller.Entry = 0x1000;
        Caller.Params = {Arg};
        Caller.Params[0].Kind = MedVar::Param;
        Caller.Blocks.resize(1);
        auto &Block = Caller.Blocks.front();
        Block.Id = 0;
        auto Emit = [&](NdOp Opcode, std::initializer_list<MedVar> Inputs,
                        unsigned Bytes = 0) {
          MedOp Op;
          Op.Opcode = Opcode;
          for (auto Value : Inputs)
            Op.addInput(Value);
          Op.Output.TheArch = Target;
          Op.Output.Id = 10 + Block.Ops.size();
          Op.Output.Size = Bytes;
          Block.Ops.push_back(Op);
          return Op.Output;
        };
        auto At = [&](unsigned Offset) {
          return Emit(NdOp::INT_SUB, {SP, MedVar::makeConst(Offset, Word)},
                      Word);
        };
        const bool CallBeforeRead = Mode == AcrossCall ||
                                    Mode == AcrossLocalLeaf ||
                                    Mode == BelowCallSP;
        if (CallBeforeRead) {
          At(Mode == BelowCallSP ? Word : 2 * Word);
          auto &Adjusted = Block.Ops.back().Output;
          Adjusted = SP;
          ++Adjusted.SSAVer;
        }
        Emit(NdOp::STORE, {At(2 * Word), Arg});
        if (Mode == ThreadGuard || Mode == GuardOverwritesSpill ||
            Mode == WrongSegment || Mode == OrderedGuard) {
          auto Guard = Emit(NdOp::LOAD, {MedVar::makeConst(0x28, Word)}, Word);
          auto &Load = Block.Ops.back();
          Load.MemoryAddressSpace = Mode == WrongSegment
                                        ? NdMemoryAddressSpace::X86GS
                                        : NdMemoryAddressSpace::X86FS;
          if (Mode == OrderedGuard)
            Load.MemoryOrdering = NdMemoryOrdering::Acquire;
          Emit(NdOp::STORE,
               {At(Mode == GuardOverwritesSpill ? 2 * Word : Word), Guard});
        }
        const size_t Boundary = Block.Ops.size();
        const bool AcrossEdge = Mode == Split || Mode == SplitOverwrite ||
                                Mode == SplitCall || Mode == SplitJoin ||
                                Mode == SplitExceptional;
        if (Mode == DisjointByte || AcrossEdge)
          Emit(NdOp::STORE, {At(2 * Word + 1), MedVar::makeConst(7, 1)});
        if (Mode == CrossesBeginning)
          Emit(NdOp::STORE, {At(2 * Word + 1), MedVar::makeConst(0, 2)});
        if (Mode == SplitOverwrite)
          Emit(NdOp::STORE, {At(Word + 1), MedVar::makeConst(0, 1)});
        if (Mode == SplitCall)
          Emit(NdOp::CALL, {MedVar::makeConst(0x3000, Word)});
        if (Mode == DisjointStore)
          Emit(NdOp::STORE, {At(Word), MedVar::makeConst(0, Word)});
        if (Mode == PartialOverwrite)
          Emit(NdOp::STORE, {At(2 * Word - 1), MedVar::makeConst(0, 1)});
        if (Mode == UnknownWrite) {
          auto Unknown = Arg;
          Unknown.Id = 3;
          Unknown.RegOff = TRI.IntParamRegs[1];
          Emit(NdOp::STORE, {Unknown, MedVar::makeConst(0, Word)});
        }
        if (CallBeforeRead)
          Emit(NdOp::CALL,
               {MedVar::makeConst(Mode == AcrossCall ? 0x3000 : 0x4000, Word)});
        auto Value =
            Emit(NdOp::LOAD, {At(Mode == DifferentSlot ? Word : 2 * Word)},
                 Mode == NarrowRead ? Word / 2 : Word);
        if (Mode == SegmentedRead)
          Block.Ops.back().MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
        MedFunc Callee;
        Callee.Entry = 0x2000;
        Callee.Params = Caller.Params;
        Callee.Blocks.resize(1);
        MedOp Read;
        Read.Opcode = NdOp::LOAD;
        Read.addInput(Arg);
        Callee.Blocks.front().Ops.push_back(Read);
        if (Forward) {
          MedCallInfo Call;
          Call.TargetAddr = Callee.Entry;
          Call.Args = {Value};
          Caller.CallInfos.push_back(Call);
        } else {
          auto Offset = MedVar::makeConst(16, Word);
          if (Mode == TableIndex)
            Offset.Provenance = ConstantAddressProvenance::DataAddress;
          Emit(NdOp::LOAD, {Emit(NdOp::INT_ADD, {Value, Offset}, Word)}, 4);
        }
        if (AcrossEdge) {
          MedBlock Next;
          Next.Id = 1;
          Next.Preds = {Block.Id};
          Block.Succs = {Next.Id, 2};
          if (Mode == SplitJoin)
            Next.Preds.push_back(2);
          if (Mode == SplitExceptional)
            Next.Role = MedBlockRole::HandlerResume;
          Next.Ops.assign(Block.Ops.begin() + Boundary, Block.Ops.end());
          Block.Ops.resize(Boundary);
          if (Forward)
            Caller.CallInfos.front().BlockId = Next.Id;
          Caller.Blocks.push_back(std::move(Next));
          auto &Other = Caller.Blocks.emplace_back();
          Other.Id = 2;
          Other.Preds = {0};
          if (Mode == SplitJoin)
            Other.Succs = {1};
        }
        std::vector<MedFunc> Functions{Caller, Callee};
        propagateForwardedPointerParams(Functions, Target, {0x4000});
        ASSERT_EQ(Functions[0].TypedParams.size(), 1u);
        const bool Pointer = Mode == Exact || Mode == DisjointStore ||
                             Mode == ThreadGuard || Mode == DisjointByte ||
                             Mode == Split ||
                             (Target == Arch::X64 && Mode == AcrossLocalLeaf);
        EXPECT_EQ(Functions[0].TypedParams[0].Type->Kind,
                  Pointer ? NdTypeKind::Ptr : NdTypeKind::Int);
      }
}

TEST(MedParameterEntry,
     ANullTestNeitherProvesNorConflictsWithAForwardedObject) {
  for (const auto A : {Arch::X64, Arch::AArch64}) {
    const auto Word = getTargetRegInfo(A).PointerSize;
    MedVar P;
    P.Kind = MedVar::Param;
    P.Id = -1;
    P.TheArch = A;
    P.Size = Word;
    P.RegOff = getTargetRegInfo(A).IntParamRegs.front();
    const auto Pointer = NdType::makePtr(NdType::makeInt(1, false));
    enum Use {
      Null,
      NotNull,
      Tested,
      Compared,
      NonNullLiteral,
      Truncated,
      Masked,
      NoCall,
      ResultUsed,
      OtherSlot
    };
    auto infer = [&](Use Kind) {
      MedFunc F;
      F.Params.push_back(P);
      auto &Block = F.Blocks.emplace_back();
      Block.Id = 0;
      auto Value = P;
      if (Kind == Tested || Kind == Compared || Kind == Masked ||
          Kind == ResultUsed || Kind == OtherSlot) {
        auto &Identity = Block.Ops.emplace_back();
        Identity.Opcode = Kind == Compared ? NdOp::INT_SUB : NdOp::INT_AND;
        Identity.addInput(P);
        auto Other = P;
        if (Kind == OtherSlot) {
          Other.RegOff = getTargetRegInfo(A).IntParamRegs[1];
          F.Params.push_back(Other);
        }
        if (Kind == Compared || Kind == Masked)
          Other = MedVar::makeConst(Kind == Masked ? 7 : 0, Word);
        Identity.addInput(Other);
        Value.Kind = MedVar::Temp;
        Value.Id = 1;
        Identity.Output = Value;
      }
      if (Kind == Truncated)
        Value.Size = Word / 2;
      auto &Test = Block.Ops.emplace_back();
      Test.Opcode = Kind == NotNull ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL;
      Test.Output.Kind = MedVar::Temp;
      Test.Output.Id = 2;
      Test.Output.Size = 1;
      auto Literal =
          MedVar::makeConst(Kind == NonNullLiteral ? 1 : 0, Value.Size);
      Test.addInput(Kind == NotNull ? Literal : Value);
      Test.addInput(Kind == NotNull ? Value : Literal);
      if (Kind == ResultUsed) {
        auto &Store = Block.Ops.emplace_back();
        Store.Opcode = NdOp::STORE;
        Store.addInput(MedVar::makeConst(0x5000, Word));
        Store.addInput(Value);
      }
      if (Kind != NoCall) {
        auto &Call = Block.Ops.emplace_back();
        Call.Opcode = NdOp::CALL;
        Call.addInput(MedVar::makeConst(0x4000, Word));
        Call.addInput(P);
      }
      return inferMedSourcePointerParameterTypes(F, A, {{0x4000, {Pointer}}})
          .front();
    };
    for (auto Role : {Null, NotNull, Tested, Compared}) {
      SCOPED_TRACE(Role);
      auto Type = infer(Role);
      EXPECT_TRUE(Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
                  Type->Pointee->Size == 1);
    }
    for (auto Role :
         {NonNullLiteral, Truncated, Masked, NoCall, ResultUsed, OtherSlot}) {
      SCOPED_TRACE(Role);
      EXPECT_FALSE(infer(Role));
    }
  }
}

TEST(MedParameterEntry, ByteReadAgreesOnlyWithADeclaredBytePointer) {
  enum Use {
    Plain,
    Copy,
    Wide,
    Narrow,
    OtherType,
    Observed,
    Atomic,
    Segmented,
    Missing,
    Conflict,
    Scalar
  };
  for (auto A : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(unsigned(A));
    const auto &TRI = getTargetRegInfo(A);
    const auto Word = TRI.PointerSize;
    for (auto Mode : {Plain, Copy, Wide, Narrow, OtherType, Observed, Atomic,
                      Segmented, Missing, Conflict, Scalar}) {
      SCOPED_TRACE(Mode);
      MedFunc F;
      auto &Ops = F.Blocks.emplace_back().Ops;
      auto &P = F.Params.emplace_back();
      P.Kind = MedVar::Param;
      P.TheArch = A;
      P.Size = Word;
      P.RegOff = kNoParamReg;
      auto At = P;
      if (Mode == Copy) {
        auto &Move = Ops.emplace_back();
        Move.Opcode = NdOp::COPY;
        Move.addInput(P);
        At.Kind = MedVar::Temp;
        At.Id = 1;
        Move.Output = At;
      }
      if (Mode == Narrow)
        At.Size = Word / 2;
      auto &Read = Ops.emplace_back();
      Read.Opcode = NdOp::LOAD;
      Read.addInput(At);
      Read.Output.Kind = MedVar::Temp;
      Read.Output.Id = 2;
      Read.Output.Size = Mode == Wide ? 2 : 1;
      Read.SourceObserved = Mode == Observed;
      if (Mode == Atomic)
        Read.MemoryOrdering = NdMemoryOrdering::Acquire;
      if (Mode == Segmented)
        Read.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      auto pass = [&](va_t Target) {
        auto &Call = Ops.emplace_back();
        Call.Opcode = NdOp::CALL;
        Call.addInput(MedVar::makeConst(Target, Word));
        Call.addInput(P);
      };
      if (Mode != Missing)
        pass(Mode == OtherType ? 0x4100 : 0x4000);
      if (Mode == Conflict || Mode == Scalar)
        pass(Mode == Conflict ? 0x4100 : 0x4200);
      const auto Byte = NdType::makePtr(NdType::makeInt(1));
      const auto Other = NdType::makePtr(NdType::makeInt(4));
      Byte->Size = Other->Size = Word;
      auto Type = inferMedSourcePointerParameterTypes(
                      F, A,
                      {{0x4000, {Byte}},
                       {0x4100, {Other}},
                       {0x4200, {NdType::makeInt(Word)}}})
                      .front();
      if (Mode != Plain && Mode != Copy) {
        EXPECT_FALSE(Type);
        continue;
      }
      ASSERT_TRUE(Type && Type->Kind == NdTypeKind::Ptr && Type->Pointee);
      EXPECT_EQ(Type->Size, Word);
      if (Word == 8)
        EXPECT_EQ(Type->Pointee->Size, 1u);
      else
        EXPECT_EQ(Type->Pointee->Kind, NdTypeKind::Void);
    }
  }
}

TEST(MedParameterEntry, UnmaterializedForwardersKeepDistinctSlots) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (unsigned Mutation = 0; Mutation != 13; ++Mutation) {
      SCOPED_TRACE(unsigned(Architecture));
      SCOPED_TRACE(Mutation);
      const auto &Registers = getTargetRegInfo(Architecture);
      const auto Bytes = Registers.PointerSize;
      MedFunc Function;
      Function.Blocks.resize(1);
      Function.Blocks[0].Id = 0;
      std::vector<MedVar> Inputs;
      std::vector<TypeRef> Types;
      for (unsigned I = 0; I != 2; ++I) {
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.Id = -1;
        Parameter.Size = Bytes;
        Parameter.TheArch = Architecture;
        Parameter.RegOff = Registers.IntParamRegs[I];
        Function.Params.push_back(Parameter);
        auto Input = Parameter;
        Input.Kind = MedVar::Reg;
        Input.Id = 100 + I;
        if (Mutation >= 1 && Mutation <= 3) {
          Input.Kind = MedVar::Param;
          Input.Id = Mutation == 1 ? -1 : I;
          if (Mutation == 3 && I == 0)
            Input.Id = 1;
        }
        if (Mutation >= 10)
          Input.Id = -1;
        Inputs.push_back(Input);
        auto Type = NdType::makePtr(
            NdType::makeNamedRecord(I ? "SecondObject" : "FirstObject", 0));
        Type->Size = Bytes;
        Types.push_back(Type);
      }
      if (Mutation == 4 || Mutation == 11) {
        MedCallClobber Clobber;
        Clobber.Value = Inputs[0];
        Function.CallClobbers.push_back(Clobber);
      } else if (Mutation == 5 || Mutation == 6 || Mutation == 12) {
        MedOp Use;
        Use.Opcode = Mutation == 6 ? NdOp::INT_ADD : NdOp::COPY;
        Use.Output = Inputs[0];
        if (Mutation == 6) {
          Use.Output.Kind = MedVar::Temp;
          Use.addInput(Inputs[0]);
        }
        Use.addInput(MedVar::makeConst(7, Bytes));
        Function.Blocks[0].Ops.push_back(Use);
      } else if (Mutation == 7) {
        Function.Params[0].RegOff = kNoParamReg;
      } else if (Mutation == 8) {
        Function.Params[1].RegOff = Function.Params[0].RegOff;
      } else if (Mutation == 9) {
        Inputs[0].Kind = MedVar::Param;
        Inputs[0].Id = 3;
      }
      MedCallInfo Call;
      Call.BlockId = 0;
      Call.OpIdx = Function.Blocks[0].Ops.size();
      Call.TargetAddr = 0x4000;
      Call.Args = Inputs;
      Function.CallInfos.push_back(Call);
      MedOp Op;
      Op.Opcode = NdOp::CALL;
      Op.addInput(MedVar::makeConst(Call.TargetAddr, Bytes));
      Function.Blocks[0].Ops.push_back(Op);
      const auto Pointers = inferMedSourcePointerParameterTypes(
          Function, Architecture, {{Call.TargetAddr, Types}});
      ASSERT_EQ(Pointers.size(), 2u);
      EXPECT_EQ(bool(Pointers[0]), Mutation <= 2 || Mutation == 10);
      EXPECT_EQ(bool(Pointers[1]), Mutation <= 2 || Mutation == 4 ||
                                       Mutation == 5 || Mutation == 6 ||
                                       Mutation == 7 || Mutation >= 10);
      for (size_t I = 0; I < Pointers.size(); ++I)
        if (Pointers[I]) {
          EXPECT_EQ(Pointers[I]->Size, Bytes);
          // The source declaration model retains nominal pointees on the
          // 64-bit source ABIs; 32-bit inputs still prove their pointer role.
          EXPECT_EQ(Pointers[I]->Pointee->SourceName,
                    Bytes == 8 ? Types[I]->Pointee->SourceName : "");
        }
    }
}

TEST(MedParameterEntry, ACheckedTableIndexIsNotTheBaseOfTheByteRead) {
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  MedVar Index;
  Index.Kind = MedVar::Reg;
  Index.RegOff = TRI.IntParamRegs[0];
  Index.Id = 1;
  Index.Size = TRI.PointerSize;
  Index.TheArch = Arch::ARM;
  MedFunc F;
  F.Entry = 0x1000;
  F.Params = {Index};
  F.Params.front().Kind = MedVar::Param;
  auto &B = F.Blocks.emplace_back();
  B.Id = 0;
  MedOp Add;
  Add.Addr = 0x1010;
  Add.Opcode = NdOp::INT_ADD;
  Add.Output.Kind = MedVar::Temp;
  Add.Output.Size = Index.Size;
  Add.Output.Id = 2;
  Add.addInput(MedVar::makeConst(0x1018, Index.Size));
  Add.addInput(Index);
  MedOp Load;
  Load.Addr = Add.Addr;
  Load.Opcode = NdOp::LOAD;
  Load.OriginSeq = 3;
  Load.Output.Kind = MedVar::Temp;
  Load.Output.Id = 3;
  Load.Output.Size = 1;
  Load.addInput(Add.Output);
  MedOp Branch;
  Branch.Addr = 0x1014;
  Branch.Opcode = NdOp::INDIR_BR;
  Branch.addInput(Load.Output);
  B.Ops = {Add, Load, Branch};
  auto &Table = F.JumpTables.emplace_back();
  Table.InsnAddr = Branch.Addr;
  Table.HasBaseAddr = true;
  Table.BaseAddr = 0x1018;
  Table.IndexDomainAuthenticated = true;
  Table.Targets = {0x101c, 0x1028, 0x1028};
  Table.TableLoadAddr = Load.Addr;
  Table.EntrySize = Table.EntryStride = Load.Output.Size;
  Table.AuthenticatedTableLoads.push_back(
      {Load.Addr, Load.OriginSeq, Load.Output.Size});
  F.SwitchSelectorPlans[{Branch.Addr, B.Id}].Selector = Index;

  auto Check = [&](auto Change, NdTypeKind Expected = NdTypeKind::Ptr) {
    auto Copy = F;
    Change(Copy);
    refreshInferredMedParameters(Copy, Arch::ARM);
    ASSERT_EQ(Copy.TypedParams.size(), 1u);
    EXPECT_EQ(Copy.TypedParams.front().Type->Kind, Expected);
    EXPECT_EQ(detectPtrParamRegs(Copy).count(Index.RegOff),
              Expected == NdTypeKind::Ptr ? 1u : 0u);
    // The HighIR converter can see either entry registers or already
    // materialized parameters. Keep the same operand identity in both.
    for (auto &Op : Copy.Blocks.front().Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I] == Index)
          Op.Inputs[I].Kind = MedVar::Param;
    for (auto &[Key, Plan] : Copy.SwitchSelectorPlans)
      Plan.Selector.Kind = MedVar::Param;
    EXPECT_EQ(detectPtrParamIds(Copy).count(Index.Id),
              Expected == NdTypeKind::Ptr ? 1u : 0u);
  };
  Check([](MedFunc &) {}, NdTypeKind::Int);
  Check([](MedFunc &C) {
    C.JumpTables.front().IndexDomainAuthenticated = false;
  });
  Check([](MedFunc &C) { C.JumpTables.front().MutatedUnsafe = true; });
  Check([](MedFunc &C) { C.JumpTables.front().AnalysisOnly = true; });
  Check([](MedFunc &C) { C.SwitchSelectorPlans.clear(); });
  Check([](MedFunc &C) {
    ++C.SwitchSelectorPlans.begin()->second.Selector.SSAVer;
  });
  Check([](MedFunc &C) { ++C.Blocks.front().Ops[1].OriginSeq; });
  Check([&](MedFunc &C) {
    auto &Ops = C.Blocks.front().Ops;
    Ops.insert(Ops.begin(), Load);
  });
  // A separate dereference of the same incoming register still has a
  // pointer operand, even if the dispatch uses it as an integer too.
  Check([&](MedFunc &C) {
    auto Other = Load;
    Other.Addr = 0x1000;
    Other.Output.Id = 4;
    Other.Inputs[0] = Index;
    auto &Ops = C.Blocks.front().Ops;
    Ops.insert(Ops.begin(), Other);
  });
}
