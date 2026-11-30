//===- InterpreterMachineState.cpp - Explicit recovery source ABI --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/analysis/arch/x86_64/InterpreterMachineState.h"

#include "../../core/FrameEntryConstraints.h"
#include "X64ArchitecturalValues.h"
#include "X64ControlTransitions.h"
#include "X64MachineFlags.h"
#include "X64Recovery.h"
#include "X64StreamStore.h"

#include "neverd/analysis/arch/x86_64/InterpreterMachineRegionSource.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowArchitecturalValue.h"
#include "neverd/ir/low/LowRawCall.h"
#include "neverd/ir/low/LowRawEnvironment.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/symbolic/SymExec.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/Support/Errc.h"

#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace neverd::analysis {
namespace {

// Disjoint from every architectural register bank. These are initialized
// scalar identities for SSA construction, never additional source inputs.
constexpr uint64_t GuestBase = uint64_t{1} << 32;
constexpr uint64_t StatePointer = GuestBase + 256;
constexpr uint64_t SystemFlags = GuestBase + 264;
constexpr uint64_t ProfileStatus = GuestBase + 272;
constexpr uint64_t QueryIndex = GuestBase + 280;
constexpr uint64_t QueryAddress = GuestBase + 288;
constexpr uint64_t QueryLeaf = GuestBase + 296;
constexpr uint64_t QuerySubleaf = GuestBase + 304;
constexpr uint64_t ChoiceIndex = GuestBase + 312;
constexpr uint64_t ChoiceAddress = GuestBase + 320;
constexpr uint64_t ChoiceFailurePC = GuestBase + 328;
constexpr uint64_t ChoiceFailureFlags = GuestBase + 336;
constexpr uint64_t GuestVectorBase = GuestBase + 512;
constexpr uint64_t ScratchBase = uint64_t{1} << 61;
constexpr uint64_t ScratchEnd = uint64_t{1} << 62;
using FlagProfile = detail::X64MachineFlags;
constexpr auto &Flags = FlagProfile::Flags;

struct MachineRegionSourcePlan {
  std::map<va_t, InterpreterMachineRegionExitX64V1> Exits;
  std::map<va_t, va_t> ReturningCalls;
  std::map<va_t, va_t> NativeAddresses;
  std::map<va_t, va_t> PendingTraps;
  std::set<va_t> OuterReturns;
  bool ArchitecturalChoices = false;
  bool BoundOperations = false;
  bool ReturningCallEffect = false;
  const SpecializationOptions *SegmentedMemory = nullptr;
  const SpecializationOptions *PageGlobal = nullptr;
  const SpecializationOptions *MXCSR = nullptr;
  const SpecializationOptions *EntryDomain = nullptr;
  uint64_t MaxChoiceSourceOperations = 0;
};

enum class MachineRegionSourceVersion {
  Base,
  ChoiceV1,
  ChoiceV2,
  ChoiceV3,
  ChoiceV4
};

llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, "%s",
                                 Message.str().c_str());
}

llvm::Error consumeSourceOperations(uint64_t &Remaining, size_t Count) {
  if (Count > Remaining)
    return invalid("machine choice source operation budget exhausted");
  Remaining -= Count;
  return llvm::Error::success();
}

NdVar scalar(uint64_t Value, uint16_t Size = 8) {
  return NdVar::scalar(Value, Size);
}

bool nativeRegister(const NdVar &Value) {
  if (!Value.isReg() || !Value.Size || Value.Size > 8)
    return false;
  if (Value.Offset < 128 && Value.Offset % 8 + Value.Size <= 8)
    return true;
  if (Value.Size == 1)
    for (const auto &[Offset, Bit] : Flags) {
      (void)Bit;
      if (Value.Offset == Offset)
        return true;
    }
  return false;
}

std::optional<unsigned> xmmIndex(NdVar Value) {
  if (!Value.isReg() || Value.Size != 16 || Value.Offset < x86reg::XMM0 ||
      Value.Offset > x86reg::XMM15 ||
      (Value.Offset - x86reg::VectorBase) % x86reg::VectorRegStride)
    return std::nullopt;
  return (Value.Offset - x86reg::VectorBase) / x86reg::VectorRegStride;
}

llvm::Error validateSourceTemporary(NdVar Value, bool VectorState = false) {
  if (Value.Size > (VectorState ? 16 : 8) || !Value.Size ||
      Value.Offset > InvalidVA - (Value.Size - 1))
    return invalid("machine source has an invalid temporary range");
  if (Value.Offset < ScratchEnd && Value.Offset + Value.Size - 1 >= ScratchBase)
    return invalid("machine source temporary overlaps wrapper scratch");
  return llvm::Error::success();
}

struct InstructionWriter {
  std::vector<LowOp> &Ops;
  va_t Address;
  bool StateRegisters = false;
  bool VectorState = false;
  uint64_t NextTemporary = ScratchBase;

  NdVar temporary(uint16_t Bytes = 8) {
    const auto Value = NdVar::tmp(NextTemporary, Bytes);
    NextTemporary += std::max<uint16_t>(Bytes, 8);
    return Value;
  }

  void emit(NdOp Opcode, NdVar Output, std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = Address;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    Ops.push_back(Op);
  }

  NdVar address(uint64_t Offset) {
    const NdVar Result = temporary();
    emit(NdOp::INT_ADD, Result, {NdVar::reg(StatePointer, 8), scalar(Offset)});
    return Result;
  }

  void load(NdVar Output, uint64_t Offset) {
    if (StateRegisters)
      emit(NdOp::COPY, Output, {NdVar::reg(Offset, Output.Size)});
    else
      emit(NdOp::LOAD, Output, {address(Offset)});
  }

  void store(uint64_t Offset, NdVar Value) {
    if (StateRegisters)
      emit(NdOp::COPY, NdVar::reg(Offset, Value.Size), {Value});
    else
      emit(NdOp::STORE, {}, {address(Offset), Value});
  }

  NdVar packedFlags() {
    NdVar Packed = NdVar::reg(SystemFlags, 8);
    for (const auto &[Offset, Bit] : Flags) {
      const NdVar Extended = temporary();
      emit(NdOp::INT_ZEXT, Extended, {NdVar::reg(GuestBase + Offset, 1)});
      const NdVar Shifted = temporary();
      emit(NdOp::INT_LEFT, Shifted, {Extended, scalar(Bit)});
      const NdVar Next = temporary();
      emit(NdOp::INT_OR, Next, {Packed, Shifted});
      Packed = Next;
    }
    return Packed;
  }

  void loadState(InterpreterMachineStateProfile Profile,
                 bool PreserveStatus = false) {
    NdVar OldStatus;
    if (PreserveStatus) {
      OldStatus = temporary();
      emit(NdOp::COPY, OldStatus, {NdVar::reg(ProfileStatus, 8)});
    }
    for (uint64_t Index = 0; Index != 16; ++Index)
      load(NdVar::reg(GuestBase + Index * 8, 8), Index * 8);
    if (VectorState)
      for (unsigned Index = 0; Index != 16; ++Index) {
        const auto Low = temporary(), High = temporary();
        const auto Offset =
            offsetof(InterpreterMachineQueryStateX64V2, XMM) + Index * 16;
        load(Low, Offset);
        load(High, Offset + 8);
        emit(NdOp::CONCAT, NdVar::reg(GuestVectorBase + Index * 16, 16),
             {High, Low});
      }
    const NdVar Packed = temporary();
    load(Packed, offsetof(InterpreterMachineStateX64V1, RFlags));
    const NdVar UnsupportedBits = temporary();
    emit(NdOp::INT_AND, UnsupportedBits,
         {Packed, scalar(~FlagProfile::entryMask(Profile))});
    const NdVar Unsupported = temporary(1);
    emit(NdOp::INT_NOTEQUAL, Unsupported, {UnsupportedBits, scalar(0)});
    const NdVar FixedBit = temporary();
    emit(NdOp::INT_AND, FixedBit, {Packed, scalar(2)});
    const NdVar MissingFixed = temporary(1);
    emit(NdOp::INT_EQUAL, MissingFixed, {FixedBit, scalar(0)});
    const NdVar Invalid = temporary(1);
    emit(NdOp::BOOL_OR, Invalid, {Unsupported, MissingFixed});
    const NdVar NewStatus = temporary();
    emit(NdOp::INT_ZEXT, NewStatus, {Invalid});
    if (PreserveStatus)
      emit(NdOp::INT_OR, NdVar::reg(ProfileStatus, 8), {OldStatus, NewStatus});
    else
      emit(NdOp::COPY, NdVar::reg(ProfileStatus, 8), {NewStatus});
    emit(NdOp::INT_AND, NdVar::reg(SystemFlags, 8),
         {Packed, scalar(~FlagProfile::SplitMask)});
    for (const auto &[Offset, Bit] : Flags) {
      const NdVar Shifted = temporary();
      emit(NdOp::INT_RIGHT, Shifted, {Packed, scalar(Bit)});
      const NdVar Masked = temporary();
      emit(NdOp::INT_AND, Masked, {Shifted, scalar(1)});
      emit(NdOp::INT_NOTEQUAL, NdVar::reg(GuestBase + Offset, 1),
           {Masked, scalar(0)});
    }
  }

  void entry(uint64_t ParameterRegister,
             InterpreterMachineStateProfile Profile =
                 InterpreterMachineStateProfile::UserX64NoFaultV1) {
    if (!StateRegisters)
      emit(NdOp::COPY, NdVar::reg(StatePointer, 8),
           {NdVar::reg(ParameterRegister, 8)});
    loadState(Profile);
  }

  void writeback(bool IncludeFlags = true) {
    for (uint64_t Index = 0; Index != 16; ++Index)
      store(Index * 8, NdVar::reg(GuestBase + Index * 8, 8));
    if (VectorState)
      for (unsigned Index = 0; Index != 16; ++Index)
        for (unsigned Half = 0; Half != 2; ++Half) {
          const auto Value = temporary();
          emit(NdOp::SUBBYTES, Value,
               {NdVar::reg(GuestVectorBase + Index * 16, 16),
                scalar(Half * 8, 4)});
          store(offsetof(InterpreterMachineQueryStateX64V2, XMM) + Index * 16 +
                    Half * 8,
                Value);
        }
    if (IncludeFlags)
      store(offsetof(InterpreterMachineStateX64V1, RFlags), packedFlags());
  }

  void leave(bool IncludeFlags = true) {
    writeback(IncludeFlags);
    if (StateRegisters) {
      emit(NdOp::RETURN, {}, {NdVar::reg(ProfileStatus, 8)});
      return;
    }
    // The wrapper's source ABI returns status in the real host RAX. Guest RAX
    // has already been relocated and committed to the state buffer above.
    emit(NdOp::COPY, NdVar::reg(x86reg::RAX, 8),
         {NdVar::reg(ProfileStatus, 8)});
    emit(NdOp::RETURN, {}, {NdVar::reg(x86reg::RAX, 8)});
  }

  llvm::Expected<NdVar> readRegister(NdVar Value) {
    if (VectorState)
      if (const auto Index = xmmIndex(Value))
        return NdVar::reg(GuestVectorBase + *Index * 16, 16);
    if (Value.Offset >= 128 || Value.Size == 8) {
      Value.Offset += GuestBase;
      return Value;
    }
    const auto &TRI = getTargetRegInfo(Arch::X64);
    const auto [Base, Bytes] = TRI.findWideReg(Value.Offset, Value.Size);
    const int Offset =
        TRI.subRegByteOffset(Value.Offset, Value.Size, Base, Bytes);
    if (Bytes != 8 || Base >= 128 || Offset < 0)
      return invalid("machine source has an unsupported GPR byte view");
    const NdVar Extracted = temporary(Value.Size);
    emit(NdOp::SUBBYTES, Extracted,
         {NdVar::reg(GuestBase + Base, 8), scalar(Offset, 4)});
    return Extracted;
  }

  llvm::Error writeRegister(NdVar Original, NdVar Value, bool LowSliceView) {
    const auto &TRI = getTargetRegInfo(Arch::X64);
    const auto [Base, Bytes] = TRI.findWideReg(Original.Offset, Original.Size);
    const int Offset =
        TRI.subRegByteOffset(Original.Offset, Original.Size, Base, Bytes);
    if (Bytes != 8 || Base >= 128 || Offset < 0)
      return invalid("machine source has an unsupported GPR byte write");
    const NdVar Full = NdVar::reg(GuestBase + Base, 8);
    if (!LowSliceView && TRI.writeZeroExtends(Original.Offset, Original.Size)) {
      emit(NdOp::INT_ZEXT, Full, {Value});
      return llvm::Error::success();
    }
    const uint64_t Mask = ((uint64_t{1} << (Original.Size * 8)) - 1)
                          << (Offset * 8);
    const NdVar Kept = temporary();
    emit(NdOp::INT_AND, Kept, {Full, scalar(~Mask)});
    const NdVar Extended = temporary();
    emit(NdOp::INT_ZEXT, Extended, {Value});
    const NdVar Shifted = temporary();
    emit(NdOp::INT_LEFT, Shifted, {Extended, scalar(Offset * 8)});
    emit(NdOp::INT_OR, Full, {Kept, Shifted});
    return llvm::Error::success();
  }
};

/// Instruction-local temporary offsets denote byte storage. Capture each
/// producer in fresh scalar storage before spelling differently sized reads;
/// later overlapping writes must not change an earlier producer's value.
struct InstructionTemporaryBytes {
  struct Byte {
    NdVar Value;
    uint16_t Index;
  };
  std::map<uint64_t, Byte> Bytes;

  void write(NdVar Destination, NdVar Value) {
    for (uint16_t I = 0; I != Destination.Size; ++I)
      Bytes[Destination.Offset + I] = {Value, I};
  }

  llvm::Expected<NdVar> read(NdVar Source, InstructionWriter &Writer) const {
    std::vector<Byte> Parts;
    for (uint16_t I = 0; I != Source.Size; ++I) {
      const auto Found = Bytes.find(Source.Offset + I);
      if (Found == Bytes.end())
        return invalid(
            "machine source has an unbound instruction temporary byte");
      Parts.push_back(Found->second);
    }
    NdVar Result;
    for (uint16_t Begin = 0; Begin != Source.Size;) {
      const auto &Part = Parts[Begin];
      uint16_t End = Begin + 1;
      while (End != Source.Size && Parts[End].Value == Part.Value &&
             Parts[End].Index == Part.Index + End - Begin)
        ++End;
      const uint16_t Size = End - Begin;
      auto Value = Part.Value;
      if (Part.Index || Size != Value.Size) {
        Value = Writer.temporary(Size);
        Writer.emit(NdOp::SUBBYTES, Value, {Part.Value, scalar(Part.Index, 4)});
      }
      if (Size != Source.Size) {
        const auto Extended = Writer.temporary(Source.Size);
        Writer.emit(NdOp::INT_ZEXT, Extended, {Value});
        Value = Extended;
      }
      if (Begin) {
        const auto Shifted = Writer.temporary(Source.Size);
        Writer.emit(NdOp::INT_LEFT, Shifted, {Value, scalar(Begin * 8)});
        const auto Joined = Writer.temporary(Source.Size);
        Writer.emit(NdOp::INT_OR, Joined, {Result, Shifted});
        Result = Joined;
      } else
        Result = Value;
      Begin = End;
    }
    return Result;
  }
};

// Optional source compaction only. Reserve the complete layout before changing
// any return, and keep the existing inline form when it cannot fit or the CFG
// is unsuitable. In particular a new block must never bind a dangling target.
std::optional<LowBlock> sharedReturnBlock(const LowFunc &Function,
                                          bool HasAlignmentGuard) {
  std::map<int, const LowBlock *> Blocks;
  std::map<va_t, int> Addresses;
  std::set<std::pair<int, int>> Successors, Predecessors;
  va_t End = 0;
  size_t Returns = 0;
  for (const auto &B : Function.Blocks) {
    if (B.Id < 0 || !Blocks.emplace(B.Id, &B).second ||
        !Addresses.emplace(B.StartAddr, B.Id).second)
      return std::nullopt;
    End = std::max(End, B.EndAddr);
    for (int Id : B.Succs)
      Successors.emplace(B.Id, Id);
    for (int Id : B.Preds)
      Predecessors.emplace(Id, B.Id);
    for (size_t I = 0; I != B.Ops.size(); ++I)
      if (B.Ops[I].Opcode == NdOp::RETURN) {
        if (I + 1 != B.Ops.size() || !B.Succs.empty() ||
            B.InstructionBoundaries.empty())
          return std::nullopt;
        const auto &Last = B.InstructionBoundaries.back();
        if (Last.Control != LowInstructionControl::Return ||
            Last.FirstOp + Last.OpCount != B.Ops.size())
          return std::nullopt;
        ++Returns;
      }
  }
  if (Returns < 2 || End >= InvalidVA - 2 || Successors != Predecessors)
    return std::nullopt;
  for (const auto &B : Function.Blocks) {
    for (int Id : B.Succs)
      if (!Blocks.count(Id))
        return std::nullopt;
    for (int Id : B.Preds)
      if (!Blocks.count(Id))
        return std::nullopt;
    for (const auto &Op : B.Ops)
      if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
        if (!Op.NumInputs || !Op.Inputs[0].isConst())
          return std::nullopt;
        const auto Target = Addresses.find(Op.Inputs[0].Offset);
        if (Target == Addresses.end() ||
            !Successors.count({B.Id, Target->second}))
          return std::nullopt;
      }
  }
  if (HasAlignmentGuard) {
    const auto &Entry = Function.Blocks.front();
    const uint64_t Span = Entry.EndAddr - Entry.StartAddr;
    // addEntryDomainGuard relocates the entry beyond the new maximum end
    // and reserves its reject block. Do not consume space that it needs.
    if (!Span || Span > InvalidVA - (End + 2) ||
        InvalidVA - (End + 2) - Span < 3 ||
        Function.Blocks.size() >
            static_cast<size_t>(std::numeric_limits<int>::max() - 3))
      return std::nullopt;
  }
  int Id = 0;
  while (Blocks.count(Id)) {
    if (Id == std::numeric_limits<int>::max())
      return std::nullopt;
    ++Id;
  }
  LowBlock Exit;
  Exit.Id = Id;
  Exit.StartAddr = End + 1;
  Exit.EndAddr = End + 2;
  return Exit;
}

llvm::Error
addEntryDomainGuard(LowFunc &Function, uint64_t Parameter, bool StateRegisters,
                    std::optional<InterpreterEntryAlignment> Alignment,
                    const SpecializationOptions *EntryDomain,
                    const SpecializationOptions *MXCSR) {
  // Move the predecessor-free original anchor out of the entry address. Its
  // operations still execute only on the accepted edge. Do not insert a
  // sticky check in the body: an invalid root must never reach guest memory.
  auto &Body = Function.Blocks.front();
  uint64_t Fresh = 0;
  for (const auto &B : Function.Blocks)
    Fresh = std::max(Fresh, B.EndAddr);
  const uint64_t Span = Body.EndAddr - Body.StartAddr;
  if (!Span || Fresh >= InvalidVA || Span > InvalidVA - Fresh ||
      InvalidVA - Fresh - Span < 3 ||
      Function.Blocks.size() >
          static_cast<size_t>(std::numeric_limits<int>::max() - 2))
    return invalid("machine source entry guard address space exhausted");
  ++Fresh;
  const uint64_t Delta = Fresh - Body.StartAddr;
  Body.StartAddr += Delta;
  Body.EndAddr += Delta;
  for (auto &Boundary : Body.InstructionBoundaries)
    Boundary.Address += Delta;
  for (auto &Op : Body.Ops)
    Op.Addr += Delta;
  const uint64_t RejectAddress = Body.EndAddr;
  std::map<int, int> IDs;
  for (size_t I = 0; I != Function.Blocks.size(); ++I)
    if (!IDs.emplace(Function.Blocks[I].Id, static_cast<int>(I + 2)).second)
      return invalid("machine source has duplicate block identities");
  for (auto &B : Function.Blocks) {
    B.Id = IDs.at(B.Id);
    for (auto *Edges : {&B.Preds, &B.Succs})
      for (auto &Id : *Edges) {
        const auto At = IDs.find(Id);
        if (At == IDs.end())
          return invalid("machine source has an unknown block identity");
        Id = At->second;
      }
  }
  Body.Preds = {0};
  const auto Finish = [](LowBlock &B, LowInstructionControl Control,
                         LowInstructionControlFlag Flags, uint64_t Target = 0) {
    LowInstructionBoundary Boundary;
    Boundary.Address = B.StartAddr;
    Boundary.Size = 1;
    Boundary.OpCount = B.Ops.size();
    Boundary.Control = Control;
    Boundary.ControlFlags = Flags;
    Boundary.Immediate = Target;
    B.InstructionBoundaries.push_back(Boundary);
    for (size_t I = 0; I != B.Ops.size(); ++I)
      B.Ops[I].Seq = static_cast<int>(I);
  };
  LowBlock Guard;
  Guard.Id = 0;
  Guard.StartAddr = Function.Entry;
  Guard.EndAddr = Function.Entry + 1;
  Guard.Succs = {1, 2};
  InstructionWriter Check{Guard.Ops, Guard.StartAddr, StateRegisters};
  if (!StateRegisters)
    Check.emit(NdOp::COPY, NdVar::reg(StatePointer, 8),
               {NdVar::reg(Parameter, 8)});
  const auto Root = Check.temporary();
  Check.load(Root, x86reg::RSP);
  NdVar Rejected = scalar(0, 1);
  const auto RejectIf = [&](NdOp Comparison, NdVar Left, NdVar Right) {
    const auto Bad = Check.temporary(1), Combined = Check.temporary(1);
    Check.emit(Comparison, Bad, {Left, Right});
    Check.emit(NdOp::BOOL_OR, Combined, {Rejected, Bad});
    Rejected = Combined;
  };
  if (MXCSR) {
    const auto Value = Check.temporary();
    Check.load(Value,
               offsetof(InterpreterMachineRegionChoiceStateX64V4, MXCSR));
    const auto Reserved = Check.temporary();
    Check.emit(NdOp::INT_AND, Reserved,
               {Value, scalar(~uint64_t(*MXCSR->X64MXCSRMask))});
    RejectIf(NdOp::INT_NOTEQUAL, Reserved, scalar(0));
  }
  if (Alignment) {
    const auto Low = Check.temporary();
    Check.emit(NdOp::INT_AND, Low, {Root, scalar(Alignment->Alignment - 1)});
    RejectIf(NdOp::INT_NOTEQUAL, Low, scalar(Alignment->Residue));
  }
  if (EntryDomain) {
    const auto Range = [&](NdVar Base, int64_t Begin, int64_t End) {
      const auto [Minimum, Maximum] =
          detail::nonwrappingFrameRootBounds(Begin, End);
      RejectIf(NdOp::INT_LESS, Base, scalar(Minimum));
      RejectIf(NdOp::INT_LESS, scalar(Maximum), Base);
      const auto First = Check.temporary(), Last = Check.temporary();
      Check.emit(NdOp::INT_ADD, First, {Base, scalar(uint64_t(Begin))});
      Check.emit(NdOp::INT_ADD, Last, {Base, scalar(uint64_t(End) - 1)});
      return std::pair{First, Last};
    };
    const auto &Frame = *EntryDomain->EntryFrameBounds;
    const auto [First, Last] = Range(Root, Frame.Begin, Frame.End);
    for (const auto &Excluded : Frame.ExcludedAddressRanges) {
      const auto BeforeEnd = Check.temporary(1);
      const auto AfterBegin = Check.temporary(1);
      Check.emit(NdOp::INT_LESS, BeforeEnd, {First, scalar(Excluded.End)});
      Check.emit(NdOp::INT_LESSEQUAL, AfterBegin,
                 {scalar(Excluded.Begin), Last});
      RejectIf(NdOp::BOOL_AND, BeforeEnd, AfterBegin);
    }
    for (const auto &Object : EntryDomain->EntryFrameExcludedObjects) {
      const auto ObjectRoot = Check.temporary();
      Check.load(ObjectRoot, Object.Register.Offset);
      const auto [ObjectFirst, ObjectLast] =
          Range(ObjectRoot, Object.Begin, Object.End);
      const auto ReachesFrame = Check.temporary(1);
      const auto ReachesObject = Check.temporary(1);
      Check.emit(NdOp::INT_LESSEQUAL, ReachesFrame, {First, ObjectLast});
      Check.emit(NdOp::INT_LESSEQUAL, ReachesObject, {ObjectFirst, Last});
      RejectIf(NdOp::BOOL_AND, ReachesFrame, ReachesObject);
    }
    for (const auto &Object : EntryDomain->EntryFrameLoadedObjects) {
      const auto ObjectRoot = Check.temporary();
      Check.emit(NdOp::LOAD, ObjectRoot, {scalar(Object.PointerAddress)});
      const auto [ObjectFirst, ObjectLast] =
          Range(ObjectRoot, Object.Begin, Object.End);
      const auto ReachesFrame = Check.temporary(1);
      const auto ReachesObject = Check.temporary(1);
      Check.emit(NdOp::INT_LESSEQUAL, ReachesFrame, {First, ObjectLast});
      Check.emit(NdOp::INT_LESSEQUAL, ReachesObject, {ObjectFirst, Last});
      RejectIf(NdOp::BOOL_AND, ReachesFrame, ReachesObject);
    }
  }
  Check.emit(NdOp::COND_BR, {}, {NdVar::cst(RejectAddress, 8), Rejected});
  Finish(Guard, LowInstructionControl::Branch,
         LowInstructionControlFlag::Branch |
             LowInstructionControlFlag::Conditional,
         RejectAddress);
  LowBlock Reject;
  Reject.Id = 1;
  Reject.StartAddr = RejectAddress;
  Reject.EndAddr = RejectAddress + 1;
  Reject.Preds = {0};
  InstructionWriter Exit{Reject.Ops, Reject.StartAddr, StateRegisters};
  if (!StateRegisters)
    Exit.emit(NdOp::COPY, NdVar::reg(x86reg::RAX, 8), {scalar(2)});
  Exit.emit(NdOp::RETURN, {},
            {StateRegisters ? scalar(2) : NdVar::reg(x86reg::RAX, 8)});
  Finish(Reject, LowInstructionControl::Return,
         LowInstructionControlFlag::Return);
  Function.Blocks.insert(Function.Blocks.begin(), std::move(Reject));
  Function.Blocks.insert(Function.Blocks.begin(), std::move(Guard));
  return llvm::Error::success();
}

llvm::Error rebuildSourcePredecessors(LowFunc &Function) {
  std::map<int, LowBlock *> Blocks;
  for (auto &Block : Function.Blocks) {
    if (!Blocks.emplace(Block.Id, &Block).second)
      return invalid("machine source has duplicate block identities");
    Block.Preds.clear();
  }
  for (const auto &Block : Function.Blocks)
    for (int Successor : Block.Succs) {
      const auto Found = Blocks.find(Successor);
      if (Found == Blocks.end())
        return invalid("machine source has an unknown block identity");
      Found->second->Preds.push_back(Block.Id);
    }
  return llvm::Error::success();
}

/// Compact generated fallthrough scaffolding after native-PC consumers have
/// finished. Instruction slices retain separate temporary lifetimes. Only
/// source control labels move; guest addresses and tape PCs remain literals.
llvm::Error compactChoiceSource(LowFunc &Function) {
  const size_t Count = Function.Blocks.size();
  llvm::DenseMap<int, size_t> Indices;
  Indices.reserve(Count);
  va_t Address = Function.Entry;
  for (size_t I = 0; I != Count; ++I) {
    Indices.try_emplace(Function.Blocks[I].Id, I);
    Address = std::min(Address, Function.Blocks[I].StartAddr);
  }
  std::vector<size_t> Next(Count, Count), GroupOf(Count, Count);
  std::vector<bool> HasPrevious(Count, false);
  for (size_t I = 0; I != Count; ++I) {
    const auto &Block = Function.Blocks[I];
    if (Block.Succs.size() != 1 || Block.InstructionBoundaries.back().Control !=
                                       LowInstructionControl::None)
      continue;
    const size_t J = Indices.at(Block.Succs.front());
    const auto &Successor = Function.Blocks[J];
    if (Successor.Preds.size() != 1 || Successor.StartAddr == Function.Entry ||
        Function.ModuleAnalysisRoots.contains(Successor.StartAddr) ||
        Function.OrdinaryModuleAnalysisRoots.contains(Successor.StartAddr))
      continue;
    Next[I] = J;
    HasPrevious[J] = true;
  }
  std::vector<std::vector<size_t>> Groups;
  Groups.reserve(Count);
  const auto Collect = [&](size_t Head) {
    if (GroupOf[Head] != Count)
      return;
    const size_t Group = Groups.size();
    Groups.emplace_back();
    for (size_t I = Head; I != Count && GroupOf[I] == Count; I = Next[I]) {
      GroupOf[I] = Group;
      Groups.back().push_back(I);
    }
  };
  for (size_t I = 0; I != Count; ++I)
    if (!HasPrevious[I])
      Collect(I);
  // A predecessor-free entry is first. Any remaining fallthrough cycle keeps
  // its final edge back to its own head, rather than disappearing in the walk.
  for (size_t I = 0; I != Count; ++I)
    Collect(I);
  if (Groups.size() == Count)
    return llvm::Error::success();

  llvm::DenseMap<va_t, va_t> Labels;
  Labels.reserve(Groups.size());
  std::vector<LowBlock> Blocks;
  Blocks.reserve(Groups.size());
  for (const auto &Group : Groups) {
    auto &Head = Function.Blocks[Group.front()];
    LowBlock Block;
    Block.Id = Head.Id;
    Block.StartAddr = Address;
    Labels.try_emplace(Head.StartAddr, Address);
    size_t Operations = 0, Instructions = 0;
    for (size_t I : Group) {
      Operations += Function.Blocks[I].Ops.size();
      Instructions += Function.Blocks[I].InstructionBoundaries.size();
    }
    if (Instructions > InvalidVA - Address)
      return invalid("machine choice source labels exhausted");
    Block.Ops.reserve(Operations);
    Block.InstructionBoundaries.reserve(Instructions);
    for (size_t I : Group) {
      auto &Part = Function.Blocks[I];
      for (auto Boundary : Part.InstructionBoundaries) {
        const size_t End = Boundary.FirstOp + Boundary.OpCount;
        const size_t Begin = Block.Ops.size();
        for (size_t OpIndex = Boundary.FirstOp; OpIndex != End; ++OpIndex) {
          auto Op = Part.Ops[OpIndex];
          Op.Addr = Address;
          Block.Ops.push_back(std::move(Op));
        }
        Boundary.Address = Address++;
        Boundary.Size = 1;
        Boundary.FirstOp = Begin;
        Block.InstructionBoundaries.push_back(Boundary);
      }
    }
    Block.EndAddr = Address;
    for (int Successor : Function.Blocks[Group.back()].Succs) {
      const auto &Target = Groups[GroupOf[Indices.at(Successor)]];
      Block.Succs.push_back(Function.Blocks[Target.front()].Id);
    }
    Blocks.push_back(std::move(Block));
  }
  for (auto &Block : Blocks) {
    for (auto &Boundary : Block.InstructionBoundaries)
      if (Boundary.Control == LowInstructionControl::Branch &&
          Boundary.Immediate)
        Boundary.Immediate = Labels.at(*Boundary.Immediate);
    for (auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR)
        Op.Inputs[0].Offset = Labels.at(Op.Inputs[0].Offset);
  }
  Function.Entry = Labels.at(Function.Entry);
  for (auto *Roots :
       {&Function.ModuleAnalysisRoots, &Function.OrdinaryModuleAnalysisRoots}) {
    std::set<va_t> Updated;
    for (va_t Root : *Roots) {
      const auto Found = Labels.find(Root);
      Updated.insert(Found == Labels.end() ? Root : Found->second);
    }
    *Roots = std::move(Updated);
  }
  Function.Blocks = std::move(Blocks);
  return rebuildSourcePredecessors(Function);
}

struct ArchitecturalChoiceSourceInstruction {
  va_t NativeAddress;
  std::vector<LowArchitecturalValue> Productions;
  std::optional<LowOp> PageGlobalWrite;
};

struct RuntimeSourcePlan {
  std::map<int, SpecializationScalarQuery> Queries;
  std::map<int, int> ChoiceGuards;
  std::map<int, ArchitecturalChoiceSourceInstruction> ChoiceBodies;
  std::optional<LowBlock> ChoiceExhausted;
  std::optional<LowBlock> ChoiceMismatch;
  std::optional<LowBlock> ControlRejected;
  int NextID = 0;
  va_t NextAddress = 0;

  llvm::Expected<int> identity() {
    if (NextID == std::numeric_limits<int>::max())
      return invalid("CPU-query source block identities exhausted");
    return NextID++;
  }

  llvm::Expected<LowBlock> block() {
    auto ID = identity();
    if (!ID)
      return ID.takeError();
    if (NextAddress >= InvalidVA - 1)
      return invalid("CPU-query source addresses exhausted");
    LowBlock Block;
    Block.Id = *ID;
    Block.StartAddr = NextAddress++;
    Block.EndAddr = NextAddress;
    return Block;
  }
};

/// Isolate complete runtime-input instructions before their checked source
/// transitions. Existing block entries and branch destinations keep identity.
llvm::Expected<RuntimeSourcePlan>
prepareRuntimeSource(LowFunc &Function, const MachineRegionSourcePlan *Region) {
  RuntimeSourcePlan Plan;
  for (const auto &Block : Function.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return invalid("machine source cannot wrap exceptional edges");
    if (Block.Id < 0 || Block.Id == std::numeric_limits<int>::max())
      return invalid("CPU-query source has an invalid block identity");
    Plan.NextID = std::max(Plan.NextID, Block.Id + 1);
    Plan.NextAddress = std::max(Plan.NextAddress, Block.EndAddr);
  }
  std::vector<LowBlock> Blocks;
  for (auto &Original : Function.Blocks) {
    std::vector<std::optional<SpecializationScalarQuery>> Queries;
    std::vector<std::vector<LowArchitecturalValue>> Choices;
    std::vector<std::optional<LowOp>> PageGlobalWrites;
    for (const auto &Boundary : Original.InstructionBoundaries) {
      const auto Ops = llvm::ArrayRef(Original.Ops)
                           .slice(Boundary.FirstOp, Boundary.OpCount);
      Queries.push_back(x64::describeCPUQuery(Ops));
      Choices.emplace_back();
      PageGlobalWrites.emplace_back();
      if (Region && Region->PageGlobal) {
        for (const auto &Op : Ops) {
          if (x64::pageglobal::describeOperation(Op) !=
              x64::pageglobal::Operation::Write)
            continue;
          if (&Op != &Ops.front() ||
              (!Op.Inputs[1].isConst() && !nativeRegister(Op.Inputs[1])) ||
              !x64::pageglobal::supportsOperation(Op, *Region->PageGlobal))
            return invalid("CR4 source requires an entry-state write operand");
          for (const auto &After : Ops.drop_front())
            if (!isLowArchitecturalValue(After))
              return invalid(
                  "CR4 source requires an isolated write instruction");
          PageGlobalWrites.back() = Op;
        }
      }
      for (const auto &Op : Ops)
        if (isLowArchitecturalValue(Op)) {
          const auto Choice = decodeLowArchitecturalValue(Op);
          if (!Region || !Region->ArchitecturalChoices || !Choice)
            return invalid("machine source has an invalid architectural value");
          Choices.back().push_back(*Choice);
        }
      if (PageGlobalWrites.back() && Choices.back().empty())
        return invalid("CR4 source requires instruction choice reservations");
      if (!Choices.back().empty()) {
        if (Queries.back() || Boundary.Control != LowInstructionControl::None ||
            Boundary.ControlFlags != LowInstructionControlFlag::None ||
            Boundary.Immediate || Region->Exits.contains(Boundary.Address))
          return invalid(
              "choice source requires an ordinary scalar instruction");
        for (const auto &Op : Ops)
          if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
              Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::BRANCH ||
              Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::INDIR_BR)
            return invalid("choice source cannot split instruction control");
      }
    }
    size_t First = 0;
    while (First != Queries.size()) {
      size_t End = First + 1;
      if (!Queries[First] && Choices[First].empty())
        while (End != Queries.size() && !Queries[End] && Choices[End].empty())
          ++End;
      LowBlock Part;
      if (!First)
        Part.Id = Original.Id;
      else {
        auto ID = Plan.identity();
        if (!ID)
          return ID.takeError();
        Part.Id = *ID;
        Blocks.back().Succs = {Part.Id};
      }
      const auto &BeginBoundary = Original.InstructionBoundaries[First];
      const auto &EndBoundary = Original.InstructionBoundaries[End - 1];
      Part.StartAddr = BeginBoundary.Address;
      Part.EndAddr = EndBoundary.Address + EndBoundary.Size;
      const size_t BeginOp = BeginBoundary.FirstOp;
      const size_t EndOp = EndBoundary.FirstOp + EndBoundary.OpCount;
      Part.Ops.assign(Original.Ops.begin() + BeginOp,
                      Original.Ops.begin() + EndOp);
      Part.InstructionBoundaries.assign(
          Original.InstructionBoundaries.begin() + First,
          Original.InstructionBoundaries.begin() + End);
      for (auto &Boundary : Part.InstructionBoundaries)
        Boundary.FirstOp -= BeginOp;
      if (End == Queries.size())
        Part.Succs = Original.Succs;
      if (Queries[First]) {
        if (Part.InstructionBoundaries.front().Control !=
                LowInstructionControl::None ||
            (End == Queries.size() && Part.Succs.size() != 1))
          return invalid("CPU-query source requires one ordinary successor");
        Plan.Queries.emplace(Part.Id, std::move(*Queries[First]));
      }
      if (!Choices[First].empty()) {
        if (End == Queries.size() && Part.Succs.size() != 1)
          return invalid("choice source requires one ordinary successor");
        const auto Native = Region->NativeAddresses.find(BeginBoundary.Address);
        if (Native == Region->NativeAddresses.end())
          return invalid("choice source lacks original instruction provenance");
        auto Body = Plan.block();
        if (!Body)
          return Body.takeError();
        Body->Ops = std::move(Part.Ops);
        Body->InstructionBoundaries = Part.InstructionBoundaries;
        Body->InstructionBoundaries.front().Address = Body->StartAddr;
        Body->InstructionBoundaries.front().Size = 1;
        for (auto &Op : Body->Ops)
          Op.Addr = Body->StartAddr;
        Body->Succs = std::move(Part.Succs);
        Part.Succs = {Body->Id};
        Plan.ChoiceGuards.emplace(Part.Id, Body->Id);
        Plan.ChoiceBodies.emplace(Body->Id,
                                  ArchitecturalChoiceSourceInstruction{
                                      Native->second, std::move(Choices[First]),
                                      PageGlobalWrites[First]});
        Blocks.push_back(std::move(Part));
        Blocks.push_back(std::move(*Body));
      } else
        Blocks.push_back(std::move(Part));
      First = End;
    }
  }
  Function.Blocks = std::move(Blocks);
  if (auto Error = rebuildSourcePredecessors(Function))
    return std::move(Error);
  return Plan;
}

void finishRuntimeSourceBlock(LowBlock &Block, LowInstructionControl Control,
                              bool Conditional = false, uint64_t Target = 0) {
  LowInstructionBoundary Boundary;
  Boundary.Address = Block.StartAddr;
  Boundary.Size = Block.EndAddr - Block.StartAddr;
  Boundary.OpCount = Block.Ops.size();
  Boundary.Control = Control;
  Boundary.ControlFlags = Control == LowInstructionControl::None
                              ? LowInstructionControlFlag::None
                          : Control == LowInstructionControl::Return
                              ? LowInstructionControlFlag::Return
                              : LowInstructionControlFlag::Branch;
  if (Conditional)
    Boundary.ControlFlags =
        Boundary.ControlFlags | LowInstructionControlFlag::Conditional;
  if (Control == LowInstructionControl::Branch)
    Boundary.Immediate = Target;
  Block.InstructionBoundaries = {Boundary};
  for (size_t I = 0; I != Block.Ops.size(); ++I) {
    Block.Ops[I].Addr = Boundary.Address;
    Block.Ops[I].Seq = static_cast<int>(I);
  }
}

NdVar readArchitecturalChoice(InstructionWriter &Writer, uint64_t Index,
                              uint64_t Field, uint16_t Size = 8) {
  const auto Address = Writer.temporary();
  Writer.emit(
      NdOp::INT_ADD, Address,
      {NdVar::reg(ChoiceAddress, 8),
       scalar(Index * sizeof(InterpreterArchitecturalChoiceX64V1) + Field)});
  const auto Value = Writer.temporary(Size);
  Writer.emit(NdOp::LOAD, Value, {Address});
  return Value;
}

llvm::Expected<LowBlock>
makeInstructionRejectedSource(RuntimeSourcePlan &Plan, uint64_t Status,
                              uint64_t &RemainingOperations) {
  auto Block = Plan.block();
  if (!Block)
    return Block.takeError();
  InstructionWriter Writer{Block->Ops, Block->StartAddr, false, true};
  Writer.store(offsetof(InterpreterMachineRegionStateX64V1, PC),
               NdVar::reg(ChoiceFailurePC, 8));
  Writer.store(offsetof(InterpreterMachineStateX64V1, RFlags),
               NdVar::reg(ChoiceFailureFlags, 8));
  Writer.store(offsetof(InterpreterMachineRegionStateX64V1, ExitKind),
               scalar(uint64_t(InterpreterMachineRegionExitX64V1::None)));
  Writer.emit(NdOp::COPY, NdVar::reg(ProfileStatus, 8), {scalar(Status)});
  Writer.leave(false);
  finishRuntimeSourceBlock(*Block, LowInstructionControl::Return);
  if (auto Error =
          consumeSourceOperations(RemainingOperations, Block->Ops.size()))
    return std::move(Error);
  return Block;
}

llvm::Error emitArchitecturalChoiceSource(
    LowBlock &Guard, const ArchitecturalChoiceSourceInstruction &Instruction,
    RuntimeSourcePlan &Plan, std::vector<LowBlock> &Additional,
    uint64_t Parameter, bool &Seeded, uint64_t &RemainingOperations,
    InterpreterMachineStateProfile Profile) {
  auto Match = Plan.block();
  if (!Match)
    return Match.takeError();
  if (!Plan.ChoiceExhausted) {
    auto Exhausted = makeInstructionRejectedSource(
        Plan, uint64_t(InterpreterMachineRegionChoiceStatusX64V1::Exhausted),
        RemainingOperations);
    if (!Exhausted)
      return Exhausted.takeError();
    auto Mismatch = makeInstructionRejectedSource(
        Plan, uint64_t(InterpreterMachineRegionChoiceStatusX64V1::Mismatch),
        RemainingOperations);
    if (!Mismatch)
      return Mismatch.takeError();
    Plan.ChoiceExhausted = std::move(*Exhausted);
    Plan.ChoiceMismatch = std::move(*Mismatch);
  }
  const auto &Exhausted = *Plan.ChoiceExhausted;
  const auto &Mismatch = *Plan.ChoiceMismatch;
  int Next = Guard.Succs.front();
  if (Instruction.PageGlobalWrite) {
    if (!Plan.ControlRejected) {
      auto Rejected = makeInstructionRejectedSource(
          Plan, uint64_t(InterpreterMachineRegionControlStatusX64V3::Rejected),
          RemainingOperations);
      if (!Rejected)
        return Rejected.takeError();
      Plan.ControlRejected = std::move(*Rejected);
    }
    auto Control = Plan.block();
    if (!Control)
      return Control.takeError();
    Control->Succs = {Plan.ControlRejected->Id, Next};
    InstructionWriter Check{Control->Ops, Control->StartAddr};
    auto Op = *Instruction.PageGlobalWrite;
    if (Op.Inputs[1].isReg()) {
      auto Input = Check.readRegister(Op.Inputs[1]);
      if (!Input)
        return Input.takeError();
      Op.Inputs[1] = *Input;
    }
    const auto Slot = Check.temporary();
    Check.load(Slot, offsetof(InterpreterMachineRegionChoiceStateX64V3, CR4));
    const auto Transition = x64::pageglobal::lowerScalarOperation(
        Op, Slot, [&](uint16_t Bytes) { return Check.temporary(Bytes); });
    if (!Transition || !Transition->Rejected)
      return invalid("CR4 source requires a checked write transition");
    // Evaluate only fresh scalar scratch here. The body commits the bank and
    // consumes the reservation after both guards have accepted the instruction.
    Control->Ops.insert(Control->Ops.end(), Transition->Ops.begin(),
                        Transition->Ops.end());
    Check.emit(NdOp::COND_BR, {},
               {NdVar::cst(Plan.ControlRejected->StartAddr, 8),
                *Transition->Rejected});
    finishRuntimeSourceBlock(*Control, LowInstructionControl::Branch, true,
                             Plan.ControlRejected->StartAddr);
    if (auto Error =
            consumeSourceOperations(RemainingOperations, Control->Ops.size()))
      return Error;
    Next = Control->Id;
    Additional.push_back(std::move(*Control));
  }
  Match->Succs = {Mismatch.Id, Next};
  Guard.Succs = {Exhausted.Id, Match->Id};
  Guard.Ops.clear();
  InstructionWriter Check{Guard.Ops, Guard.StartAddr, false, true};
  if (!Seeded) {
    Check.entry(Parameter, Profile);
    Seeded = true;
  }
  // Both rejection paths observe this instruction's entry state. Pack flags
  // before the shared join, as for the ordinary shared GPR exit.
  Check.emit(NdOp::COPY, NdVar::reg(ChoiceFailurePC, 8),
             {scalar(Instruction.NativeAddress)});
  Check.emit(NdOp::COPY, NdVar::reg(ChoiceFailureFlags, 8),
             {Check.packedFlags()});
  using State = InterpreterMachineRegionChoiceStateX64V1;
  using Record = InterpreterArchitecturalChoiceX64V1;
  Check.load(NdVar::reg(ChoiceIndex, 8), offsetof(State, ChoiceCursor));
  const auto Count = Check.temporary();
  Check.load(Count, offsetof(State, ChoiceCount));
  const auto BadCursor = Check.temporary(1);
  const auto Remaining = Check.temporary();
  const auto TooFew = Check.temporary(1);
  const auto Unavailable = Check.temporary(1);
  Check.emit(NdOp::INT_LESS, BadCursor, {Count, NdVar::reg(ChoiceIndex, 8)});
  Check.emit(NdOp::INT_SUB, Remaining, {Count, NdVar::reg(ChoiceIndex, 8)});
  Check.emit(NdOp::INT_LESS, TooFew,
             {Remaining, scalar(Instruction.Productions.size())});
  Check.emit(NdOp::BOOL_OR, Unavailable, {BadCursor, TooFew});
  Check.emit(NdOp::COND_BR, {},
             {NdVar::cst(Exhausted.StartAddr, 8), Unavailable});
  finishRuntimeSourceBlock(Guard, LowInstructionControl::Branch, true,
                           Exhausted.StartAddr);
  if (auto Error =
          consumeSourceOperations(RemainingOperations, Guard.Ops.size()))
    return Error;

  InstructionWriter Select{Match->Ops, Match->StartAddr};
  const auto Base = Select.temporary();
  Select.load(Base, offsetof(State, Choices));
  const auto Offset = Select.temporary();
  Select.emit(NdOp::INT_MULT, Offset,
              {NdVar::reg(ChoiceIndex, 8), scalar(sizeof(Record))});
  Select.emit(NdOp::INT_ADD, NdVar::reg(ChoiceAddress, 8), {Base, Offset});
  if (auto Error =
          consumeSourceOperations(RemainingOperations, Match->Ops.size()))
    return Error;
  NdVar Rejected = scalar(0, 1);
  const auto Compare = [&](NdVar Observed, uint64_t Expected) {
    const auto Bad = Select.temporary(1);
    const auto Combined = Select.temporary(1);
    Select.emit(NdOp::INT_NOTEQUAL, Bad, {Observed, scalar(Expected)});
    Select.emit(NdOp::BOOL_OR, Combined, {Rejected, Bad});
    Rejected = Combined;
  };
  for (size_t I = 0; I != Instruction.Productions.size(); ++I) {
    const auto First = Match->Ops.size();
    Compare(readArchitecturalChoice(Select, I, offsetof(Record, PC)),
            Instruction.NativeAddress);
    Compare(readArchitecturalChoice(Select, I, offsetof(Record, Ordinal)), I);
    const auto Bits = Instruction.Productions[I].BitCount;
    Compare(readArchitecturalChoice(Select, I, offsetof(Record, BitCount)),
            Bits);
    const auto Value =
        readArchitecturalChoice(Select, I, offsetof(Record, Value));
    const auto HighBits = Select.temporary();
    Select.emit(NdOp::INT_AND, HighBits,
                {Value, scalar(~(UINT64_MAX >> (64 - Bits)))});
    Compare(HighBits, 0);
    if (auto Error = consumeSourceOperations(RemainingOperations,
                                             Match->Ops.size() - First))
      return Error;
  }
  Select.emit(NdOp::COND_BR, {}, {NdVar::cst(Mismatch.StartAddr, 8), Rejected});
  if (auto Error = consumeSourceOperations(RemainingOperations, 1))
    return Error;
  finishRuntimeSourceBlock(*Match, LowInstructionControl::Branch, true,
                           Mismatch.StartAddr);
  Additional.push_back(std::move(*Match));
  return llvm::Error::success();
}

llvm::Error
emitCPUQuerySource(LowBlock &Guard, const SpecializationScalarQuery &Query,
                   RuntimeSourcePlan &Plan, std::vector<LowBlock> &Additional,
                   uint64_t Parameter, bool &Seeded, bool VectorState,
                   std::optional<va_t> RegionQueryAddress = std::nullopt,
                   InterpreterMachineStateProfile Profile =
                       InterpreterMachineStateProfile::UserX64NoFaultV1) {
  auto Match = Plan.block();
  if (!Match)
    return Match.takeError();
  auto Commit = Plan.block();
  if (!Commit)
    return Commit.takeError();
  auto Exhausted = Plan.block();
  if (!Exhausted)
    return Exhausted.takeError();
  auto Mismatch = Plan.block();
  if (!Mismatch)
    return Mismatch.takeError();
  Commit->Succs = Guard.Succs;
  Guard.Succs = {Exhausted->Id, Match->Id};
  Match->Succs = {Mismatch->Id, Commit->Id};
  Guard.Ops.clear();
  InstructionWriter Check{Guard.Ops, Guard.StartAddr, false, VectorState};
  if (!Seeded) {
    Check.entry(Parameter, Profile);
    Seeded = true;
  }
  for (unsigned I = 0; I != Query.Selectors.size(); ++I) {
    auto Value = Query.Selectors[I];
    if (Value.isReg()) {
      if (!nativeRegister(Value))
        return invalid("CPU-query source has an unsupported selector register");
      auto Remapped = Check.readRegister(Value);
      if (!Remapped)
        return Remapped.takeError();
      Value = *Remapped;
    } else if (Value.isTemp()) {
      if (auto Error = validateSourceTemporary(Value))
        return Error;
    } else
      Value = scalar(Value.Offset, Value.Size);
    Check.emit(NdOp::COPY, NdVar::reg(I ? QuerySubleaf : QueryLeaf, 4),
               {Value});
  }
  Check.load(NdVar::reg(QueryIndex, 8),
             offsetof(InterpreterMachineQueryStateX64V1, QueryCursor));
  const auto Count = Check.temporary();
  Check.load(Count, offsetof(InterpreterMachineQueryStateX64V1, QueryCount));
  const auto Unavailable = Check.temporary(1);
  Check.emit(NdOp::INT_LESSEQUAL, Unavailable,
             {Count, NdVar::reg(QueryIndex, 8)});
  Check.emit(NdOp::COND_BR, {},
             {NdVar::cst(Exhausted->StartAddr, 8), Unavailable});
  finishRuntimeSourceBlock(Guard, LowInstructionControl::Branch, true,
                           Exhausted->StartAddr);

  InstructionWriter Select{Match->Ops, Match->StartAddr};
  const auto Base = Select.temporary();
  Select.load(Base, offsetof(InterpreterMachineQueryStateX64V1, Queries));
  const auto Offset = Select.temporary();
  Select.emit(
      NdOp::INT_MULT, Offset,
      {NdVar::reg(QueryIndex, 8), scalar(sizeof(InterpreterCPUQueryX64V1))});
  Select.emit(NdOp::INT_ADD, NdVar::reg(QueryAddress, 8), {Base, Offset});
  const auto ReadWord = [](InstructionWriter &Writer, uint64_t Offset) {
    const auto Address = Writer.temporary();
    Writer.emit(NdOp::INT_ADD, Address,
                {NdVar::reg(QueryAddress, 8), scalar(Offset)});
    const auto Value = Writer.temporary(4);
    Writer.emit(NdOp::LOAD, Value, {Address});
    return Value;
  };
  const auto Leaf = ReadWord(Select, offsetof(InterpreterCPUQueryX64V1, Leaf));
  const auto Subleaf =
      ReadWord(Select, offsetof(InterpreterCPUQueryX64V1, Subleaf));
  const auto BadLeaf = Select.temporary(1);
  const auto BadSubleaf = Select.temporary(1);
  const auto Rejected = Select.temporary(1);
  Select.emit(NdOp::INT_NOTEQUAL, BadLeaf, {Leaf, NdVar::reg(QueryLeaf, 4)});
  Select.emit(NdOp::INT_NOTEQUAL, BadSubleaf,
              {Subleaf, NdVar::reg(QuerySubleaf, 4)});
  Select.emit(NdOp::BOOL_OR, Rejected, {BadLeaf, BadSubleaf});
  Select.emit(NdOp::COND_BR, {},
              {NdVar::cst(Mismatch->StartAddr, 8), Rejected});
  finishRuntimeSourceBlock(*Match, LowInstructionControl::Branch, true,
                           Mismatch->StartAddr);

  InstructionWriter Answers{Commit->Ops, Commit->StartAddr};
  const auto Registers = x64::cpuQueryResultRegisters();
  for (unsigned I = 0; I != std::size(Registers); ++I) {
    const auto Answer =
        ReadWord(Answers, offsetof(InterpreterCPUQueryX64V1, Answers) +
                              I * sizeof(uint32_t));
    Answers.emit(NdOp::INT_ZEXT, NdVar::reg(GuestBase + Registers[I], 8),
                 {Answer});
    for (const auto &Binding : Query.Bindings)
      if (Binding.Result == I && Binding.Destination.isTemp()) {
        if (auto Error = validateSourceTemporary(Binding.Destination))
          return Error;
        Answers.emit(NdOp::COPY, Binding.Destination, {Answer});
      }
  }
  const auto Next = Answers.temporary();
  Answers.emit(NdOp::INT_ADD, Next, {NdVar::reg(QueryIndex, 8), scalar(1)});
  Answers.store(offsetof(InterpreterMachineQueryStateX64V1, QueryCursor), Next);
  // A single-successor block needs no new native branch instruction. Its
  // synthetic boundary explicitly describes the ordinary source fallthrough.
  finishRuntimeSourceBlock(*Commit, LowInstructionControl::None);
  const auto Reject = [VectorState, RegionQueryAddress](LowBlock &Block,
                                                        uint64_t Status) {
    InstructionWriter Writer{Block.Ops, Block.StartAddr, false, VectorState};
    if (RegionQueryAddress) {
      Writer.store(offsetof(InterpreterMachineRegionStateX64V1, PC),
                   scalar(*RegionQueryAddress));
      Writer.store(offsetof(InterpreterMachineRegionStateX64V1, ExitKind),
                   scalar(uint64_t(InterpreterMachineRegionExitX64V1::None)));
    }
    Writer.emit(NdOp::COPY, NdVar::reg(ProfileStatus, 8), {scalar(Status)});
    Writer.leave();
    finishRuntimeSourceBlock(Block, LowInstructionControl::Return);
  };
  Reject(*Exhausted, 3);
  Reject(*Mismatch, 4);
  Additional.push_back(std::move(*Match));
  Additional.push_back(std::move(*Commit));
  Additional.push_back(std::move(*Exhausted));
  Additional.push_back(std::move(*Mismatch));
  return llvm::Error::success();
}

} // namespace

std::optional<InterpreterMachineSourceABIInfo>
interpreterMachineSourceABIInfo(InterpreterMachineSourceABIKind Kind) {
  switch (Kind) {
  case InterpreterMachineSourceABIKind::ScalarV1:
    return InterpreterMachineSourceABIInfo{
        "x64-machine-state-v1", sizeof(InterpreterMachineStateX64V1)};
  case InterpreterMachineSourceABIKind::QueriesV1:
    return InterpreterMachineSourceABIInfo{
        "x64-machine-query-state-v1",
        sizeof(InterpreterMachineQueryStateX64V1)};
  case InterpreterMachineSourceABIKind::QueriesXMMV2:
    return InterpreterMachineSourceABIInfo{
        "x64-machine-query-state-v2",
        sizeof(InterpreterMachineQueryStateX64V2)};
  }
  return std::nullopt;
}

llvm::Expected<SourceFunctionTypeHint>
x64ReturningCallEffectSourceABI(BinaryFormat SourceFormat) {
  if (SourceFormat != BinaryFormat::ELF && SourceFormat != BinaryFormat::COFF &&
      SourceFormat != BinaryFormat::MachO)
    return invalid("unsupported returning-call source ABI format");
  SourceFunctionTypeHint ABI;
  ABI.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  ABI.Architecture = Arch::X64;
  ABI.HasExplicitABI = true;
  ABI.ReturnType = NdType::makeVoid();
  const uint64_t Registers[] = {
      SourceFormat == BinaryFormat::COFF ? x86reg::RCX : x86reg::RDI,
      SourceFormat == BinaryFormat::COFF ? x86reg::RDX : x86reg::RSI,
      SourceFormat == BinaryFormat::COFF ? x86reg::R8 : x86reg::RDX};
  const char *Names[] = {"machine_state", "target", "original_call_pc"};
  for (unsigned I = 0; I != 3; ++I) {
    SourceParameterTypeHint Parameter;
    Parameter.Name = Names[I];
    Parameter.Type =
        I ? NdType::makeInt(8, false) : NdType::makePtr(NdType::makeVoid());
    Parameter.Location = {SourceABICarrierKind::IntegerRegister, Registers[I],
                          0, 8};
    ABI.Parameters.push_back(std::move(Parameter));
  }
  return ABI;
}

llvm::Error validateInterpreterMachineStateX64V1(
    const InterpreterMachineStateX64V1 &State) {
  if (!FlagProfile::validEntry(State.RFlags))
    return invalid("machine source requires canonical nonfaulting x64 "
                   "user-mode entry flags");
  return llvm::Error::success();
}

static llvm::Expected<InterpreterMachineSource>
buildMachineSource(const LowFunc &Residual, BinaryFormat SourceFormat,
                   InterpreterMachineStateProfile Profile, bool StateRegisters,
                   std::optional<InterpreterEntryAlignment> EntryAlignment,
                   InterpreterMachineStateLayout Layout,
                   bool CPUQueryTape = false, bool VectorState = false,
                   const MachineRegionSourcePlan *Region = nullptr) {
  const uint64_t OperationLimit = Region && Region->BoundOperations
                                      ? Region->MaxChoiceSourceOperations
                                      : UINT64_MAX;
  uint64_t RemainingOperations = OperationLimit;
  // Bound the input before copying the graph or collecting production lists.
  for (const auto &Block : Residual.Blocks)
    if (auto Error =
            consumeSourceOperations(RemainingOperations, Block.Ops.size()))
      return std::move(Error);
  RemainingOperations = OperationLimit;
  const bool HasReturningCall = std::any_of(
      Residual.Blocks.begin(), Residual.Blocks.end(), [](const auto &B) {
        return std::any_of(B.Ops.begin(), B.Ops.end(), isLowRawReturningCall);
      });
  if ((HasReturningCall && (!Region || !Region->ReturningCallEffect)) ||
      (hasLowRawEnvironmentRequirement(Residual) && !Region))
    return invalid(
        "raw environment requirement has no machine-source contract");
  for (const auto &Block : Residual.Blocks)
    for (const auto &Op : Block.Ops)
      if (isLowArchitecturalValue(Op) &&
          (!Region || !Region->ArchitecturalChoices))
        return invalid(
            "architectural values require a choice-source environment");
  if (Layout != InterpreterMachineStateLayout::InlineReturns &&
      Layout != InterpreterMachineStateLayout::SharedGPRExit)
    return invalid("unsupported interpreter machine-state layout");
  if (EntryAlignment && !EntryAlignment->valid())
    return invalid("invalid machine source entry alignment");
  if (Profile != InterpreterMachineStateProfile::UserX64NoFaultV1 &&
      !(Profile == InterpreterMachineStateProfile::KernelX64NoFaultV1 &&
        Region && (Region->PageGlobal || Region->MXCSR)))
    return invalid("unsupported interpreter machine-state profile");
  if (SourceFormat != BinaryFormat::ELF && SourceFormat != BinaryFormat::COFF &&
      SourceFormat != BinaryFormat::MachO)
    return invalid("unsupported interpreter machine-source ABI format");
  if (Residual.Blocks.empty() ||
      Residual.Blocks.front().StartAddr != Residual.Entry ||
      !Residual.Blocks.front().Preds.empty())
    return invalid("machine source requires one predecessor-free entry anchor");
  // Preds is descriptive metadata. Check actual successor edges and direct
  // transfers too: reentering the anchor would reload the source input state.
  for (const auto &B : Residual.Blocks) {
    if (B.hasSucc(Residual.Blocks.front().Id))
      return invalid("machine source entry anchor has a backedge");
    for (const auto &Op : B.Ops)
      if ((Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) &&
          Op.NumInputs && Op.Inputs[0].isConst() &&
          Op.Inputs[0].Offset == Residual.Entry)
        return invalid("machine source entry anchor has a backedge");
  }
  if (Residual.ExceptionMetadata || !Residual.JumpTables.empty())
    return invalid("machine source requires a complete ordinary residual CFG");
  if (auto Error = validateLowInstructionBoundaries(
          Residual, LowInstructionBoundaryRequirement::Required))
    return std::move(Error);
  for (const auto &Range : Residual.FunctionTemporaries)
    if (Range.Offset < ScratchEnd &&
        Range.Offset + Range.Bytes - 1 >= ScratchBase)
      return invalid("function temporary overlaps wrapper scratch");

  const uint64_t ParameterRegister =
      SourceFormat == BinaryFormat::COFF ? x86reg::RCX : x86reg::RDI;
  InterpreterMachineSource Result;
  if (StateRegisters) {
    // The analysis model needs only the executable graph and declared entry
    // roots. Do not copy unbounded diagnostic/provenance trees or strings.
    Result.Function.Entry = Residual.Entry;
    Result.Function.Blocks = Residual.Blocks;
    Result.Function.FunctionTemporaries = Residual.FunctionTemporaries;
    Result.Function.ModuleAnalysisRoots = Residual.ModuleAnalysisRoots;
    Result.Function.OrdinaryModuleAnalysisRoots =
        Residual.OrdinaryModuleAnalysisRoots;
  } else
    Result.Function = Residual;
  RuntimeSourcePlan Queries;
  if (CPUQueryTape) {
    auto Prepared = prepareRuntimeSource(Result.Function, Region);
    if (!Prepared)
      return Prepared.takeError();
    Queries = std::move(*Prepared);
  }
  auto SharedReturn =
      Layout == InterpreterMachineStateLayout::SharedGPRExit
          ? sharedReturnBlock(Result.Function, EntryAlignment.has_value())
          : std::nullopt;
  if (CPUQueryTape && SharedReturn) {
    if (SharedReturn->Id == std::numeric_limits<int>::max())
      return invalid("CPU-query source block identities exhausted");
    Queries.NextID = std::max(Queries.NextID, SharedReturn->Id + 1);
    Queries.NextAddress = std::max(Queries.NextAddress, SharedReturn->EndAddr);
  }
  std::vector<LowBlock> QueryBlocks;
  bool HasReturn = false;
  bool Seeded = false;
  std::set<va_t> ConsumedRegionExits;
  std::set<va_t> ConsumedReturningCalls;
  for (LowBlock &Block : Result.Function.Blocks) {
    if (!Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty())
      return invalid("machine source cannot wrap exceptional edges");
    if (const auto Guard = Queries.ChoiceGuards.find(Block.Id);
        Guard != Queries.ChoiceGuards.end()) {
      if (auto Error = emitArchitecturalChoiceSource(
              Block, Queries.ChoiceBodies.at(Guard->second), Queries,
              QueryBlocks, ParameterRegister, Seeded, RemainingOperations,
              Profile))
        return std::move(Error);
      continue;
    }
    if (const auto Query = Queries.Queries.find(Block.Id);
        Query != Queries.Queries.end()) {
      const size_t FirstAdditional = QueryBlocks.size();
      std::optional<va_t> QueryAddress;
      if (Region) {
        const auto Native = Region->NativeAddresses.find(Block.StartAddr);
        if (Native == Region->NativeAddresses.end())
          return invalid("region query lacks original instruction provenance");
        QueryAddress = Native->second;
      }
      if (auto Error = emitCPUQuerySource(
              Block, Query->second, Queries, QueryBlocks, ParameterRegister,
              Seeded, VectorState, QueryAddress, Profile))
        return std::move(Error);
      if (auto Error =
              consumeSourceOperations(RemainingOperations, Block.Ops.size()))
        return std::move(Error);
      for (size_t I = FirstAdditional; I != QueryBlocks.size(); ++I)
        if (auto Error = consumeSourceOperations(RemainingOperations,
                                                 QueryBlocks[I].Ops.size()))
          return std::move(Error);
      continue;
    }
    const auto Original = std::move(Block.Ops);
    Block.Ops.clear();
    const auto Choices = Queries.ChoiceBodies.find(Block.Id);
    size_t ChoiceOrdinal = 0;
    for (LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
      const size_t First = Block.Ops.size();
      InstructionWriter Writer{Block.Ops, Boundary.Address, StateRegisters,
                               VectorState};
      InstructionTemporaryBytes TemporaryBytes;
      if (!Seeded) {
        Writer.entry(ParameterRegister, Profile);
        Seeded = true;
      }
      for (uint64_t Index = Boundary.FirstOp;
           Index != Boundary.FirstOp + Boundary.OpCount; ++Index) {
        LowOp Op = Original[Index];
        const auto Choice = decodeLowArchitecturalValue(Op);
        if (isLowArchitecturalValue(Op) &&
            (!Choice || Choices == Queries.ChoiceBodies.end()))
          return invalid(
              "architectural value lacks a checked source reservation");
        // Only the checked region entry point can supply this plan. Its raw
        // receipt authenticated the unique marker and the entire source graph.
        if (Region && isLowRawEnvironmentRequirement(Op))
          continue;
        if (Region) {
          const auto Trap = Region->PendingTraps.find(Boundary.Address);
          if (Trap != Region->PendingTraps.end()) {
            // The raw owner already authenticated the original trap and its
            // exact retained span. Stop before it; do not model its exception
            // delivery or infer architectural preservation after the trap.
            if (Boundary.OpCount != 1 ||
                Boundary.Control != LowInstructionControl::Terminator ||
                &Boundary != &Block.InstructionBoundaries.back() ||
                Index + 1 != Original.size() || !Block.Succs.empty() ||
                !ConsumedRegionExits.insert(Boundary.Address).second)
              return invalid("machine region has an invalid pending trap span");
            Writer.store(offsetof(InterpreterMachineRegionStateX64V1, PC),
                         scalar(Trap->second));
            Writer.store(offsetof(InterpreterMachineRegionStateX64V1, ExitKind),
                         scalar(uint64_t(
                             InterpreterMachineRegionExitX64V1::TrapPending)));
            Writer.leave();
            Boundary.Control = LowInstructionControl::Return;
            Boundary.ControlFlags = LowInstructionControlFlag::Return;
            Boundary.TargetMode = LowInstructionTargetMode::Preserve;
            Boundary.Immediate.reset();
            HasReturn = true;
            continue;
          }
        }
        const bool Segmented =
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
        // Only an authenticated region can retain these transactions. Reuse
        // the raw owner's scalar shape; native emission owns their ordering.
        const bool Atomic =
            Region &&
            (Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_XCHG) &&
            symbolic::supportsAtomicWritePreservation(Op);
        if ((Op.MemoryOrdering != NdMemoryOrdering::None && !Atomic) ||
            (Segmented && (!Region || !Region->SegmentedMemory ||
                           !x64::supportsRuntimeMemoryOperation(
                               Op, *Region->SegmentedMemory))))
          return invalid(
              "machine source cannot wrap ordered or special memory");
        if (Segmented) {
          const auto Memory = lowMemoryOperands(Op);
          // The raw owner admits the environment. This source version only
          // represents ordinary scalar accesses with full-width offsets.
          if (Memory.Address->Size != 8 ||
              (Memory.AccessSize != 1 && Memory.AccessSize != 2 &&
               Memory.AccessSize != 4 && Memory.AccessSize != 8))
            return invalid("machine source requires scalar segmented memory "
                           "with a 64-bit offset");
        }
        const NdVar NativeOutput = Op.Output;
        bool CaptureTemporary = false;
        const bool PartialGPROutput =
            NativeOutput.isReg() && NativeOutput.Offset < 128 &&
            NativeOutput.Size && NativeOutput.Size < 8;
        if (PartialGPROutput && Op.Opcode == NdOp::SUBBYTES &&
            (Op.NumInputs != 2 || !Op.Inputs[1].isConst()))
          return invalid("machine source requires an exact GPR slice offset");
        const bool LowSliceView =
            Choice ||
            (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
             Op.Inputs[0].isReg() && Op.Inputs[1].isConst() &&
             isSameRegisterLowSlice(NativeOutput.Offset, NativeOutput.Size,
                                    Op.Inputs[0].Offset, Op.Inputs[0].Size,
                                    Op.Inputs[1].Offset));
        const auto Remap = [&](NdVar &Value, bool Input) -> llvm::Error {
          if (!Value.Size)
            return llvm::Error::success();
          if (Value.isReg()) {
            const auto Vector = VectorState ? xmmIndex(Value) : std::nullopt;
            if (!nativeRegister(Value) && !Vector)
              return invalid(
                  "machine source encountered an unsupported register");
            if (Input) {
              auto Read = Writer.readRegister(Value);
              if (!Read)
                return Read.takeError();
              Value = *Read;
            } else if (PartialGPROutput) {
              Value = Writer.temporary(Value.Size);
            } else if (Vector) {
              Value.Offset = GuestVectorBase + *Vector * 16;
            } else {
              Value.Offset += GuestBase;
            }
          } else if (Value.isTemp()) {
            if (auto Error = validateSourceTemporary(Value, VectorState))
              return Error;
            bool FunctionTemporary = false;
            if (!StateRegisters) {
              // Low-to-Med names temporary scalars by (offset, width). Byte
              // aliases have exact semantics in the raw-state proof model,
              // but cannot silently become independent source variables.
              const auto &Ranges = Residual.FunctionTemporaries;
              const auto It = std::lower_bound(
                  Ranges.begin(), Ranges.end(), Value.Offset,
                  [](const LowFunctionTemporary &Range, uint64_t Offset) {
                    return Range.Offset + Range.Bytes - 1 < Offset;
                  });
              if (It != Ranges.end() &&
                  Value.Offset + Value.Size - 1 >= It->Offset &&
                  (Value.Offset != It->Offset || Value.Size != It->Bytes))
                return invalid("machine source requires exact function "
                               "temporary operands, without byte aliases");
              FunctionTemporary =
                  It != Ranges.end() && Value.Offset == It->Offset;
            }
            if (VectorState && !FunctionTemporary) {
              if (Input) {
                auto Read = TemporaryBytes.read(Value, Writer);
                if (!Read)
                  return Read.takeError();
                Value = *Read;
              } else {
                Value = Writer.temporary(Value.Size);
                CaptureTemporary = true;
              }
            }
          } else if (!Value.isConst()) {
            return invalid("machine source requires scalar LowIR operands");
          }
          return llvm::Error::success();
        };
        if (auto Error = Remap(Op.Output, false))
          return std::move(Error);
        if (Op.NumInputs > std::size(Op.Inputs))
          return invalid("machine source has an invalid operation arity");
        for (unsigned Input = 0; Input != Op.NumInputs; ++Input) {
          // Machine-state values name the original guest mapping, not a
          // relocated source object. Drop image provenance at this ABI
          // boundary before either source backend can reinterpret the bits.
          // Direct CFG destinations retain their separate label identity.
          if (Op.Inputs[Input].isConst() &&
              !(Input == 0 &&
                (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR)))
            Op.Inputs[Input] =
                scalar(Op.Inputs[Input].Offset, Op.Inputs[Input].Size);
          if (auto Error = Remap(Op.Inputs[Input], true))
            return std::move(Error);
        }
        if (Segmented) {
          const auto Memory = lowMemoryOperands(Op);
          const auto Base = Writer.temporary();
          Writer.load(
              Base,
              Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS
                  ? offsetof(InterpreterMachineRegionChoiceStateX64V2, FSBase)
                  : offsetof(InterpreterMachineRegionChoiceStateX64V2, GSBase));
          const auto Linear = Writer.temporary();
          Writer.emit(NdOp::INT_ADD, Linear, {Base, *Memory.Address});
          // Normalize the optional legacy address-space operand as well.
          const auto Stored =
              Memory.StoredValue ? *Memory.StoredValue : NdVar{};
          std::fill(std::begin(Op.Inputs), std::end(Op.Inputs), NdVar{});
          Op.NumInputs = 0;
          Op.addInput(Linear);
          if (Op.Opcode == NdOp::STORE)
            Op.addInput(Stored);
          Op.MemoryAddressSpace = NdMemoryAddressSpace::Default;
        }
        switch (Op.Opcode) {
        case NdOp::CALL:
        case NdOp::INDIR_CALL:
          return invalid(
              "machine source requires resolved call-free control flow");
        case NdOp::INDIR_BR: {
          if (!Region)
            return invalid(
                "machine source requires resolved call-free control flow");
          const auto Exit = Region->Exits.find(Boundary.Address);
          if (Exit == Region->Exits.end() || Op.Output.Size ||
              Op.NumInputs != 1 || Op.Inputs[0].Size != 8 ||
              Index + 1 != Boundary.FirstOp + Boundary.OpCount ||
              !Block.Succs.empty() ||
              !ConsumedRegionExits.insert(Boundary.Address).second)
            return invalid("machine region has an unauthenticated exit span");
          Writer.store(offsetof(InterpreterMachineRegionStateX64V1, PC),
                       Op.Inputs[0]);
          Writer.store(offsetof(InterpreterMachineRegionStateX64V1, ExitKind),
                       scalar(uint64_t(Exit->second)));
          Writer.leave();
          Boundary.Control = LowInstructionControl::Return;
          Boundary.ControlFlags = LowInstructionControlFlag::Return;
          Boundary.TargetMode = LowInstructionTargetMode::Preserve;
          Boundary.Immediate.reset();
          HasReturn = true;
          break;
        }
        case NdOp::RETURN:
          if (Op.Output.Size || Op.NumInputs > 1 ||
              Index + 1 != Boundary.FirstOp + Boundary.OpCount)
            return invalid("machine source has a malformed return boundary");
          if (Region) {
            if (!Region->OuterReturns.contains(Boundary.Address) ||
                Boundary.Control != LowInstructionControl::Return ||
                Boundary.ControlFlags != LowInstructionControlFlag::Return ||
                Boundary.Immediate.value_or(0) != 0 || !Block.Succs.empty())
              return invalid(
                  "machine region has an unauthenticated outer return");
            const auto Target = Writer.temporary();
            const auto Stack = NdVar::reg(GuestBase + x86reg::RSP, 8);
            Writer.emit(NdOp::LOAD, Target, {Stack});
            Writer.emit(NdOp::INT_ADD, Stack, {Stack, scalar(8)});
            Writer.store(offsetof(InterpreterMachineRegionStateX64V1, PC),
                         Target);
            Writer.store(
                offsetof(InterpreterMachineRegionStateX64V1, ExitKind),
                scalar(uint64_t(InterpreterMachineRegionExitX64V1::Return)));
            Writer.leave();
            HasReturn = true;
            break;
          }
          if (SharedReturn) {
            // Preserve flag packing at each original return. Only the GPR
            // writeback is shared, so source cleanup need not expand a packed
            // flags expression across the newly introduced join.
            Writer.store(offsetof(InterpreterMachineStateX64V1, RFlags),
                         Writer.packedFlags());
            Writer.emit(NdOp::BRANCH, {},
                        {NdVar::cst(SharedReturn->StartAddr, 8)});
            Boundary.Control = LowInstructionControl::Branch;
            Boundary.ControlFlags = LowInstructionControlFlag::Branch;
            Boundary.TargetMode = LowInstructionTargetMode::Preserve;
            Boundary.Immediate = SharedReturn->StartAddr;
            Block.Succs = {SharedReturn->Id};
            SharedReturn->Preds.push_back(Block.Id);
          } else {
            Writer.leave();
          }
          HasReturn = true;
          break;
        case NdOp::INTRINSIC: {
          if (Region && Region->ReturningCallEffect &&
              isLowRawReturningCall(Op)) {
            const auto Call = Region->ReturningCalls.find(Boundary.Address);
            if (Call == Region->ReturningCalls.end() || Op.NumInputs != 6 ||
                Op.Inputs[5].Size != 8 ||
                Index + 1 != Boundary.FirstOp + Boundary.OpCount ||
                Boundary.Control != LowInstructionControl::None ||
                !ConsumedReturningCalls.insert(Boundary.Address).second)
              return invalid("machine region has an unauthenticated returning "
                             "call span");
            // The original CALL has already pushed its real return word.
            // Commit that exact pre-callee state, then let one explicit
            // source callback supply the declared physical call effect.
            const NdVar SavedPointer = Writer.temporary();
            const NdVar SavedStatus = Writer.temporary();
            Writer.emit(NdOp::COPY, SavedPointer,
                        {NdVar::reg(StatePointer, 8)});
            Writer.emit(NdOp::COPY, SavedStatus,
                        {NdVar::reg(ProfileStatus, 8)});
            Writer.writeback();
            const uint64_t StateArgument =
                SourceFormat == BinaryFormat::COFF ? x86reg::RCX : x86reg::RDI;
            const uint64_t TargetArgument =
                SourceFormat == BinaryFormat::COFF ? x86reg::RDX : x86reg::RSI;
            const uint64_t SiteArgument =
                SourceFormat == BinaryFormat::COFF ? x86reg::R8 : x86reg::RDX;
            Writer.emit(NdOp::COPY, NdVar::reg(StateArgument, 8),
                        {NdVar::reg(StatePointer, 8)});
            Writer.emit(NdOp::COPY, NdVar::reg(TargetArgument, 8),
                        {Op.Inputs[5]});
            Writer.emit(NdOp::COPY, NdVar::reg(SiteArgument, 8),
                        {scalar(Call->second)});
            Writer.emit(NdOp::CALL, {},
                        {scalar(kX64ReturningCallEffectSourceAddress)});
            Writer.emit(NdOp::COPY, NdVar::reg(StatePointer, 8),
                        {SavedPointer});
            Writer.emit(NdOp::COPY, NdVar::reg(ProfileStatus, 8),
                        {SavedStatus});
            Writer.loadState(Profile, true);
            Boundary.Control = LowInstructionControl::Call;
            Boundary.ControlFlags = LowInstructionControlFlag::Call;
            Boundary.Immediate = kX64ReturningCallEffectSourceAddress;
            break;
          }
          if (Region && (x64::streamstore::isOperation(Op) ||
                         x64::streamstore::isFence(Op))) {
            Block.Ops.push_back(Op);
            break;
          }
          if (Region && x64::readprefetch::isOperation(Op)) {
            // Only authenticated raw-region source retains these native
            // cache hints. Preserve their exact kind and remapped address.
            Block.Ops.push_back(Op);
            break;
          }
          if (Choice) {
            if (ChoiceOrdinal >= Choices->second.Productions.size())
              return invalid("architectural choice reservation is incomplete");
            const auto Value = readArchitecturalChoice(
                Writer, ChoiceOrdinal++,
                offsetof(InterpreterArchitecturalChoiceX64V1, Value),
                Op.Output.Size);
            const auto Updated = detail::lowerX64ArchitecturalBits(
                Writer, Op.Inputs[1], Op.Inputs[2], Value, Choice->BitOffset,
                Choice->BitCount);
            Writer.emit(NdOp::COPY, Op.Output, {Updated});
            break;
          }
          if (VectorState) {
            SpecializationOptions Options;
            Options.ExplicitMachineState = true;
            Options.NormalNonfaultingExecution = true;
            if (const auto Valid =
                    x64::alignment::constantValidity(Op, Options)) {
              if (!*Valid)
                return invalid(
                    "machine source constant address violates alignment");
              break;
            }
            if (Region && x64::alignment::supportsOperation(Op, Options)) {
              // Keep the exact dynamic guard. The ordinary C backends own
              // its fail-fast semantics; this source adapter neither erases
              // a memory precondition nor supplies exception continuation.
              Block.Ops.push_back(Op);
              break;
            }
          }
          if (Region && Region->MXCSR &&
              x64::mxcsr::supportsOperation(Op, *Region->MXCSR)) {
            const auto Slot = Writer.temporary(4);
            Writer.load(Slot, offsetof(InterpreterMachineRegionChoiceStateX64V4,
                                       MXCSR));
            auto Control = x64::mxcsr::lowerScalarOperation(
                Op, Slot, *Region->MXCSR->X64MXCSRMask,
                [&](uint16_t Size) { return Writer.temporary(Size); });
            if (!Control)
              return invalid("invalid MXCSR source transition");
            Block.Ops.insert(Block.Ops.end(), Control->Ops.begin(),
                             Control->Ops.end());
            if (Control->Rejected) {
              // The authenticated raw graph proves this predicate false in
              // its declared domain. Outside that domain, retain the old
              // state and mark the source result invalid before writeback.
              const auto Extended = Writer.temporary();
              Writer.emit(NdOp::INT_ZEXT, Extended, {*Control->Rejected});
              Writer.emit(NdOp::INT_OR, NdVar::reg(ProfileStatus, 8),
                          {NdVar::reg(ProfileStatus, 8), Extended});
            }
            if (Control->OutputState)
              Writer.store(
                  offsetof(InterpreterMachineRegionChoiceStateX64V4, MXCSR),
                  Control->OutputState->second);
            break;
          }
          if (Region && Region->PageGlobal &&
              x64::pageglobal::supportsOperation(Op, *Region->PageGlobal)) {
            const auto Slot = Writer.temporary();
            Writer.load(
                Slot, offsetof(InterpreterMachineRegionChoiceStateX64V3, CR4));
            auto Control = x64::pageglobal::lowerScalarOperation(
                Op, Slot,
                [&](uint16_t Size) { return Writer.temporary(Size); });
            if (!Control)
              return invalid("invalid CR4 source transition");
            if (Control->Rejected && (Choices == Queries.ChoiceBodies.end() ||
                                      !Choices->second.PageGlobalWrite))
              return invalid("CR4 source write has no instruction guard");
            Block.Ops.insert(Block.Ops.end(), Control->Ops.begin(),
                             Control->Ops.end());
            if (Control->OutputState)
              Writer.store(
                  offsetof(InterpreterMachineRegionChoiceStateX64V3, CR4),
                  Control->OutputState->second);
            break;
          }
          auto Transition = detail::lowerX64MachineFlags(
              Op, NdVar::reg(SystemFlags, 8),
              [&](uint16_t Size) { return Writer.temporary(Size); }, Profile);
          if (!Transition)
            return invalid(
                "machine source supports only canonical x64 flag intrinsics");
          if (Transition->Rejected) {
            if (Op.Inputs[1].isConst() &&
                (Op.Inputs[1].Offset &
                 FlagProfile::rejectedWriteMask(Profile)) != 0)
              return invalid(
                  "POPFQ image violates the nonfaulting source profile");
          }
          Block.Ops.insert(Block.Ops.end(), Transition->Ops.begin(),
                           Transition->Ops.end());
          if (Transition->Rejected) {
            const NdVar Extended = Writer.temporary();
            Writer.emit(NdOp::INT_ZEXT, Extended, {*Transition->Rejected});
            Writer.emit(NdOp::INT_OR, NdVar::reg(ProfileStatus, 8),
                        {NdVar::reg(ProfileStatus, 8), Extended});
          }
          break;
        }
        default:
          Block.Ops.push_back(Op);
          break;
        }
        // Remapped identities are deliberately outside the native register
        // banks. Materialize lane semantics before LowToMed, so its native
        // alias table is never asked to recognize synthetic AH/EAX/etc.
        if (PartialGPROutput)
          if (auto Error =
                  Writer.writeRegister(NativeOutput, Op.Output, LowSliceView))
            return std::move(Error);
        if (CaptureTemporary)
          TemporaryBytes.write(NativeOutput, Op.Output);
        if (Block.Ops.size() - First > RemainingOperations)
          return invalid("machine choice source operation budget exhausted");
      }
      if (Choices != Queries.ChoiceBodies.end()) {
        if (ChoiceOrdinal != Choices->second.Productions.size())
          return invalid("architectural choice reservation was not consumed");
        const auto Next = Writer.temporary();
        Writer.emit(NdOp::INT_ADD, Next,
                    {NdVar::reg(ChoiceIndex, 8), scalar(ChoiceOrdinal)});
        Writer.store(
            offsetof(InterpreterMachineRegionChoiceStateX64V1, ChoiceCursor),
            Next);
      }
      Boundary.FirstOp = First;
      Boundary.OpCount = Block.Ops.size() - First;
      if (auto Error =
              consumeSourceOperations(RemainingOperations, Boundary.OpCount))
        return std::move(Error);
      for (size_t Index = First; Index != Block.Ops.size(); ++Index)
        Block.Ops[Index].Seq = static_cast<int>(Index - First);
    }
  }
  if (!HasReturn)
    return invalid("machine source has no ordinary return boundary");
  if (Region && ConsumedRegionExits.size() != Region->Exits.size())
    return invalid("machine region did not consume every authenticated exit");
  if (Region && ConsumedReturningCalls.size() != Region->ReturningCalls.size())
    return invalid("machine region did not consume every returning call");
  if (SharedReturn) {
    InstructionWriter Writer{SharedReturn->Ops, SharedReturn->StartAddr,
                             StateRegisters, VectorState};
    Writer.leave(false);
    LowInstructionBoundary Boundary;
    Boundary.Address = SharedReturn->StartAddr;
    Boundary.Size = 1;
    Boundary.OpCount = SharedReturn->Ops.size();
    Boundary.Control = LowInstructionControl::Return;
    Boundary.ControlFlags = LowInstructionControlFlag::Return;
    SharedReturn->InstructionBoundaries.push_back(Boundary);
    for (size_t I = 0; I != SharedReturn->Ops.size(); ++I)
      SharedReturn->Ops[I].Seq = static_cast<int>(I);
    Result.Function.Blocks.push_back(std::move(*SharedReturn));
  }
  if (CPUQueryTape) {
    for (auto &Block : QueryBlocks)
      Result.Function.Blocks.push_back(std::move(Block));
    if (Queries.ChoiceExhausted) {
      Result.Function.Blocks.push_back(std::move(*Queries.ChoiceExhausted));
      Result.Function.Blocks.push_back(std::move(*Queries.ChoiceMismatch));
    }
    if (Queries.ControlRejected)
      Result.Function.Blocks.push_back(std::move(*Queries.ControlRejected));
    if (auto Error = rebuildSourcePredecessors(Result.Function))
      return std::move(Error);
  }
  if (Region && Region->ArchitecturalChoices)
    if (auto Error = compactChoiceSource(Result.Function))
      return std::move(Error);
  if (EntryAlignment || (Region && (Region->EntryDomain || Region->MXCSR)))
    if (auto Error = addEntryDomainGuard(Result.Function, ParameterRegister,
                                         StateRegisters, EntryAlignment,
                                         Region ? Region->EntryDomain : nullptr,
                                         Region ? Region->MXCSR : nullptr))
      return std::move(Error);
  // Include the entry domain wrapper and shared return epilogue.
  RemainingOperations = OperationLimit;
  for (const auto &Block : Result.Function.Blocks)
    if (auto Error =
            consumeSourceOperations(RemainingOperations, Block.Ops.size()))
      return std::move(Error);
  if (auto Error = validateLowInstructionBoundaries(
          Result.Function, LowInstructionBoundaryRequirement::Required))
    return std::move(Error);

  auto &ABI = Result.SourceABI;
  ABI.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  ABI.Architecture = Arch::X64;
  ABI.HasExplicitABI = true;
  ABI.ReturnType = NdType::makeInt(8, false);
  ABI.ReturnLocation = {SourceABICarrierKind::IntegerRegister, x86reg::RAX, 0,
                        8};
  SourceParameterTypeHint Parameter;
  Parameter.Name = Region && Region->ArchitecturalChoices
                       ? "machine_region_choice_state"
                   : Region       ? "machine_region_state"
                   : VectorState  ? "machine_query_vector_state"
                   : CPUQueryTape ? "machine_query_state"
                                  : "machine_state";
  Parameter.Type = NdType::makePtr(NdType::makeInt(1, false));
  Parameter.Location = {SourceABICarrierKind::IntegerRegister,
                        ParameterRegister, 0, 8};
  ABI.Parameters.push_back(std::move(Parameter));
  std::string Diagnostic;
  if (!validateSourceABI(ABI, Diagnostic))
    return invalid(Diagnostic);
  return Result;
}

llvm::Expected<InterpreterMachineRegionSource>
wrapInterpreterMachineRegionSourceX64(const SpecializationResult &Result,
                                      const SpecializationOptions &Expected,
                                      BinaryFormat SourceFormat) {
  return wrapInterpreterMachineRegionSourceX64(
      Result, Expected, InterpreterMachineRegionSourceOptions{}, SourceFormat);
}

static llvm::Expected<InterpreterMachineRegionSource> wrapMachineRegionSource(
    const SpecializationResult &Result, const SpecializationOptions &Expected,
    const InterpreterMachineRegionSourceOptions &SourceOptions,
    BinaryFormat SourceFormat, MachineRegionSourceVersion Version) {
  const bool SelectedV4 =
      Version == MachineRegionSourceVersion::ChoiceV4 &&
      Expected.UndefinedModel == SpecializationUndefinedModel::SelectedLowIR;
  const bool ArchitecturalChoices =
      Version != MachineRegionSourceVersion::Base && !SelectedV4;
  const bool PageGlobal = Version == MachineRegionSourceVersion::ChoiceV3;
  const bool MXCSR = Version == MachineRegionSourceVersion::ChoiceV4;
  const bool SegmentedMemory =
      Version == MachineRegionSourceVersion::ChoiceV2 || PageGlobal || MXCSR;
  const auto Model = ArchitecturalChoices
                         ? SpecializationUndefinedModel::FreshScalarV1
                         : SpecializationUndefinedModel::SelectedLowIR;
  if (Expected.X64MachineExits.empty() || Expected.UndefinedModel != Model ||
      Expected.X64FlagsProfile !=
          ((PageGlobal || MXCSR)
               ? InterpreterMachineStateProfile::KernelX64NoFaultV1
               : InterpreterMachineStateProfile::UserX64NoFaultV1) ||
      (!SegmentedMemory &&
       (Expected.X64SegmentedReads || Expected.X64SegmentedWrites)) ||
      Expected.X64LegacyGSState || Expected.X64CR8State ||
      Expected.X64CR4PGEState != PageGlobal ||
      Expected.X64MXCSRMask.has_value() != MXCSR ||
      (Expected.EntryReturnSlot && !MXCSR) ||
      !Expected.X64TerminalImports.empty() ||
      (SourceOptions.ReturningCallEffectV1 && !MXCSR) ||
      (!SourceOptions.ReturningCallEffectV1 &&
       (!Expected.X64ReturningCalls.empty() || !Result.ReturningCalls.empty())))
    return invalid("unsupported machine-region source environment");
  for (const auto &Exit : Expected.X64MachineExits)
    if (Exit.Kind == SpecializationX64MachineExitKind::Trap &&
        !SourceOptions.StopBeforeTraps)
      return invalid("machine-region source cannot supply trap continuation");
  if (auto Error = validateSpecializationRawEnvironment(Result, Expected))
    return std::move(Error);
  if (!Result.RawEnvironment ||
      (Result.ExternalExits.empty() && !Expected.EntryReturnSlot))
    return invalid("machine-region source requires authenticated exits");
  MachineRegionSourcePlan Plan;
  Plan.ArchitecturalChoices = ArchitecturalChoices;
  Plan.BoundOperations = Version != MachineRegionSourceVersion::Base;
  Plan.ReturningCallEffect = SourceOptions.ReturningCallEffectV1;
  if (!Expected.EntryFrameExcludedObjects.empty() ||
      !Expected.EntryFrameLoadedObjects.empty() ||
      (Expected.EntryFrameBounds &&
       !Expected.EntryFrameBounds->ExcludedAddressRanges.empty()))
    Plan.EntryDomain = &Expected;
  if (SegmentedMemory)
    Plan.SegmentedMemory = &Expected;
  if (PageGlobal)
    Plan.PageGlobal = &Expected;
  if (MXCSR)
    Plan.MXCSR = &Expected;
  Plan.MaxChoiceSourceOperations = SourceOptions.MaxChoiceSourceOperations;
  for (const auto &Origin : Result.Origins) {
    const auto [At, Inserted] = Plan.NativeAddresses.emplace(
        Origin.ResidualAddress, Origin.NativeInstruction.Address);
    if (!Inserted && At->second != Origin.NativeInstruction.Address)
      return invalid("machine region has conflicting original addresses");
    if (Expected.EntryReturnSlot &&
        Origin.NativeInstruction.Control == LowInstructionControl::Return &&
        Origin.NativeInstruction.ControlFlags ==
            LowInstructionControlFlag::Return &&
        Origin.NativeInstruction.Immediate.value_or(0) == 0)
      Plan.OuterReturns.insert(Origin.ResidualAddress);
  }
  if (SourceOptions.ReturningCallEffectV1) {
    for (const auto &Block : Result.Residual.Blocks)
      if (Block.StartAddr <= kX64ReturningCallEffectSourceAddress &&
          kX64ReturningCallEffectSourceAddress < Block.EndAddr)
        return invalid("returning-call source callee overlaps residual code");
    for (const auto &Call : Result.ReturningCalls)
      if (!Plan.ReturningCalls
               .emplace(Call.ResidualAddress, Call.Original.Origin.Address)
               .second)
        return invalid("duplicate returning-call source occurrence");
  }
  for (const auto &Exit : Result.ExternalExits) {
    if (!Exit.MachineExit)
      return invalid("machine-region source has a non-region exit");
    InterpreterMachineRegionExitX64V1 Kind;
    switch (Exit.MachineExit->Kind) {
    case SpecializationX64MachineExitKind::Call:
      Kind = InterpreterMachineRegionExitX64V1::Call;
      break;
    case SpecializationX64MachineExitKind::Jump:
      Kind = InterpreterMachineRegionExitX64V1::Jump;
      break;
    case SpecializationX64MachineExitKind::Return:
      Kind = InterpreterMachineRegionExitX64V1::Return;
      break;
    case SpecializationX64MachineExitKind::Trap:
      Kind = InterpreterMachineRegionExitX64V1::TrapPending;
      Plan.PendingTraps.emplace(Exit.ResidualAddress,
                                Exit.Original.Origin.Address);
      break;
    default:
      return invalid("unsupported machine-region source exit kind");
    }
    if (!Plan.Exits.emplace(Exit.ResidualAddress, Kind).second)
      return invalid("machine region has duplicate physical exits");
  }
  auto Source = buildMachineSource(
      Result.Residual, SourceFormat, *Expected.X64FlagsProfile, false,
      Expected.EntryFrameAlignment,
      InterpreterMachineStateLayout::InlineReturns, true, true, &Plan);
  if (!Source)
    return Source.takeError();
  InterpreterMachineRegionSource Wrapped{std::move(*Source),
                                         *Result.RawEnvironment};
  if (SourceOptions.ReturningCallEffectV1 && !Result.ReturningCalls.empty()) {
    auto ABI = x64ReturningCallEffectSourceABI(SourceFormat);
    if (!ABI)
      return ABI.takeError();
    Wrapped.ReturningCallEffectABI = std::move(*ABI);
    Wrapped.ReturningCalls = Result.ReturningCalls;
  }
  if (MXCSR) {
    Wrapped.StateABI = "x64-machine-region-choice-state-v4";
    Wrapped.StateBytes = sizeof(InterpreterMachineRegionChoiceStateX64V4);
  } else if (PageGlobal) {
    Wrapped.StateABI = "x64-machine-region-choice-state-v3";
    Wrapped.StateBytes = sizeof(InterpreterMachineRegionChoiceStateX64V3);
  } else if (SegmentedMemory) {
    Wrapped.StateABI = "x64-machine-region-choice-state-v2";
    Wrapped.StateBytes = sizeof(InterpreterMachineRegionChoiceStateX64V2);
  } else if (ArchitecturalChoices) {
    Wrapped.StateABI = "x64-machine-region-choice-state-v1";
    Wrapped.StateBytes = sizeof(InterpreterMachineRegionChoiceStateX64V1);
  }
  if (SelectedV4)
    Wrapped.StateABI += "-selected-lowir";
  if (Wrapped.ReturningCallEffectABI)
    Wrapped.StateABI += "-returning-call-effect-v1";
  return Wrapped;
}

llvm::Expected<InterpreterMachineRegionSource>
wrapInterpreterMachineRegionSourceX64(
    const SpecializationResult &Result, const SpecializationOptions &Expected,
    const InterpreterMachineRegionSourceOptions &SourceOptions,
    BinaryFormat SourceFormat) {
  return wrapMachineRegionSource(Result, Expected, SourceOptions, SourceFormat,
                                 MachineRegionSourceVersion::Base);
}

llvm::Expected<InterpreterMachineRegionSource>
wrapInterpreterMachineRegionChoiceSourceX64V1(
    const SpecializationResult &Result, const SpecializationOptions &Expected,
    const InterpreterMachineRegionSourceOptions &SourceOptions,
    BinaryFormat SourceFormat) {
  return wrapMachineRegionSource(Result, Expected, SourceOptions, SourceFormat,
                                 MachineRegionSourceVersion::ChoiceV1);
}

llvm::Expected<InterpreterMachineRegionSource>
wrapInterpreterMachineRegionChoiceSourceX64V2(
    const SpecializationResult &Result, const SpecializationOptions &Expected,
    const InterpreterMachineRegionSourceOptions &SourceOptions,
    BinaryFormat SourceFormat) {
  return wrapMachineRegionSource(Result, Expected, SourceOptions, SourceFormat,
                                 MachineRegionSourceVersion::ChoiceV2);
}

llvm::Expected<InterpreterMachineRegionSource>
wrapInterpreterMachineRegionChoiceSourceX64V3(
    const SpecializationResult &Result, const SpecializationOptions &Expected,
    const InterpreterMachineRegionSourceOptions &SourceOptions,
    BinaryFormat SourceFormat) {
  return wrapMachineRegionSource(Result, Expected, SourceOptions, SourceFormat,
                                 MachineRegionSourceVersion::ChoiceV3);
}

llvm::Expected<InterpreterMachineRegionSource>
wrapInterpreterMachineRegionChoiceSourceX64V4(
    const SpecializationResult &Result, const SpecializationOptions &Expected,
    const InterpreterMachineRegionSourceOptions &SourceOptions,
    BinaryFormat SourceFormat) {
  return wrapMachineRegionSource(Result, Expected, SourceOptions, SourceFormat,
                                 MachineRegionSourceVersion::ChoiceV4);
}

llvm::Expected<InterpreterMachineSource>
wrapInterpreterMachineStateX64(const LowFunc &Residual,
                               BinaryFormat SourceFormat,
                               InterpreterMachineStateProfile Profile) {
  return wrapInterpreterMachineStateX64(Residual, SourceFormat, Profile,
                                        std::nullopt);
}

llvm::Expected<InterpreterMachineStateModel>
modelInterpreterMachineStateX64(const LowFunc &Residual,
                                InterpreterMachineStateProfile Profile,
                                uint64_t MaxOperations) {
  return modelInterpreterMachineStateX64(Residual, Profile, MaxOperations,
                                         std::nullopt);
}

llvm::Expected<InterpreterMachineSource> wrapInterpreterMachineStateX64(
    const LowFunc &Residual, BinaryFormat SourceFormat,
    InterpreterMachineStateProfile Profile,
    std::optional<InterpreterEntryAlignment> EntryAlignment) {
  return wrapInterpreterMachineStateX64(
      Residual, SourceFormat, Profile, EntryAlignment,
      InterpreterMachineStateLayout::InlineReturns);
}

llvm::Expected<InterpreterMachineSource> wrapInterpreterMachineStateX64(
    const LowFunc &Residual, BinaryFormat SourceFormat,
    InterpreterMachineStateProfile Profile,
    std::optional<InterpreterEntryAlignment> EntryAlignment,
    InterpreterMachineStateLayout Layout) {
  return buildMachineSource(Residual, SourceFormat, Profile, false,
                            EntryAlignment, Layout);
}

llvm::Expected<InterpreterMachineSource> wrapInterpreterMachineQueryStateX64(
    const LowFunc &Residual, BinaryFormat SourceFormat,
    InterpreterMachineStateProfile Profile,
    std::optional<InterpreterEntryAlignment> EntryAlignment,
    InterpreterMachineStateLayout Layout) {
  return buildMachineSource(Residual, SourceFormat, Profile, false,
                            EntryAlignment, Layout, true);
}

llvm::Expected<InterpreterMachineSource> wrapInterpreterMachineQueryStateX64V2(
    const LowFunc &Residual, BinaryFormat SourceFormat,
    InterpreterMachineStateProfile Profile,
    std::optional<InterpreterEntryAlignment> EntryAlignment,
    InterpreterMachineStateLayout Layout) {
  return buildMachineSource(Residual, SourceFormat, Profile, false,
                            EntryAlignment, Layout, true, true);
}

llvm::Expected<InterpreterMachineSource> wrapInterpreterMachineSourceX64(
    const LowFunc &Residual, InterpreterMachineSourceABIKind Kind,
    BinaryFormat SourceFormat, InterpreterMachineStateProfile Profile,
    std::optional<InterpreterEntryAlignment> EntryAlignment,
    InterpreterMachineStateLayout Layout) {
  switch (Kind) {
  case InterpreterMachineSourceABIKind::ScalarV1:
    return wrapInterpreterMachineStateX64(Residual, SourceFormat, Profile,
                                          EntryAlignment, Layout);
  case InterpreterMachineSourceABIKind::QueriesV1:
    return wrapInterpreterMachineQueryStateX64(Residual, SourceFormat, Profile,
                                               EntryAlignment, Layout);
  case InterpreterMachineSourceABIKind::QueriesXMMV2:
    return wrapInterpreterMachineQueryStateX64V2(
        Residual, SourceFormat, Profile, EntryAlignment, Layout);
  }
  return invalid("unknown interpreter machine source ABI");
}

llvm::Expected<InterpreterMachineStateModel> modelInterpreterMachineStateX64(
    const LowFunc &Residual, InterpreterMachineStateProfile Profile,
    uint64_t MaxOperations,
    std::optional<InterpreterEntryAlignment> EntryAlignment) {
  return modelInterpreterMachineStateX64(
      Residual, Profile, MaxOperations, EntryAlignment,
      InterpreterMachineStateLayout::InlineReturns);
}

llvm::Expected<InterpreterMachineStateModel> modelInterpreterMachineStateX64(
    const LowFunc &Residual, InterpreterMachineStateProfile Profile,
    uint64_t MaxOperations,
    std::optional<InterpreterEntryAlignment> EntryAlignment,
    InterpreterMachineStateLayout Layout) {
  uint64_t Remaining = MaxOperations;
  const auto Charge = [&](uint64_t Count) {
    if (Count > Remaining)
      return false;
    Remaining -= Count;
    return true;
  };
  if (!Charge(Residual.Blocks.size()) ||
      !Charge(Residual.FunctionTemporaries.size()) ||
      !Charge(Residual.ModuleAnalysisRoots.size()) ||
      !Charge(Residual.OrdinaryModuleAnalysisRoots.size()))
    return invalid("machine-state model input budget exhausted");
  for (const auto &B : Residual.Blocks)
    if (!Charge(B.Ops.size()) || !Charge(B.InstructionBoundaries.size()) ||
        !Charge(B.Preds.size()) || !Charge(B.Succs.size()) ||
        !Charge(B.ExceptionalPreds.size()) ||
        !Charge(B.ExceptionalSuccs.size()))
      return invalid("machine-state model input budget exhausted");
  auto Generated = buildMachineSource(Residual, BinaryFormat::ELF, Profile,
                                      true, EntryAlignment, Layout);
  if (!Generated)
    return Generated.takeError();
  InterpreterMachineStateModel Result;
  Result.Function = std::move(Generated->Function);
  Remaining = MaxOperations;
  for (const auto &B : Result.Function.Blocks) {
    if (!Charge(B.Ops.size()))
      return invalid("machine-state model operation budget exhausted");
    for (const auto &Boundary : B.InstructionBoundaries) {
      LowInstructionUndefinedEffects Effects;
      Effects.Coverage = LowUndefinedCoverage::Complete;
      Effects.OpCount = Boundary.OpCount;
      Effects.OperationDigest =
          lowUndefinedOperationDigest(llvm::ArrayRef<LowOp>(B.Ops).slice(
              Boundary.FirstOp, Boundary.OpCount));
      Result.Instructions.push_back({B.Id, Boundary, std::move(Effects)});
    }
  }
  return Result;
}

} // namespace neverd::analysis
