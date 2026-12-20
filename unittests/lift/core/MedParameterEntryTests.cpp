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
#include "neverd/ir/med/X86/I386StackInteger.h"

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

// A pointer use identifies the base. The way each loaded byte is extended
// identifies its signedness. A conflicting use must lose the element type.
TEST(MedParameterEntry, OnlyConsistentByteReadsSupplyAPointee) {
  enum class Case {
    Unsigned,
    Signed,
    Indexed,
    TwoReads,
    Packed,
    MixedWidth,
    MixedSign,
    ConflictingExtension,
    RawWord,
    PartialLanes,
    RepeatedLane,
    NonzeroHigh,
    Escaped,
    OffsetBits,
    Call,
    Ordered,
    UnknownStore,
    PartialSpill,
    SpillReload,
    LowSigned,
    LowUnsigned,
    LowMixed,
    LowBitsOnly,
    AlternateSign,
    BadConcat,
    BadSlice,
    UnknownIndex,
    FrameIndex,
    LowEscape,
    RepeatSigned,
    SelectSigned,
    LaneSigned,
    BadSignShift,
    BadSignSource,
    MaskFalse,
    MaskSize,
    MaskCondition,
    NoSignShift,
    OtherLane,
    ExtraLaneRead,
    AlternateLane,
    UnsignedConflict
  };
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Word = TRI.PointerSize;
  for (bool Spill : {false, true})
    for (auto Shape : {Case::Unsigned,      Case::Signed,
                       Case::Indexed,       Case::TwoReads,
                       Case::Packed,        Case::MixedWidth,
                       Case::MixedSign,     Case::ConflictingExtension,
                       Case::RawWord,       Case::PartialLanes,
                       Case::RepeatedLane,  Case::NonzeroHigh,
                       Case::Escaped,       Case::OffsetBits,
                       Case::Call,          Case::Ordered,
                       Case::UnknownStore,  Case::PartialSpill,
                       Case::SpillReload,   Case::LowSigned,
                       Case::LowUnsigned,   Case::LowMixed,
                       Case::LowBitsOnly,   Case::AlternateSign,
                       Case::BadConcat,     Case::BadSlice,
                       Case::UnknownIndex,  Case::FrameIndex,
                       Case::LowEscape,     Case::RepeatSigned,
                       Case::SelectSigned,  Case::LaneSigned,
                       Case::BadSignShift,  Case::BadSignSource,
                       Case::MaskFalse,     Case::MaskSize,
                       Case::MaskCondition, Case::NoSignShift,
                       Case::OtherLane,     Case::ExtraLaneRead,
                       Case::AlternateLane, Case::UnsignedConflict}) {
      if (!Spill && (Shape == Case::UnknownStore ||
                     Shape == Case::PartialSpill || Shape == Case::SpillReload))
        continue;
      SCOPED_TRACE(Spill);
      SCOPED_TRACE(unsigned(Shape));
      MedFunc Function;
      Function.FrameSize = Spill ? Word : 0;
      auto &Block = Function.Blocks.emplace_back();
      Block.Id = 0;
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.Id = 0;
      Param.TheArch = Arch::X64;
      Param.RegOff = TRI.IntParamRegs[0];
      Param.Size = Word;
      Function.Params.push_back(Param);
      auto Arg = Param;
      Arg.Kind = MedVar::Reg;
      Arg.Id = 1;
      int Next = 2;
      auto Emit = [&](NdOp Code, uint16_t Size,
                      std::initializer_list<MedVar> Inputs) {
        auto &Op = Block.Ops.emplace_back();
        Op.Opcode = Code;
        Op.Output.Kind = MedVar::Temp;
        Op.Output.Id = Next++;
        Op.Output.Size = Size;
        Op.Output.TheArch = Arch::X64;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        return Op.Output;
      };
      const auto Zero = MedVar::makeConst(0, 1);
      auto Address = Arg;
      if (Spill) {
        auto SP = Arg;
        SP.RegOff = TRI.StackPointer;
        SP.Id = Next++;
        const auto Slot =
            Emit(NdOp::INT_SUB, Word, {SP, MedVar::makeConst(Word, Word)});
        Emit(NdOp::STORE, 0, {Slot, Arg});
        if (Shape == Case::PartialSpill)
          Emit(NdOp::STORE, 0, {Slot, Zero});
        if (Shape == Case::UnknownStore)
          Emit(NdOp::STORE, 0, {MedVar::makeConst(0x4000, Word), Zero});
        if (Shape == Case::SpillReload)
          Emit(NdOp::LOAD, 1, {Slot});
        Address = Emit(NdOp::LOAD, Word, {Slot});
      }
      if (Shape == Case::Indexed)
        Address =
            Emit(NdOp::INT_ADD, Word, {Address, MedVar::makeConst(3, Word)});
      if (Shape == Case::UnknownIndex || Shape == Case::FrameIndex) {
        auto Index = Arg;
        Index.RegOff =
            Shape == Case::FrameIndex ? TRI.StackPointer : TRI.IntParamRegs[1];
        Index.Id = Next++;
        Address = Emit(NdOp::INT_ADD, Word, {Address, Index});
      }
      const auto Byte = Emit(NdOp::LOAD, 1, {Address});
      if (Shape == Case::Ordered)
        Block.Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
      const bool Low = Shape == Case::LowSigned || Shape == Case::LowUnsigned ||
                       Shape == Case::LowMixed || Shape == Case::LowBitsOnly ||
                       Shape == Case::AlternateSign || Shape == Case::LowEscape;
      const bool SignedVector = Shape >= Case::RepeatSigned;
      auto Value =
          Emit(Shape == Case::Signed ||
                       (SignedVector && Shape != Case::UnsignedConflict)
                   ? NdOp::INT_SEXT
                   : NdOp::INT_ZEXT,
               Low ? 4 : Word, {Byte});
      if (Low) {
        const auto Wide = Emit(NdOp::INT_ZEXT, Word, {Value});
        if (Shape == Case::LowMixed)
          Emit(NdOp::INT_ADD, Word, {Wide, Wide});
        const auto LowByte = Emit(NdOp::SUBBYTES, 1, {Wide, Zero});
        if (Shape == Case::LowEscape)
          Emit(NdOp::STORE, 0, {MedVar::makeConst(0x5000, Word), LowByte});
        Value = Shape == Case::LowBitsOnly
                    ? LowByte
                    : Emit(Shape == Case::LowUnsigned ? NdOp::INT_ZEXT
                                                      : NdOp::INT_SEXT,
                           Word, {LowByte});
        if (Shape == Case::AlternateSign)
          Emit(NdOp::INT_ZEXT, Word, {LowByte});
      }
      if (Shape == Case::TwoReads || Shape == Case::MixedWidth ||
          Shape == Case::MixedSign) {
        const auto Other =
            Emit(NdOp::INT_ADD, Word, {Address, MedVar::makeConst(4, Word)});
        const auto Loaded =
            Emit(NdOp::LOAD, Shape == Case::MixedWidth ? 2 : 1, {Other});
        Emit(Shape == Case::MixedSign ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Word,
             {Loaded});
      }
      if (Shape == Case::Packed || Shape == Case::RawWord ||
          Shape == Case::PartialLanes || Shape == Case::RepeatedLane ||
          Shape == Case::NonzeroHigh || Shape == Case::BadConcat ||
          Shape == Case::BadSlice) {
        const auto Pair = Emit(NdOp::LOAD, 2, {Address});
        const auto Wide = Emit(NdOp::INT_ZEXT, Word, {Pair});
        for (unsigned I : {0u, 1u}) {
          if (I && Shape == Case::PartialLanes)
            continue;
          auto View = Wide;
          if (Shape == Case::BadSlice)
            View.Size = 1;
          const auto Lane =
              Emit(NdOp::SUBBYTES, 1,
                   {View, MedVar::makeConst(Shape == Case::RepeatedLane ? 0 : I,
                                            Word)});
          Emit(NdOp::CONCAT, Shape == Case::BadConcat ? 3 : 2,
               {MedVar::makeConst(Shape == Case::NonzeroHigh, 1), Lane});
        }
        if (Shape == Case::RawWord)
          Emit(NdOp::INT_ADD, Word, {Wide, Value});
      }
      if (SignedVector) {
        const auto Pair = Emit(NdOp::LOAD, 2, {Address});
        const auto Wide = Emit(NdOp::INT_ZEXT, Word, {Pair});
        for (unsigned I : {0u, 1u}) {
          const auto Lane =
              Emit(NdOp::SUBBYTES, 1, {Wide, MedVar::makeConst(I, Word)});
          if (Shape == Case::LaneSigned || Shape == Case::UnsignedConflict ||
              Shape == Case::AlternateLane) {
            Emit((Shape == Case::AlternateLane && I) ? NdOp::INT_ZEXT
                                                     : NdOp::INT_SEXT,
                 4, {Lane});
            continue;
          }
          const auto Sign = Emit(
              NdOp::SUBBYTES, 1,
              {Wide,
               MedVar::makeConst(Shape == Case::OtherLane ? 1 - I : I, Word)});
          if (Shape == Case::ExtraLaneRead)
            Emit(NdOp::INT_ZEXT, Word, {Sign});
          if (Shape == Case::SelectSigned || Shape == Case::MaskFalse ||
              Shape == Case::MaskSize || Shape == Case::MaskCondition) {
            const auto Z =
                Emit(NdOp::SUBBYTES, 1, {MedVar::makeConst(0, 2), Zero});
            const auto Negative = Emit(
                Shape == Case::MaskCondition ? NdOp::INT_LESS : NdOp::INT_SLESS,
                1, {Sign, Z});
            const auto Mask =
                Emit(NdOp::SELECT, 1,
                     {Negative,
                      MedVar::makeConst(Shape == Case::MaskSize ? 127 : 255, 1),
                      MedVar::makeConst(Shape == Case::MaskFalse ? 1 : 0, 1)});
            Emit(NdOp::CONCAT, 2, {Mask, Lane});
          } else {
            const auto Repeat = Emit(NdOp::CONCAT, 2, {Sign, Lane});
            const auto Quad =
                Emit(NdOp::CONCAT, 4,
                     {Shape == Case::BadSignSource ? Pair : Repeat, Repeat});
            const auto Amount = Emit(
                NdOp::COPY, 4,
                {MedVar::makeConst(Shape == Case::BadSignShift ? 23 : 24, 4)});
            if (Shape != Case::NoSignShift)
              Emit(NdOp::INT_ASHR, 4, {Quad, Amount});
          }
        }
      }
      if (Shape == Case::ConflictingExtension)
        Emit(NdOp::INT_SEXT, Word, {Byte});
      if (Shape == Case::Escaped)
        Emit(NdOp::STORE, 0, {MedVar::makeConst(0x5000, Word), Address});
      if (Shape == Case::OffsetBits)
        Emit(NdOp::SUBBYTES, 1, {Address, Zero});
      if (Shape == Case::Call)
        Emit(NdOp::CALL, 0, {MedVar::makeConst(0x4000, Word), Address});
      Emit(NdOp::RETURN, 0, {Value});
      refreshInferredMedParameters(Function, Arch::X64);
      ASSERT_EQ(Function.TypedParams.size(), 1u);
      const auto &Type = Function.TypedParams[0].Type;
      ASSERT_TRUE(Type);
      const bool Typed = Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
                         Type->Pointee->Kind == NdTypeKind::Int &&
                         Type->Pointee->Size == 1;
      EXPECT_EQ(Typed,
                Shape == Case::Unsigned || Shape == Case::Signed ||
                    Shape == Case::Indexed || Shape == Case::TwoReads ||
                    Shape == Case::Packed || Shape == Case::LowUnsigned ||
                    Shape == Case::LowSigned || Shape == Case::RepeatSigned ||
                    Shape == Case::SelectSigned || Shape == Case::LaneSigned);
      if (Typed)
        EXPECT_EQ(Type->Pointee->IsSigned, Shape == Case::Signed ||
                                               Shape == Case::LowSigned ||
                                               SignedVector);
    }
}

// A cursor starts at the input, advances by the number of bytes read,
// and is compared with the end of the same range. The low-register PHI
// has no reader unless the function actually returns it.
TEST(MedParameterEntry, EveryPathOfAByteCursorHasOneBase) {
  enum class Case {
    Loop,
    ZeroTest,
    OtherBase,
    ForeignEnd,
    UnknownIncoming,
    NarrowIncoming,
    DuplicateIncoming,
    UsedLowBits,
    ReturnExtended,
    ReturnSlice,
    WrongPhiWidth,
    WrongReturnWidth,
    TruncatedWord,
    PartialVector
  };
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Word = TRI.PointerSize;
  for (auto Shape :
       {Case::Loop, Case::ZeroTest, Case::OtherBase, Case::ForeignEnd,
        Case::UnknownIncoming, Case::NarrowIncoming, Case::DuplicateIncoming,
        Case::UsedLowBits, Case::ReturnExtended, Case::ReturnSlice,
        Case::WrongPhiWidth, Case::WrongReturnWidth, Case::TruncatedWord,
        Case::PartialVector}) {
    SCOPED_TRACE(unsigned(Shape));
    MedFunc F;
    F.Blocks.resize(3);
    auto &Entry = F.Blocks[0];
    auto &Loop = F.Blocks[1];
    auto &Exit = F.Blocks[2];
    Entry.Id = 0;
    Entry.Succs = {1};
    Loop.Id = 1;
    Loop.StartAddr = 1;
    Loop.Preds = {0, 1};
    Loop.Succs = {1, 2};
    Exit.Id = 2;
    Exit.StartAddr = 2;
    Exit.Preds = {1};
    auto &P = F.Params.emplace_back();
    P.Kind = MedVar::Param;
    P.Id = 0;
    P.TheArch = Arch::X64;
    P.RegOff = TRI.IntParamRegs[0];
    P.Size = Word;
    int Next = 1;
    auto Var = [&](uint16_t Size) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.TheArch = Arch::X64;
      V.Size = Size;
      V.Id = Next++;
      return V;
    };
    const auto Emit = [&](MedBlock &Block, NdOp Code, MedVar Result,
                          std::initializer_list<MedVar> Inputs) {
      auto &Op = Block.Ops.emplace_back();
      Op.Opcode = Code;
      Op.Output = Result;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      return Op.Output;
    };
    const auto Foreign = Var(Word);
    const auto End =
        Emit(Entry, NdOp::INT_ADD, Var(Word), {P, MedVar::makeConst(32, Word)});
    const auto Start = Emit(Entry, NdOp::COPY, Var(Word), {P});
    auto &Join = Loop.Phis.emplace_back();
    auto Cursor = Join.Output = Var(Word);
    const auto Chunk = Emit(Loop, NdOp::LOAD, Var(16), {Cursor});
    for (unsigned I = 0; I < Chunk.Size; ++I) {
      if (Shape == Case::PartialVector && I == 0)
        continue;
      const auto Byte =
          Emit(Loop, NdOp::SUBBYTES, Var(1), {Chunk, MedVar::makeConst(I, 1)});
      Emit(Loop, NdOp::INT_ZEXT, Var(4), {Byte});
    }
    const auto Last = Emit(Loop, NdOp::LOAD, Var(1), {Cursor});
    const auto Wide = Emit(Loop, NdOp::INT_ZEXT, Var(4), {Last});
    auto Advance = Emit(Loop, NdOp::INT_ADD, Var(Word),
                        {Cursor, MedVar::makeConst(16, Word)});
    if (Shape == Case::NarrowIncoming)
      Advance.Size = 4;
    Join.Args.emplace_back(0, Start);
    Join.Args.emplace_back(Shape == Case::DuplicateIncoming ? 0 : 1,
                           Shape == Case::OtherBase ? Foreign
                           : Shape == Case::UnknownIncoming
                               ? MedVar::makeConst(0, Word)
                               : Advance);
    auto &Low = Exit.Phis.emplace_back();
    auto Extended = Low.Output = Var(Shape == Case::WrongPhiWidth ? 2 : 4);
    Low.Args.emplace_back(1, Wide);
    auto &Unobserved = Exit.Phis.emplace_back();
    Unobserved.Output = Var(4);
    auto Shadow = Var(4);
    Shadow.Kind = MedVar::Reg;
    Shadow.RegOff = TRI.IntParamRegs[1];
    Emit(Loop, NdOp::SUBBYTES, Shadow, {Advance, MedVar::makeConst(0, 1)});
    Unobserved.Args.emplace_back(1, Shadow);
    const auto Test =
        Emit(Loop, NdOp::INT_NOTEQUAL, Var(1),
             {Advance, Shape == Case::ForeignEnd ? Foreign : End});
    Emit(Loop, NdOp::COND_BR, {}, {MedVar::makeConst(1, Word), Test});
    if (Shape == Case::TruncatedWord)
      Emit(Exit, NdOp::RETURN, {}, {Chunk});
    else if (Shape == Case::ReturnSlice)
      Emit(Exit, NdOp::RETURN, {},
           {Emit(Exit, NdOp::SUBBYTES, Var(1),
                 {Extended, MedVar::makeConst(0, 1)})});
    else if (Shape == Case::ReturnExtended || Shape == Case::WrongPhiWidth ||
             Shape == Case::WrongReturnWidth) {
      if (Shape == Case::WrongReturnWidth)
        Extended.Size = 1;
      Emit(Exit, NdOp::RETURN, {}, {Extended});
    } else if (Shape == Case::ZeroTest)
      Emit(Exit, NdOp::RETURN, {},
           {Emit(Exit, NdOp::INT_NOTEQUAL, Var(1),
                 {P, MedVar::makeConst(0, Word)})});
    else
      Emit(Exit, NdOp::RETURN, {},
           {Shape == Case::UsedLowBits ? Unobserved.Output : Test});
    refreshInferredMedParameters(F, Arch::X64);
    ASSERT_EQ(F.TypedParams.size(), 1u);
    const auto &Type = F.TypedParams[0].Type;
    ASSERT_TRUE(Type);
    const bool BytePointer = Type->Kind == NdTypeKind::Ptr && Type->Pointee &&
                             Type->Pointee->Size == 1 &&
                             !Type->Pointee->IsSigned;
    EXPECT_EQ(BytePointer, Shape == Case::Loop || Shape == Case::ZeroTest ||
                               Shape == Case::ReturnExtended);
  }
}

// A whole-word load can be narrowed only as a display of the body,
// never as an assertion about the word supplied by the caller.
TEST(MedParameterEntry, I386StackIntegersRequireAnExactLowSlice) {
  enum class Case {
    Direct,
    ViaSlot,
    MixedSign,
    MixedWidth,
    Whole,
    HighSlice,
    Modified,
    OtherRead,
    OtherWidth,
    Outside,
    UnknownAddress,
    IncorrectReload,
    Exceptional,
    Caught,
    Caller,
    Variadic,
    Register,
    Mutable,
    Alias,
    Cleanup,
    Declared,
    Ordered,
    Segmented,
    ExtraOutput,
    MissingInput
  };
  const auto &TRI = getTargetRegInfo(Arch::X86);
  const auto Word = TRI.PointerSize;
  for (const auto Shape :
       {Case::Direct,      Case::ViaSlot,        Case::MixedSign,
        Case::MixedWidth,  Case::Whole,          Case::HighSlice,
        Case::Modified,    Case::OtherRead,      Case::OtherWidth,
        Case::Outside,     Case::UnknownAddress, Case::IncorrectReload,
        Case::Exceptional, Case::Caught,         Case::Caller,
        Case::Variadic,    Case::Register,       Case::Mutable,
        Case::Alias,       Case::Cleanup,        Case::Declared,
        Case::Ordered,     Case::Segmented,      Case::ExtraOutput,
        Case::MissingInput}) {
    for (unsigned Bytes : {1u, 2u}) {
      SCOPED_TRACE(unsigned(Shape));
      SCOPED_TRACE(Bytes);
      MedFunc F;
      F.FrameSize = Shape == Case::Outside ? 0 : Word;
      F.CC = CallingConv::CDECL;
      F.CalleePopBytes = Shape == Case::Cleanup ? Word : 0;
      F.IsVariadic = Shape == Case::Variadic;
      F.SourceParametersBound = Shape == Case::Declared;
      if (Shape == Case::Mutable)
        F.MutableStackParamHomes.emplace_back(0, Word);
      auto &P = F.Params.emplace_back();
      P.TheArch = Arch::X86;
      P.Kind = MedVar::Param;
      P.Size = Word;
      P.RegOff = Shape == Case::Register ? TRI.StackPointer : kNoParamReg;
      auto &B = F.Blocks.emplace_back();
      B.Id = 0;
      if (Shape == Case::Exceptional)
        B.ExceptionalPreds.emplace_back();
      if (Shape == Case::Caught)
        B.ExceptionalSuccs.emplace_back();
      int Next = 1;
      auto Emit = [&](NdOp Code, uint16_t Size,
                      std::initializer_list<MedVar> Inputs) {
        auto &Op = B.Ops.emplace_back();
        Op.Opcode = Code;
        Op.Output.TheArch = Arch::X86;
        Op.Output.Id = Next++;
        Op.Output.Size = Size;
        for (const auto &V : Inputs)
          Op.addInput(V);
        return Op.Output;
      };
      auto Low = P;
      Low.Size = Bytes;
      if (Shape != Case::Direct) {
        auto SP = P;
        SP.Id = Next++;
        SP.Kind = MedVar::Reg;
        SP.RegOff = TRI.StackPointer;
        const auto Slot =
            Emit(NdOp::INT_SUB, Word, {SP, MedVar::makeConst(Word, Word)});
        const auto Part =
            Emit(NdOp::SUBBYTES, Bytes,
                 {P, MedVar::makeConst(Shape == Case::HighSlice, Word)});
        Emit(NdOp::STORE, 0, {Slot, Part});
        if (Shape == Case::Ordered)
          B.Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
        if (Shape == Case::Segmented)
          B.Ops.back().MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
        if (Shape == Case::Modified)
          Emit(NdOp::STORE, 0, {Slot, MedVar::makeConst(0, 1)});
        if (Shape == Case::OtherRead)
          Emit(NdOp::LOAD, 1, {Slot});
        if (Shape == Case::UnknownAddress)
          Emit(NdOp::LOAD, 1, {MedVar::makeConst(0x2000, Word)});
        if (Shape == Case::Caller)
          Emit(NdOp::CALL, Word, {MedVar::makeConst(0x1000, Word)});
        if (Shape == Case::Alias)
          Emit(NdOp::COPY, Bytes, {Part});
        Low =
            Emit(NdOp::LOAD, Shape == Case::OtherWidth ? Word : Bytes, {Slot});
        if (Shape == Case::IncorrectReload)
          Low.Size = 3 - Bytes;
      }
      auto Val = Emit(NdOp::INT_SEXT, Word, {Low});
      if (Shape == Case::Whole)
        Val = Emit(NdOp::INT_ADD, Word, {P, Val});
      if (Shape == Case::MixedWidth || Shape == Case::MixedSign) {
        auto More = P;
        More.Size = Shape == Case::MixedWidth ? 3 - Bytes : Bytes;
        Emit(Shape == Case::MixedSign ? NdOp::INT_ZEXT : NdOp::INT_SEXT, Word,
             {More});
      }
      Emit(NdOp::RETURN, 0, {Val});
      if (Shape == Case::ExtraOutput)
        B.Ops.back().IntrinsicOutputs.push_back(P);
      if (Shape == Case::MissingInput)
        B.Ops.back().NumInputs = B.Ops.back().Inputs.size() + 1;
      auto Views = i386StackIntegerViews(F, Arch::X86, BinaryFormat::ELF);
      const bool Valid = Shape == Case::Direct || Shape == Case::ViaSlot;
      EXPECT_EQ(Views.size(), unsigned(Valid));
      if (!Views.empty()) {
        EXPECT_EQ(Views.begin()->first, 0u);
        EXPECT_EQ(Views.begin()->second.Bytes, Bytes);
        EXPECT_TRUE(Views.begin()->second.Signed);
      }
      EXPECT_TRUE(
          i386StackIntegerViews(F, Arch::X64, BinaryFormat::ELF).empty());
      EXPECT_TRUE(
          i386StackIntegerViews(F, Arch::X86, BinaryFormat::COFF).empty());
    }
  }
}

// A call argument equal to the last index plus one can be incidental.
// Look for a comparison of the actual induction variable against the count.
TEST(MedParameterEntry, ACountMustBoundTheIndexedStores) {
  enum class Case {
    Loop,
    Reversed,
    Unrolled,
    NarrowStore,
    Misaligned,
    WrongScale,
    NoCount,
    UnrelatedCounter,
    UnusedComparison,
    OtherWrite,
    Loaded,
    PartialAddress,
    PointerEscapes,
    NonDefaultSegment,
    Atomic,
    BoundClobbered,
    ExternalCall,
    InvalidFlow,
    ReusedParameter,
    Variadic,
    Packed,
    OffsetStart,
    WrongStep,
    WrongUpdate,
    MissingPack,
    MixedLanes,
    DuplicatePack,
    RawPack,
    ReadBack,
    PackedEscape
  };
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Word = TRI.PointerSize;
  for (const auto Shape : {Case::Loop,
                           Case::Reversed,
                           Case::Unrolled,
                           Case::NarrowStore,
                           Case::Misaligned,
                           Case::WrongScale,
                           Case::NoCount,
                           Case::UnrelatedCounter,
                           Case::UnusedComparison,
                           Case::OtherWrite,
                           Case::Loaded,
                           Case::PartialAddress,
                           Case::PointerEscapes,
                           Case::NonDefaultSegment,
                           Case::Atomic,
                           Case::BoundClobbered,
                           Case::ExternalCall,
                           Case::InvalidFlow,
                           Case::ReusedParameter,
                           Case::Variadic,
                           Case::Packed,
                           Case::OffsetStart,
                           Case::WrongStep,
                           Case::WrongUpdate,
                           Case::MissingPack,
                           Case::MixedLanes,
                           Case::DuplicatePack,
                           Case::RawPack,
                           Case::ReadBack,
                           Case::PackedEscape}) {
    SCOPED_TRACE(unsigned(Shape));
    MedFunc F;
    F.IsVariadic = Shape == Case::Variadic;
    F.Blocks.resize(3);
    auto &Entry = F.Blocks[0];
    auto &Loop = F.Blocks[1];
    auto &Exit = F.Blocks[2];
    Entry.Id = 0;
    Entry.Succs = {1};
    Loop.Id = 1;
    Loop.StartAddr = 1;
    Loop.Preds = {0, 1};
    Loop.Succs = {1, 2};
    Exit.Id = 2;
    Exit.StartAddr = 2;
    Exit.Preds = {1};
    for (unsigned I : {0u, 1u}) {
      auto &P = F.Params.emplace_back();
      P.Kind = MedVar::Param;
      P.Id = I;
      P.TheArch = Arch::X64;
      P.Size = Word;
      P.RegOff = TRI.IntParamRegs[I];
    }
    auto Base = F.Params[0];
    auto Count = F.Params[1];
    int Next = 2;
    auto Var = [&](uint16_t Size) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.TheArch = Arch::X64;
      V.Size = Size;
      V.Id = Next++;
      return V;
    };
    auto Emit = [&](NdOp Op, uint16_t Size,
                    std::initializer_list<MedVar> Inputs) {
      auto &O = Loop.Ops.emplace_back();
      O.Opcode = Op;
      O.Output = Var(Size);
      for (const auto &V : Inputs)
        O.addInput(V);
      return O.Output;
    };
    const auto Zero = MedVar::makeConst(0, Word);
    const auto One = MedVar::makeConst(1, Word);
    auto &Phi = Loop.Phis.emplace_back();
    const auto Index = Phi.Output = Var(Word);
    const auto Offset = Emit(
        NdOp::INT_MULT, Word,
        {Index, MedVar::makeConst(Shape == Case::WrongScale ? 2 : 4, Word)});
    const auto Address = Shape == Case::Reversed
                             ? Emit(NdOp::INT_ADD, Word, {Offset, Base})
                             : Emit(NdOp::INT_ADD, Word, {Base, Offset});
    const auto Stored =
        MedVar::makeConst(19, Shape == Case::NarrowStore ? 2 : 4);
    Emit(NdOp::STORE, 0, {Address, Stored});
    if (Shape == Case::NonDefaultSegment)
      Loop.Ops.back().MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    if (Shape == Case::Atomic)
      Loop.Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
    if (Shape == Case::Unrolled || Shape == Case::Misaligned) {
      const auto More = Emit(
          NdOp::INT_ADD, Word,
          {Address, MedVar::makeConst(Shape == Case::Unrolled ? 4 : 1, Word)});
      Emit(NdOp::STORE, 0, {More, Stored});
    }
    if (Shape == Case::OtherWrite)
      Emit(NdOp::STORE, 0, {Count, Stored});
    if (Shape == Case::Loaded)
      Emit(NdOp::LOAD, 4, {Address});
    if (Shape == Case::PartialAddress)
      Emit(NdOp::SUBBYTES, 4, {Base, Zero});
    if (Shape == Case::PointerEscapes)
      Emit(NdOp::STORE, 0, {Zero, Base});
    if (Shape == Case::ExternalCall)
      Emit(NdOp::CALL, 0, {Zero});
    if (Shape == Case::ReusedParameter)
      Emit(NdOp::INT_MULT, Word, {Base, Count});
    const auto Advance = Emit(
        NdOp::INT_ADD, Word,
        {Index, Shape == Case::Unrolled ? MedVar::makeConst(2, Word) : One});
    Phi.Args.emplace_back(0, Zero);
    Phi.Args.emplace_back(Shape == Case::InvalidFlow ? 0 : 1, Advance);
    if (Shape >= Case::Packed) {
      auto &Bytes = Loop.Phis.emplace_back();
      const auto Cursor = Bytes.Output = Var(Word);
      const auto Group =
          Shape == Case::RawPack
              ? Var(8)
              : Emit(NdOp::CONCAT, 8,
                     {MedVar::makeConst(0, Shape == Case::MixedLanes ? 2 : 4),
                      MedVar::makeConst(0, Shape == Case::MixedLanes ? 6 : 4)});
      for (unsigned I : {0u, 1u}) {
        if (I && Shape == Case::MissingPack)
          continue;
        auto To = Emit(NdOp::INT_ADD, Word, {Base, Cursor});
        if (I && Shape != Case::DuplicatePack)
          To = Emit(NdOp::INT_ADD, Word, {To, MedVar::makeConst(8, Word)});
        Emit(NdOp::STORE, 0, {To, Group});
        if (Shape == Case::ReadBack)
          Emit(NdOp::LOAD, 8, {To});
        if (Shape == Case::PackedEscape)
          Emit(NdOp::INT_ADD, Word, {To, Count});
      }
      auto Step =
          Emit(NdOp::INT_ADD, Word,
               {Shape == Case::WrongUpdate ? Index : Cursor,
                MedVar::makeConst(Shape == Case::WrongStep ? 24 : 16, Word)});
      Bytes.Args.emplace_back(0, Shape == Case::OffsetStart ? One : Zero);
      Bytes.Args.emplace_back(1, Step);
    }
    if (Shape == Case::BoundClobbered)
      Count.SSAVer = 1;
    const auto Compare =
        Emit(NdOp::INT_NOTEQUAL, 1,
             {Shape == Case::UnrelatedCounter ? Var(Word) : Advance,
              Shape == Case::NoCount ? MedVar::makeConst(8, Word) : Count});
    Emit(NdOp::COND_BR, 0,
         {One, Shape == Case::UnusedComparison ? Var(1) : Compare});
    Exit.Ops.emplace_back().Opcode = NdOp::RETURN;
    const bool Known = Shape == Case::Loop || Shape == Case::Reversed ||
                       Shape == Case::Unrolled || Shape == Case::Packed;
    EXPECT_EQ(indexedOutputElementBytes(F, Arch::X64), Known ? 4u : 0u);
    EXPECT_EQ(indexedOutputElementBytes(F, Arch::AArch64), 0u);
  }
}
