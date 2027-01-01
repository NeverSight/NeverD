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
    TableIndex
  };
  for (Arch Target : {Arch::X64, Arch::ARM, Arch::AArch64})
    for (bool Forward : {false, true})
      for (auto Mode :
           {Exact, DisjointStore, DifferentSlot, NarrowRead, PartialOverwrite,
            UnknownWrite, AcrossCall, AcrossLocalLeaf, BelowCallSP,
            SegmentedRead, TableIndex}) {
        if ((Forward && Mode == TableIndex) ||
            (Target != Arch::X64 && Mode == SegmentedRead))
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
        std::vector<MedFunc> Functions{Caller, Callee};
        propagateForwardedPointerParams(Functions, Target, {0x4000});
        ASSERT_EQ(Functions[0].TypedParams.size(), 1u);
        const bool Pointer = Mode == Exact || Mode == DisjointStore ||
                             (Target == Arch::X64 && Mode == AcrossLocalLeaf);
        EXPECT_EQ(Functions[0].TypedParams[0].Type->Kind,
                  Pointer ? NdTypeKind::Ptr : NdTypeKind::Int);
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
