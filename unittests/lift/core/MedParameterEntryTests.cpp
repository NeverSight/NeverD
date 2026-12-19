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

TEST(MedParameterEntry, OnlyWholePrivateSpillsCarrySourcePointerEvidence) {
  enum class Case {
    Exact,
    Overwrite,
    Partial,
    Escape,
    AfterCall,
    UnknownWrite,
    NarrowLoad,
    ScalarUse,
    Released,
    Clobbered,
    NoFrame,
    ExtraCall,
    CallDefinesStack,
    Ordered,
    Local
  };
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Word = TRI.PointerSize;
  const auto Pointer = NdType::makePtr(NdType::makeNamedRecord("Payload", 0));
  Pointer->Size = Word;
  for (auto Shape :
       {Case::Exact, Case::Overwrite, Case::Partial, Case::Escape,
        Case::AfterCall, Case::UnknownWrite, Case::NarrowLoad, Case::ScalarUse,
        Case::Released, Case::Clobbered, Case::NoFrame, Case::ExtraCall,
        Case::CallDefinesStack, Case::Ordered, Case::Local}) {
    SCOPED_TRACE(unsigned(Shape));
    MedFunc Function;
    Function.FrameSize = Shape == Case::NoFrame ? 0 : Word;
    Function.Blocks.resize(1);
    auto &Block = Function.Blocks.front();
    Block.Id = 0;
    const auto Reg = [&](int Id, int Version, uint64_t Offset) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.Id = Id;
      V.SSAVer = Version;
      V.Size = Word;
      V.RegOff = Offset;
      V.TheArch = Arch::X64;
      return V;
    };
    const auto Arg = Reg(1, 0, TRI.IntParamRegs[0]);
    auto &Param = Function.Params.emplace_back(Arg);
    Param.Kind = MedVar::Param;
    Param.Id = 0;
    if (Shape == Case::Clobbered)
      Function.CallClobbers.emplace_back().Value = Arg;
    const auto SP = Reg(2, 0, TRI.StackPointer);
    const auto Slot = Reg(2, 1, TRI.StackPointer);
    const auto Released = Reg(2, 2, TRI.StackPointer);
    auto Load = Reg(3, 1, Arg.RegOff);
    if (Shape == Case::NarrowLoad)
      Load.Size = Word / 2;
    const auto Append = [&](NdOp Code, MedVar Output,
                            std::initializer_list<MedVar> Inputs) {
      auto &Op = Block.Ops.emplace_back();
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    const auto Amount = MedVar::makeConst(Word, Word);
    Append(NdOp::INT_SUB, Slot, {SP, Amount});
    if (Shape == Case::Local)
      Append(NdOp::COPY, Arg, {Slot});
    Append(NdOp::STORE, {}, {Slot, Arg});
    if (Shape == Case::Ordered)
      Block.Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
    if (Shape == Case::Overwrite || Shape == Case::Partial)
      Append(NdOp::STORE, {},
             {Slot, MedVar::makeConst(1, Shape == Case::Partial ? 1 : Word)});
    if (Shape == Case::UnknownWrite)
      Append(NdOp::STORE, {}, {Reg(4, 0, TRI.IntParamRegs[1]), Amount});
    if (Shape == Case::Released)
      Append(NdOp::INT_ADD, Released, {Slot, Amount});
    if (Shape == Case::ExtraCall)
      Append(NdOp::CALL, {}, {MedVar::makeConst(0x5000, Word), Slot});
    Append(NdOp::LOAD, Load, {Slot});
    const auto Target = MedVar::makeConst(0x4000, Word);
    if (Shape == Case::Escape)
      Append(NdOp::CALL, {}, {Target, Load, Slot});
    else
      Append(NdOp::CALL, {}, {Target, Load});
    if (Shape == Case::CallDefinesStack)
      Block.Ops.back().Output = Reg(2, 3, TRI.StackPointer);
    if (Shape == Case::AfterCall)
      Append(NdOp::LOAD, Reg(5, 1, Arg.RegOff), {Slot});
    if (Shape != Case::Released)
      Append(NdOp::INT_ADD, Released, {Slot, Amount});
    Append(NdOp::RETURN, {}, {Shape == Case::ScalarUse ? Load : Amount});
    std::vector<TypeRef> Types = {Pointer};
    if (Shape == Case::Escape)
      Types.push_back(Pointer);
    const auto Result = inferMedSourcePointerParameterTypes(
        Function, Arch::X64, {{Target.ConstVal, Types}});
    ASSERT_EQ(Result.size(), 1u);
    EXPECT_EQ(bool(Result.front()), Shape == Case::Exact);
    if (Result.front())
      EXPECT_EQ(Result.front()->Pointee->SourceName, "Payload");
  }
}

// The second argument points to a record on either side of the saved
// pointer. The wrapper tests the call result before reading a field.
TEST(MedParameterEntry, RecordOutputsMustStaySeparateFromSavedArguments) {
  enum class Case {
    Before,
    After,
    Overlap,
    PartialOverlap,
    Incomplete,
    Outside,
    OtherUse,
    ReadSpill,
    WriteSpill,
    UnknownWrite,
    ExtraCall,
    Ordered,
    Unbalanced,
    Backedge,
    Exceptional,
    WrongEntry,
    ExtraSuccessor,
    MissingPredecessor,
    Fallthrough,
    MissingEdge,
    DanglingEdge,
    IncompleteJoin,
    ExceptionalJoin
  };
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Word = TRI.PointerSize;
  const auto Target = MedVar::makeConst(0x4000, Word);
  const auto Path = NdType::makePtr(NdType::makeInt(1));
  const auto Reg = [&](int Id, int Version, uint64_t Offset) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.Id = Id;
    V.SSAVer = Version;
    V.Size = Word;
    V.RegOff = Offset;
    V.TheArch = Arch::X64;
    return V;
  };
  const auto Arg = Reg(1, 0, TRI.IntParamRegs[0]);
  const auto SP = Reg(2, 0, TRI.StackPointer);
  const auto Base = Reg(2, 1, TRI.StackPointer);
  const auto Other = Reg(3, 1, TRI.IntParamRegs[1]);
  const auto Loaded = Reg(1, 1, Arg.RegOff);
  const auto Status = Reg(4, 1, TRI.IntParamRegs[2]);
  const auto Value = Reg(4, 2, Status.RegOff);
  for (auto Shape :
       {Case::Before,         Case::After,          Case::Overlap,
        Case::PartialOverlap, Case::Incomplete,     Case::Outside,
        Case::OtherUse,       Case::ReadSpill,      Case::WriteSpill,
        Case::UnknownWrite,   Case::ExtraCall,      Case::Ordered,
        Case::Unbalanced,     Case::Backedge,       Case::Exceptional,
        Case::WrongEntry,     Case::ExtraSuccessor, Case::MissingPredecessor,
        Case::Fallthrough,    Case::MissingEdge,    Case::DanglingEdge,
        Case::IncompleteJoin, Case::ExceptionalJoin}) {
    SCOPED_TRACE(unsigned(Shape));
    MedFunc Function;
    Function.FrameSize = 4 * Word;
    Function.Blocks.resize(3);
    auto &Entry = Function.Blocks[0];
    Entry.Id = 0;
    Entry.Succs = {1, 2};
    if (Shape == Case::ExtraSuccessor)
      Entry.Succs.push_back(3);
    Entry.StartAddr = Shape == Case::WrongEntry ? 1 : 0;
    if (Shape == Case::Backedge)
      Entry.Preds.push_back(2);
    if (Shape == Case::Exceptional)
      Entry.ExceptionalSuccs.emplace_back();
    auto &Param = Function.Params.emplace_back(Arg);
    Param.Kind = MedVar::Param;
    Param.Id = 0;
    const auto Append = [](MedBlock &Block, NdOp Code, MedVar Output,
                           std::initializer_list<MedVar> Inputs) {
      auto &Op = Block.Ops.emplace_back();
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
    };
    auto Amount = MedVar::makeConst(Function.FrameSize, Word);
    Append(Entry, NdOp::INT_SUB, Base, {SP, Amount});
    const auto Offset = Shape == Case::After ? Word : Word * 3;
    Append(Entry, NdOp::INT_ADD, Other,
           {Base, MedVar::makeConst(Offset, Word)});
    const auto Slot = Shape == Case::After ? Base : Other;
    const auto Output =
        Shape == Case::After || Shape == Case::Overlap || Shape == Case::Outside
            ? Other
            : Base;
    Append(Entry, NdOp::STORE, {}, {Slot, Arg});
    Append(Entry, NdOp::LOAD, Loaded, {Slot});
    Append(Entry, NdOp::CALL, Status, {Target, Loaded, Output});
    Append(Entry, NdOp::COND_BR, {}, {Target, Status});
    const bool Join =
        Shape == Case::Fallthrough || Shape == Case::MissingEdge ||
        Shape == Case::DanglingEdge || Shape == Case::IncompleteJoin ||
        Shape == Case::ExceptionalJoin;
    for (int I : {1, 2}) {
      auto &Arm = Function.Blocks[I];
      Arm.Id = I;
      Arm.StartAddr = I;
      if (Shape != Case::MissingPredecessor || I == 1)
        Arm.Preds.push_back(0);
      if (I == 1) {
        Append(Arm, NdOp::LOAD, Value,
               {Shape == Case::ReadSpill ? Slot : Output});
        if (Shape == Case::Ordered)
          Arm.Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
        if (Join) {
          if (Shape != Case::MissingEdge)
            Arm.Succs.push_back(Shape == Case::DanglingEdge ? 3 : 2);
          continue;
        }
      } else if (Shape == Case::WriteSpill || Shape == Case::UnknownWrite) {
        Append(Arm, NdOp::STORE, {},
               {Shape == Case::WriteSpill ? Slot : Status, Amount});
      } else if (Shape == Case::ExtraCall) {
        Append(Arm, NdOp::CALL, {}, {Target, Loaded, Output});
      }
      auto Result = I == 1 ? Value : Shape == Case::OtherUse ? Loaded : Amount;
      if (Join) {
        if (Shape != Case::MissingEdge && Shape != Case::DanglingEdge)
          Arm.Preds.push_back(1);
        auto &Phi = Arm.Phis.emplace_back();
        Result = Phi.Output = Reg(4, 3, Status.RegOff);
        Phi.Args.emplace_back(0, Amount);
        if (Shape != Case::IncompleteJoin)
          Phi.Args.emplace_back(1, Value);
        if (Shape == Case::ExceptionalJoin)
          Phi.ExceptionalEntry = Amount;
      }
      if (I == 1 || Shape != Case::Unbalanced)
        Append(Arm, NdOp::INT_ADD, Reg(2, I + 1, TRI.StackPointer),
               {Base, Amount});
      Append(Arm, NdOp::RETURN, {}, {Result});
    }
    const auto Size = Shape == Case::Incomplete ? 0
                      : Shape == Case::Overlap
                          ? Word
                          : 3 * Word + unsigned(Shape == Case::PartialOverlap);
    const auto Record =
        NdType::makePtr(NdType::makeNamedRecord("Result", Size));
    auto Result = inferMedSourcePointerParameterTypes(
        Function, Arch::X64, {{Target.ConstVal, {Path, Record}}});
    ASSERT_EQ(Result.size(), 1u);
    EXPECT_EQ(bool(Result[0]), Shape == Case::Before || Shape == Case::After ||
                                   Shape == Case::Fallthrough);
    if (Result[0])
      EXPECT_EQ(Result[0]->Pointee->Size, 1u);
  }
}
