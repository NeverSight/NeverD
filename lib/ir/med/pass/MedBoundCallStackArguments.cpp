//===- MedBoundCallStackArguments.cpp - Bound stack arguments -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedBoundCallStackArguments.h"

#include "../abi/MedABIPassDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedABIPass.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace neverd {
namespace {

/// An address as a stack pointer value plus a constant.
struct FrameSlot {
  MedVar Base;
  uint64_t Offset = 0;
};

/// A constant adjustment of a full-width address. Arithmetic is modular:
/// a negative displacement need not have been sign-extended to 64 bits.
std::optional<FrameSlot> addressStep(const MedOp &Op) {
  if (Op.NumInputs != 2 ||
      (Op.Inputs[0].Kind != MedVar::Reg && Op.Inputs[0].Kind != MedVar::Temp) ||
      !Op.Inputs[1].isConst() || Op.Output.Size != Op.Inputs[0].Size ||
      (Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB))
    return std::nullopt;
  const uint64_t Delta = Op.Inputs[1].ConstVal;
  return FrameSlot{Op.Inputs[0], Op.Opcode == NdOp::INT_ADD ? Delta : -Delta};
}

bool nativeSP(const MedVar &Base) {
  if (Base.Kind != MedVar::Reg || Base.TheArch == Arch::Unknown)
    return false;
  const auto &TRI = getTargetRegInfo(Base.TheArch);
  return TRI.PointerSize == Base.Size && TRI.isStackPointer(Base.RegOff);
}

/// Propagation can replace SP by a temporary holding the last adjustment
/// (e.g. a pop after a get-PC call). Resolve just that unique SSA step.
/// The earlier block supplies no evidence about stores or memory contents.
std::optional<FrameSlot> slotBase(FrameSlot Slot,
                                  MedDefSiteIndex &Definitions) {
  if (Slot.Base.Kind == MedVar::Reg)
    return Slot;
  if (Slot.Base.Kind != MedVar::Temp)
    return std::nullopt;
  const auto *Def = Definitions.find(Slot.Base).Op;
  if (!Def || Def->Output.Size != Slot.Base.Size)
    return std::nullopt;
  auto Adjustment = addressStep(*Def);
  if (!Adjustment || !nativeSP(Adjustment->Base))
    return std::nullopt;
  Adjustment->Offset += Slot.Offset;
  return Adjustment;
}

/// The operation of \p Block before \p End that defines \p Value.
std::optional<size_t> definitionBefore(const MedBlock &Block, size_t End,
                                       const MedVar &Value) {
  if (Value.isConst())
    return std::nullopt;
  for (size_t I = End; I-- > 0;)
    if (Block.Ops[I].Output == Value)
      return I;
  return std::nullopt;
}

/// \p Address, which an operation of \p Block before \p End reads, as a
/// register plus a constant, where that block computes it so.
std::optional<FrameSlot> frameSlot(const MedBlock &Block, size_t End,
                                   const MedVar &Address,
                                   MedDefSiteIndex &Definitions,
                                   BoundStackStores Stores) {
  const bool Same = Stores == BoundStackStores::SameStackPointer;
  if (Address.Kind == MedVar::Reg)
    return FrameSlot{Address, 0};
  const auto Def = definitionBefore(Block, End, Address);
  if (!Def)
    return Same ? std::nullopt : slotBase({Address, 0}, Definitions);
  const MedOp &Op = Block.Ops[*Def];
  // The SSA key alone also matches a narrower view of the result.
  if (Op.Output.Size != Address.Size)
    return std::nullopt;
  if (auto Step = addressStep(Op)) {
    if (Same)
      return Step->Base.Kind == MedVar::Reg ? Step : std::nullopt;
    return slotBase(*Step, Definitions);
  }
  if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
      Op.Inputs[0].Kind == MedVar::Reg && Op.Output.Size == Op.Inputs[0].Size)
    return FrameSlot{Op.Inputs[0], 0};
  // A lifted store can carry its address in 64 bits while the bound
  // argument load uses the native 32-bit address. Strip just that final
  // widening, not a view of a wider SP or arithmetic in the wider type.
  if (!Same && Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
      Address.Size == 8 && Op.Inputs[0].Size == 4) {
    auto Slot = frameSlot(Block, *Def, Op.Inputs[0], Definitions, Stores);
    if (Slot && nativeSP(Slot->Base))
      return Slot;
  }
  return std::nullopt;
}

bool plainMemoryAccess(const MedOp &Op) {
  return Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
}

/// Whether \p Op may change memory a later load reads.
bool mayWriteMemory(const MedOp &Op) {
  switch (Op.Opcode) {
  case NdOp::STORE:
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG:
    return true;
  case NdOp::INTRINSIC:
    return !Op.NumInputs || !Op.Inputs[0].isConst() ||
           (!preservesCallSetup(
                static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
            !isArmBitReverseValue(Op));
  default:
    return !plainMemoryAccess(Op);
  }
}

/// The value the block stored last in the slot that the LOAD at \p At of
/// \p Block reads, where nothing between them may change it.
std::optional<MedVar>
storedValue(const MedBlock &Block, size_t At, MedDefSiteIndex &Definitions,
            llvm::function_ref<bool(size_t)> CallPreserves = nullptr,
            BoundStackStores Stores = BoundStackStores::Proven) {
  const MedOp &Load = Block.Ops[At];
  if (Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
      !plainMemoryAccess(Load) || !Load.Output.Size)
    return std::nullopt;
  auto Slot = frameSlot(Block, At, Load.Inputs[0], Definitions, Stores);
  if (!Slot || (Slot->Base.Size != 4 && Slot->Base.Size != 8))
    return std::nullopt;
  const uint64_t Mask = Slot->Base.Size == 4 ? UINT32_MAX : UINT64_MAX;
  const uint64_t Bytes = Load.Output.Size;
  for (size_t I = At; I-- > 0;) {
    const MedOp &Op = Block.Ops[I];
    if (Op.Opcode == NdOp::STORE) {
      if (Op.NumInputs != 2 || !plainMemoryAccess(Op))
        return std::nullopt;
      const auto Stored =
          frameSlot(Block, I, Op.Inputs[0], Definitions, Stores);
      if (!Stored || Stored->Base != Slot->Base ||
          Stored->Base.Size != Slot->Base.Size)
        return std::nullopt;
      const uint64_t StoredBytes = Op.Inputs[1].Size;
      if (!StoredBytes)
        return std::nullopt;
      const uint64_t FromStore = (Slot->Offset - Stored->Offset) & Mask;
      if (!FromStore && StoredBytes == Bytes)
        return Op.Inputs[1];
      // Neither first byte is inside the other access, even across wrap.
      if (FromStore >= StoredBytes &&
          ((Stored->Offset - Slot->Offset) & Mask) >= Bytes)
        continue;
      return std::nullopt;
    }
    if (mayWriteMemory(Op) &&
        !((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          CallPreserves && CallPreserves(I)))
      return std::nullopt;
    if (Op.Output == Slot->Base) {
      // Walk back over a push only at the exact definition of this SP.
      // An unknown adjustment, reload or partial write ends the proof.
      auto Step = addressStep(Op);
      if (Stores == BoundStackStores::SameStackPointer || !Step ||
          Step->Base.Kind != MedVar::Reg || Op.Output.Size != Slot->Base.Size)
        return std::nullopt;
      Slot->Offset += Step->Offset;
      Slot->Base = Step->Base;
    }
  }
  return std::nullopt;
}

} // namespace

bool forwardBoundCallStackArguments(MedFunc &Func, BoundStackStores Stores) {
  if (Func.SkippedSSA)
    return false;
  MedDefSiteIndex Definitions(Func);
  bool Changed = false;
  for (MedBlock &Block : Func.Blocks)
    for (size_t C = 0; C < Block.Ops.size(); ++C) {
      MedOp &Call = Block.Ops[C];
      if (Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL)
        continue;
      // A formatted call's stack operands are the loads made for it at the
      // call (LowToMedConverter::bindFormattedCall).
      if (Call.ExactArguments && !Call.IntegerCallSignature &&
          Stores == BoundStackStores::Proven) {
        for (unsigned I = 1; I < Call.NumInputs; ++I) {
          MedVar &Operand = Call.Inputs[I];
          const auto Load = definitionBefore(Block, C, Operand);
          if (!Load || Block.Ops[*Load].Opcode != NdOp::LOAD ||
              Block.Ops[*Load].Addr != Call.Addr)
            continue;
          if (const auto Value =
                  storedValue(Block, *Load, Definitions, nullptr, Stores)) {
            Operand = *Value;
            Changed = true;
          }
        }
        continue;
      }
      if (!Call.IntegerCallSignature)
        continue;
      const auto &Parameters = Call.IntegerCallSignature->Parameters;
      if (Call.NumInputs != Parameters.size() + 1 ||
          Call.Inputs.size() < Call.NumInputs)
        continue;
      for (size_t P = 0; P < Parameters.size(); ++P) {
        if (Parameters[P].Kind != SourceABICarrierKind::Stack)
          continue;
        MedVar &Operand = Call.Inputs[P + 1];
        const auto Load = definitionBefore(Block, C, Operand);
        if (!Load)
          continue;
        if (const auto Value =
                storedValue(Block, *Load, Definitions, nullptr, Stores)) {
          Operand = *Value;
          Changed = true;
        }
      }
    }
  return Changed;
}

void recoverSpilledTransferCounts(MedFunc &Func, const BinaryImage &Image,
                                  const std::set<va_t> &UserPrototypes) {
  if (Func.CallInfos.empty() || Func.SkippedSSA || Func.AnalystStackFrame ||
      Func.FrameSize <= 0 || Func.EntryKind != StackEntryKind::Call ||
      Func.IsVariadic || Func.RegistrationStates ||
      (Func.ExceptionMetadata &&
       (Func.ExceptionMetadata->Personality != ExceptionPersonality::None ||
        Func.ExceptionMetadata->ParseStatus != ExceptionParseStatus::Complete)))
    return;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Layout = TRI.sourceIntegerArgumentLayout(Image.abiFormat());
  const auto Word = TRI.PointerSize;
  if (Layout.Registers.empty() || Layout.SlotBytes != Word ||
      Layout.CallStackBase || TRI.addressRegisterBytes() != Word)
    return;
  const auto Transfer = [&](const MedCallInfo &C) {
    return C.ArgumentsFromPrototype && !C.SourceCallHint &&
           C.VarArgFixedCount < 0 && C.StackArgumentOffsets.empty() &&
           C.Args.size() <= Layout.Registers.size() &&
           !UserPrototypes.count(C.TargetAddr) &&
           importBytePointerCount(Image, C.TargetAddr, C.Args.size()) &&
           C.Args.front().Size == Word && C.Args.back().Size == Word;
  };
  llvm::DenseMap<std::pair<int, int>, MedCallInfo *> Calls;
  bool HasReload = false;
  for (auto &C : Func.CallInfos) {
    if (!Transfer(C))
      continue;
    if (!Calls.try_emplace(std::pair{C.BlockId, C.OpIdx}, &C).second)
      return;
    HasReload |= !C.Args.back().isConst();
  }
  if (!HasReload)
    return;

  // An integer header call binds its operands before ABI recovery.
  // HighIR reads the operation and LLVM checks the matching call record.
  // Never repair a disagreement by silently favoring one of them.
  const auto Bound = [&](const MedBlock &Block, size_t I) -> MedCallInfo * {
    const auto &Op = Block.Ops[I];
    if (!hasBoundIntegerCallArguments(Op))
      return nullptr;
    const auto It = Calls.find({Block.Id, static_cast<int>(I)});
    if (It == Calls.end() || It->second->Args.size() + 1 != Op.NumInputs)
      return nullptr;
    const auto &Parameters = Op.IntegerCallSignature->Parameters;
    if (Parameters.back().Kind != SourceABICarrierKind::IntegerRegister ||
        Parameters.front().Bytes != Word || Parameters.back().Bytes != Word ||
        !std::equal(It->second->Args.begin(), It->second->Args.end(),
                    Op.Inputs.begin() + 1,
                    [](const MedVar &A, const MedVar &B) {
                      return A == B && A.Size == B.Size;
                    }))
      return nullptr;
    return It->second;
  };
  size_t Remaining = limits::ir::kSourceFrameBorrowWork;
  const auto Stacks = sourceCallStackPointers(Func, Image.Arch, Remaining);
  MedDefSiteIndex Sites(Func);
  const auto Offset = [&](const MedVar &V) {
    return Sites.entryStackOffset(V, Image.Arch, Image.abiFormat(),
                                  Func.EntryKind);
  };
  for (auto &Block : Func.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      continue;
    for (auto [Index, Op] : llvm::enumerate(Block.Ops)) {
      auto *Call = Bound(Block, Index);
      if (!Call || Call->Args.back().isConst() || Index > Remaining)
        continue;
      Remaining -= Index;
      auto &Count = Call->Args.back();
      auto Site = Sites.find(Count);
      while (Site.Op && Site.Block == &Block && Site.Op->Opcode == NdOp::COPY &&
             Site.Op->NumInputs == 1 && Site.Op->Output.Size == Word &&
             Site.Op->Inputs[0].Size == Word && Remaining) {
        --Remaining;
        Site = Sites.find(Site.Op->Inputs[0]);
      }
      if (!Site.Op || Site.Block != &Block || Site.Op->Opcode != NdOp::LOAD ||
          Site.Op->NumInputs != 1 || Site.Op->Output.Size != Word)
        continue;
      const auto I = static_cast<size_t>(Site.Op - Block.Ops.data());
      if (I >= Index)
        continue;
      const auto At = Offset(Site.Op->Inputs[0]);
      if (!At || *At < -Func.FrameSize || *At > -int64_t(Word))
        continue;
      // Only a known byte transfer has a bounded destination. Its source
      // can read the spill, but cannot modify it. The callee also owns
      // everything below its SP; these layouts have no home slots.
      const auto Preserves = [&](size_t Earlier) {
        const auto *Other = Bound(Block, Earlier);
        const auto Pointer = Stacks.find(&Block.Ops[Earlier]);
        if (!Other || Pointer == Stacks.end())
          return false;
        const auto &Args = Other->Args;
        const auto &Length = Args.back();
        if (!Length.isConst() || !Length.ConstVal)
          return false;
        const auto SP = Offset(Pointer->second);
        const auto Dest = Offset(Args.front());
        return SP && *SP >= -Func.FrameSize && *SP <= *At && Dest &&
               *Dest >= *SP && *Dest < 0 &&
               Length.ConstVal <= uint64_t(-*Dest) &&
               (*Dest >= *At + Word ||
                (*Dest < *At && Length.ConstVal <= uint64_t(*At - *Dest)));
      };
      if (auto V = storedValue(Block, I, Sites, Preserves);
          V && V->isConst() && V->ConstVal &&
          !isAddressProvenance(V->Provenance))
        Op.Inputs[Op.NumInputs - 1] = Count = *V;
    }
  }
}

} // namespace neverd
