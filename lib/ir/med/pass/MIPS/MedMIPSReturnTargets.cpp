//===- MedMIPSReturnTargets.cpp - Exact entry link identity --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind source return targets to captured incoming RA through complete SSA.
//===----------------------------------------------------------------------===//

#include "../../../../safety/StackSlotFlow.h"
#include "../../MedMemoryGuard.h"
#include "../../abi/MedABIPassDetail.h"
#include "../MedEntryStackOffsets.h"
#include "MedMIPSAllocatedResult.h"
#include "MedMIPSGuardedCalls.h"
#include "MedMIPSRecordFrame.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/DirectTailCall.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MIPS/MIPSReturnTargets.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/MIPS/MIPSRegs.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <tuple>

namespace neverd {

namespace {

/// Incoming loop edges can assume the previous value of a header PHI only
/// when every path to their predecessor has already visited the header.
std::set<int> loopPredecessors(const MedFunc &F, const MedBlock &Header,
                               size_t &Remaining) {
  if (F.Blocks.size() > Remaining)
    return {};
  Remaining -= F.Blocks.size();
  enum : unsigned { FromEntry = 1, FromHeader = 2 };
  std::vector<unsigned> Reached(F.Blocks.size());
  llvm::SmallVector<int, 8> Work;
  auto visit = [&](int Id, unsigned Paths) {
    if ((Reached[Id] | Paths) != Reached[Id]) {
      Reached[Id] |= Paths;
      Work.push_back(Id);
    }
  };
  visit(0, FromEntry);
  visit(Header.Id, FromHeader);
  while (!Work.empty()) {
    const int Id = Work.pop_back_val();
    const auto &Block = F.Blocks[Id];
    if (Block.Id != Id || Remaining < 1 + Block.Succs.size())
      return {};
    Remaining -= 1 + Block.Succs.size();
    for (int Succ : Block.Succs) {
      if (Succ < 0 || size_t(Succ) >= F.Blocks.size())
        return {};
      if (Succ != Header.Id)
        visit(Succ, Reached[Id]);
    }
  }
  std::set<int> Back;
  for (int Pred : Header.Preds) {
    if (Pred < 0 || size_t(Pred) >= Reached.size() || !Reached[Pred])
      return {};
    if (Reached[Pred] == FromHeader)
      Back.insert(Pred);
  }
  return Back.size() != Header.Preds.size() ? Back : std::set<int>{};
}

// Entry evidence describes only integer registers of this exact native
// transfer. It says nothing about the following call, even in the same block.
uint32_t unreadGPRs(const MedOp &Op, const MIPSReturnFrameFacts *Frames,
                    unsigned Registers) {
  if (!Frames || !Frames->CalleeRegisters || Op.Opcode != NdOp::CALL ||
      Op.NumInputs != 1 || !Op.Inputs[0].isConst() || !Op.CallSiteId ||
      Op.SourceCallHint || Op.IntegerCallSignature || Op.ScalarCallSignature ||
      Op.IsTailCall || Op.DoesNotReturn || Op.CalleeStackArgs > 0 ||
      Op.CalleeVariadicFrom >= 0 || Op.CalleeVariadicRegisterFrom >= 0)
    return 0;
  const auto It = Frames->CalleeRegisters->find(Op.Inputs[0].ConstVal);
  if (It == Frames->CalleeRegisters->end())
    return 0;
  uint32_t Mask = 0;
  for (unsigned I = 0; I < Registers; ++I)
    if (It->second.Unread.test(I))
      Mask |= uint32_t{1} << I;
  return Mask;
}

/// Follow the physical arguments observed at each unbound call back to their
/// reaching writes. At a join any successor may observe an incoming value.
bool nativeArgumentsAreNonFrame(
    const MedFunc &Function, const mips::NativeCallSites &NativeCalls,
    const mips::GuardedCalls &Guarded, const MIPSReturnFrameFacts *Frames,
    const TargetRegInfo &TRI, BinaryFormat Format,
    const safety::detail::ExactPhiGraph &Graph, size_t &Remaining,
    llvm::function_ref<bool(const MedVar &)> IsNonFrame) {
  if (NativeCalls.empty())
    return true;
  // One bit per physical argument register, at most eight GPRs and eight
  // FPRs. A full write kills the previous value on this path. A partial
  // write leaves earlier bytes observable, as does an unmodified branch.
  llvm::SmallVector<std::pair<uint64_t, uint16_t>, 16> Arguments;
  for (uint64_t Reg : TRI.integerArgumentLayout(Format).Registers)
    Arguments.emplace_back(Reg, TRI.FullRegWidth);
  const unsigned GPRs = Arguments.size();
  for (uint64_t Reg : TRI.floatingParamRegs(Format))
    Arguments.emplace_back(Reg, TRI.FPABIRegWidth);
  const uint32_t All = (uint32_t{1} << Arguments.size()) - 1;
  llvm::SmallDenseMap<const MedBlock *, uint32_t, 4> LiveOut;
  llvm::SmallSetVector<const MedBlock *, 8> Pending;
  for (const auto &Call : NativeCalls)
    Pending.insert(Call.first);
  while (!Pending.empty()) {
    const auto *Block = Pending.pop_back_val();
    if (!Graph.hasCompleteNormalPredecessors(*Block))
      return false;
    uint32_t Live = LiveOut.lookup(Block);
    llvm::ArrayRef<size_t> Sites;
    if (const auto It = NativeCalls.find(Block); It != NativeCalls.end())
      Sites = It->second;
    const auto Check = [&](const MedVar &V, uint32_t *Before) {
      if (V.Kind != MedVar::Reg || !V.Size)
        return true;
      for (unsigned I = 0; I < Arguments.size(); ++I) {
        const auto [Reg, Size] = Arguments[I];
        const uint32_t Bit = uint32_t{1} << I;
        if (!(Live & Bit) || V.RegOff >= Reg + Size || V.RegOff + V.Size <= Reg)
          continue;
        if (!IsNonFrame(V))
          return false;
        if (Before && V.RegOff <= Reg && V.RegOff + V.Size >= Reg + Size)
          *Before &= ~Bit;
      }
      return true;
    };
    if (Remaining < 1 + Block->Preds.size())
      return false;
    Remaining -= 1 + Block->Preds.size();
    size_t I = Block->Ops.size();
    while (I) {
      if (!Live) {
        if (Sites.empty())
          break;
        I = Sites.back() + 1;
      }
      if (!Remaining)
        return false;
      --Remaining;
      const auto &Op = Block->Ops[--I];
      uint32_t Before = Live;
      if (Live && (!Check(Op.Output, &Before) ||
                   !llvm::all_of(Op.IntrinsicOutputs, [&](const MedVar &V) {
                     return Check(V, &Before);
                   })))
        return false;
      if (!Sites.empty() && I == Sites.back()) {
        const auto It = Guarded.Arguments.find(&Op);
        const uint32_t Safe =
            It == Guarded.Arguments.end() ? 0 : It->second.Registers;
        // Only an actual write can kill demand from later calls.
        Live = Before | (All & ~(Safe | unreadGPRs(Op, Frames, GPRs)));
        Sites = Sites.drop_back();
      } else {
        Live = Before;
      }
    }
    if (!Live)
      continue;
    // A PHI describes the incoming register. Only a physical write in a
    // predecessor can discard bytes that still reach the block entry.
    const auto EntryArgument = [&](const PhiNode &Phi) {
      const auto &V = Phi.Output;
      if (!Frames || Format != BinaryFormat::ELF ||
          (!isMIPSN32(V.TheArch) && !isMIPSN64(V.TheArch)) ||
          V.TheArch != TRI.TheArch || V.Size != TRI.FullRegWidth ||
          !llvm::is_contained(TRI.integerArgumentLayout(Format).Registers,
                              V.RegOff) ||
          !incomingArgumentOnPhiEdge(Function, *Block, Phi, Graph, Remaining))
        return false;
      // This register arrived before the current frame existed. Every
      // definition on another arm must still be independent of the frame,
      // and the predecessor walk must account for all written bytes.
      auto Entry = V;
      Entry.SSAVer = -1;
      for (const auto &[Pred, Arg] : Phi.Args)
        if (!safety::detail::sameRegisterOccurrence(Entry, Arg) &&
            !IsNonFrame(Arg))
          return false;
      return true;
    };
    for (const auto &Phi : Block->Phis)
      if (!Check(Phi.Output, nullptr) && !EntryArgument(Phi))
        return false;
    for (int Id : Block->Preds) {
      const auto *Pred = Graph.blockById(Id);
      uint32_t &Out = LiveOut[Pred];
      if (Live & ~Out) {
        Out |= Live;
        Pending.insert(Pred);
      }
    }
  }
  return true;
}

// A fixed-size buffer only protects the suffix above its last byte. Bind
// every call that can reach a return. The import slot and saved link must
// also survive all stores in the caller.
std::optional<int64_t> boundedBufferEnd(
    const MedFunc &Function, const TargetRegInfo &TRI,
    llvm::ArrayRef<MIPSImportedBuffer> Buffers,
    llvm::function_ref<std::optional<int64_t>(const MedOp &)> PrivateStart,
    MedDefSiteIndex &Definitions, mips::GuardedCalls &Checked,
    size_t &Remaining) {
  EntryStackOffsetProof Stack(Function, TRI.TheArch, BinaryFormat::ELF);
  int64_t End = -limits::ir::kSourceFrameAnalysisMaxFrame;
  for (const auto &Block : Function.Blocks) {
    bool ExternalWrite = false;
    for (const auto &Call : Block.Ops) {
      if (!Remaining)
        return std::nullopt;
      --Remaining;
      if (Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL)
        continue;
      // An unconditional failure at the end of a separate path cannot
      // change a later call or the link used by a return. Still check its
      // target and never publish a write boundary for such a function.
      if (Call.DoesNotReturn && !Call.IsTailCall && Call.NumInputs == 1 &&
          !ExternalWrite && Block.Succs.empty() && &Call == &Block.Ops.back()) {
        Checked.Arguments[&Call].Registers = UINT32_MAX;
        continue;
      }
      if (ExternalWrite || Buffers.empty() || !Call.CallSiteId ||
          Call.SourceCallHint || Call.IsTailCall || Call.DoesNotReturn ||
          Buffers.front().CallSiteId != Call.CallSiteId)
        return std::nullopt;
      const auto &Buffer = Buffers.front();
      Buffers = Buffers.drop_front();
      const auto Signature =
          boundFloatingCallArguments(Call, TRI.TheArch, BinaryFormat::ELF);
      const auto Start = PrivateStart(Call);
      if (!Start || !Signature || Signature->FixedCount || !Buffer.FirstInput ||
          !Buffer.Bytes || !Buffer.Alignment || !Buffer.Count ||
          Call.NumInputs != Signature->Scalars.size() + 1 ||
          Buffer.FirstInput + Buffer.Count > Call.NumInputs)
        return std::nullopt;
      for (unsigned I = Buffer.FirstInput; I < Buffer.FirstInput + Buffer.Count;
           ++I) {
        const auto &Arg = Signature->Scalars[I - 1];
        if (!Arg.Pointer || Arg.Bytes != TRI.PointerSize ||
            Arg.Kind != SourceABICarrierKind::IntegerRegister)
          return std::nullopt;
        const MedVar *Value = &Call.Inputs[I];
        // n32 carries a 32-bit pointer in a 64-bit register. Follow only
        // the low word of that same register at this call.
        if (isMIPSN32(TRI.TheArch) && Value->Size == TRI.PointerSize) {
          const auto D = Definitions.find(*Value);
          if (!D.Ambiguous && D.Op && D.Op->Opcode == NdOp::SUBBYTES &&
              medScalarByteProjectionIsValid(*D.Op) &&
              !D.Op->Inputs[1].ConstVal &&
              D.Op->Inputs[0].Kind == MedVar::Reg &&
              D.Op->Inputs[0].RegOff == Arg.Register &&
              D.Op->Inputs[0].Size == TRI.FullRegWidth)
            Value = &D.Op->Inputs[0];
        }
        const auto At = Stack.offset(*Value);
        if (!At) {
          // The ordinary non-frame proof must still discharge this input.
          // A caller-owned output could overwrite a subsequent import
          // slot. It is safe only at the last call on a terminal path.
          if (I == Buffer.WritableInput) {
            const auto Fixed =
                resolveMedCallTarget(Block, &Call - Block.Ops.data(), *Value,
                                     &Remaining, TRI.TheArch);
            if (!Fixed || Fixed->ThroughSlot || Fixed->Address != 0) {
              if (!Block.Succs.empty())
                return std::nullopt;
              ExternalWrite = true;
            }
          }
          continue;
        }
        if (*At < *Start || *At % Buffer.Alignment || *At >= 0 ||
            *At + Buffer.Bytes > 0)
          return std::nullopt;
        End = std::max(End, *At + Buffer.Bytes);
        Checked.Arguments[&Call].Inputs.push_back(I);
      }
    }
  }
  return Buffers.empty() ? std::optional(End) : std::nullopt;
}

// A byte transfer can write into an allocated local without exposing the
// entire frame. Check every native call's actual runtime slot and the full
// physical writes of a0 and a2, including the delay slot. Only a0 is a
// bounded borrow: the source and all other arguments still have to pass
// the ordinary non-frame proof. Return the first byte above all writes.
std::optional<int64_t> boundedDestinationEnd(
    const mips::NativeCallSites &Sites, const TargetRegInfo &TRI,
    llvm::function_ref<bool(va_t)> IsByteTransferSlot,
    llvm::function_ref<std::optional<int64_t>(const MedOp &)> PrivateStart,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> Offset,
    mips::GuardedCalls &Checked, size_t &Remaining,
    llvm::ArrayRef<std::pair<int64_t, uint16_t>> Spills = {},
    llvm::function_ref<void(const MedBlock &, const MedCallTarget &)>
        ObserveSlot = nullptr) {
  int64_t End = -limits::ir::kSourceFrameAnalysisMaxFrame;
  for (const auto &[Block, Indices] : Sites)
    for (size_t I : Indices) {
      const MedOp &Call = Block->Ops[I];
      if (Call.Opcode != NdOp::INDIR_CALL || !Call.NumInputs ||
          Call.SourceCallHint || Call.IsTailCall || !Call.CallSiteId)
        return std::nullopt;
      const auto Target = resolveMedCallTarget(*Block, I, Call.Inputs[0],
                                               &Remaining, TRI.TheArch);
      if (!Target || !Target->ThroughSlot ||
          Block->Ops[Target->LoadIndex].Output.Size != TRI.PointerSize ||
          !IsByteTransferSlot(Target->Address))
        return std::nullopt;
      const MedVar *Destination = nullptr, *Count = nullptr;
      const MedVar *BoundDestination = nullptr, *BoundCount = nullptr;
      // A fixed declaration has already captured the argument registers,
      // including the call's delay slot. Check those same SSA operands.
      if (Call.NumInputs != 1) {
        const auto Signature =
            boundFloatingCallArguments(Call, TRI.TheArch, BinaryFormat::ELF);
        if (!Signature || Signature->FixedCount ||
            Signature->Scalars.size() != 3 || Call.NumInputs != 4 ||
            !Signature->Scalars[0].Pointer ||
            Signature->Scalars[0].Bytes != TRI.PointerSize ||
            Signature->Scalars[0].Register != TRI.IntParamRegs[0] ||
            Signature->Scalars[2].Pointer || Signature->Scalars[2].Floating ||
            Signature->Scalars[2].Bytes != TRI.PointerSize ||
            Signature->Scalars[2].Register != TRI.IntParamRegs[2])
          return std::nullopt;
        BoundDestination = &Call.Inputs[1];
        BoundCount = &Call.Inputs[3];
      }
      for (size_t J = I; J && (!Destination || !Count);) {
        if (!Remaining)
          return std::nullopt;
        --Remaining;
        const MedOp &Op = Block->Ops[--J];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            !Op.IntrinsicOutputs.empty())
          return std::nullopt;
        const MedVar &V = Op.Output;
        if (V.Kind != MedVar::Reg || !V.Size)
          continue;
        for (unsigned N : {0u, 2u}) {
          const auto Reg = TRI.IntParamRegs[N];
          auto &Arg = N ? Count : Destination;
          if (Arg || V.RegOff >= Reg + TRI.FullRegWidth ||
              V.RegOff + V.Size <= Reg)
            continue;
          auto &Bound = N ? BoundCount : BoundDestination;
          if (V.RegOff != Reg || (Bound && V != *Bound))
            return std::nullopt;
          // SSA exposes the low word of a wide register for an n32
          // pointer or size_t. Follow only that exact view of the same
          // register back to the write whose full value we can check.
          if (Bound && isMIPSN32(TRI.TheArch) && V.Size == TRI.PointerSize &&
              Op.Opcode == NdOp::SUBBYTES &&
              medScalarByteProjectionIsValid(Op) && !Op.Inputs[1].ConstVal &&
              Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].RegOff == Reg &&
              Op.Inputs[0].Size == TRI.FullRegWidth) {
            Bound = &Op.Inputs[0];
            continue;
          }
          if (V.Size != TRI.FullRegWidth)
            return std::nullopt;
          Arg = &V;
        }
      }
      if (!Destination || !Count)
        return std::nullopt;
      const auto Size =
          resolveMedCallTarget(*Block, I, *Count, &Remaining, TRI.TheArch);
      const auto Start = PrivateStart(Call);
      const auto At = Offset(*Destination);
      if (!Size || Size->ThroughSlot || !Size->Address || !Start || !At ||
          *At < *Start || *At >= 0 || Size->Address > uint64_t(-*At))
        return std::nullopt;
      const auto Limit = *At + int64_t(Size->Address);
      if (Remaining < Spills.size())
        return std::nullopt;
      Remaining -= Spills.size();
      for (const auto &[Slot, Width] : Spills)
        if (Slot < *Start || (Slot < Limit && *At < Slot + Width))
          return std::nullopt;
      End = std::max(End, Limit);
      if (Call.NumInputs == 1)
        Checked.Arguments[&Call].Registers = 1; // a0 only
      else
        Checked.Arguments[&Call].Inputs.push_back(1);
      if (ObserveSlot)
        ObserveSlot(*Block, *Target);
    }
  return End;
}

// Source has no value for the caller's incoming saved FPR. Besides proving
// its identity at each exit, check that its private bytes only feed restores.
// A reload feeding a result, even on just one branch, observes caller state.
bool usesOnlySavedFPRSpills(
    const MedFunc &F, llvm::ArrayRef<uint64_t> Registers, unsigned ResultInputs,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> Offset,
    size_t &Remaining) {
  struct Spill {
    int64_t Offset;
    const MedOp *Store;
  };
  std::map<uint64_t, Spill> Spills;
  for (const MedOp &Op : F.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2)
      continue;
    const MedVar &V = Op.Inputs[1];
    if (V.Kind != MedVar::Reg || !llvm::is_contained(Registers, V.RegOff) ||
        !isEntryLiveInValue(F, V, V.RegOff))
      continue;
    const auto At = Offset(Op.Inputs[0]);
    if (V.Size != 8 || !At || *At > -8 ||
        *At < -limits::ir::kSourceFrameAnalysisMaxFrame ||
        !Spills.try_emplace(V.RegOff, Spill{*At, &Op}).second)
      return false;
  }
  if (Spills.size() != Registers.size())
    return false;
  using Value = std::pair<int, int>;
  const auto KeyOf = [](const MedVar &V) -> Value { return {V.Id, V.SSAVer}; };
  std::map<Value, uint64_t> Reloads;
  llvm::SmallPtrSet<const MedOp *, 8> Copies;
  for (const auto &Block : F.Blocks)
    for (size_t J = 0; J < Block.Ops.size(); ++J) {
      if (!Remaining)
        return false;
      --Remaining;
      const auto &Op = Block.Ops[J];
      if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
        continue;
      const auto *Address = safety::detail::memoryAddress(Op);
      const auto At = Address ? Offset(*Address) : std::nullopt;
      if (!At)
        return false;
      const uint16_t Bytes =
          Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
      for (const auto &[R, S] : Spills) {
        if (&Op == S.Store || *At >= S.Offset + 8 || *At <= S.Offset - Bytes)
          continue;
        if (Op.Opcode != NdOp::LOAD || *At != S.Offset || Bytes != 8)
          return false;
        const MedVar *Restored = &Op.Output;
        Reloads.emplace(KeyOf(*Restored), R);
        if (Restored->Kind == MedVar::Temp) {
          if (J + 1 == Block.Ops.size())
            return false;
          const auto &Copy = Block.Ops[J + 1];
          if (Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
              Copy.Inputs[0] != *Restored)
            return false;
          Copies.insert(&Copy);
          Restored = &Copy.Output;
          Reloads.emplace(KeyOf(*Restored), R);
        }
        if (Restored->Kind != MedVar::Reg || Restored->RegOff != R ||
            Restored->Size != 8)
          return false;
      }
    }
  for (const auto &Block : F.Blocks) {
    for (const auto &P : Block.Phis)
      for (const auto &[Pred, V] : P.Args)
        if (Reloads.contains(KeyOf(V)))
          return false;
    for (const auto &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const auto It = Reloads.find(KeyOf(Op.Inputs[I]));
        if (It == Reloads.end() || Copies.contains(&Op))
          continue;
        if (Op.Opcode != NdOp::RETURN || I <= ResultInputs ||
            I - ResultInputs - 1 >= Registers.size() ||
            Registers[I - ResultInputs - 1] != It->second)
          return false;
      }
  }
  return true;
}

bool writesReturnContext(const NdVar &Out, unsigned Width) {
  if (!Out.isReg() || !Out.Size)
    return false;
  for (uint64_t Reg : {mipsreg::RA, mipsreg::SP})
    if (Out.Offset <= Reg ? Reg - Out.Offset < Out.Size
                          : Out.Offset - Reg < Width)
      return true;
  return false;
}

// A native tail transfer supplies the caller's physical RA and SP to its
// target. Check every path including delay slots. A plain load and its
// alignment check can fault, but on continuation neither writes a register
// other than its explicit destination. Leave all of those effects in place.
bool preservesTailContext(const LowFunc &Low, Arch Target) {
  const unsigned Width = getTargetRegInfo(Target).FullRegWidth;
  for (const auto &Block : Low.Blocks) {
    for (const auto &I : Block.InstructionBoundaries) {
      // A fixed-mode image records Default on its ordinary instructions.
      if (I.Mode != InstructionMode::Default &&
          I.Mode != InstructionMode::MIPSClassic)
        return false;
      const bool Tail = I.Control == LowInstructionControl::TailCall;
      if (Tail && (I.OpCount < 2 || I.FirstOp + I.OpCount != Block.Ops.size()))
        return false;
      const auto Ops = llvm::ArrayRef(Block.Ops).slice(I.FirstOp, I.OpCount);
      for (const LowOp &Op : Ops.drop_back(Tail ? 2 : 0)) {
        if (writesReturnContext(Op.Output, Width) || Op.Opcode == NdOp::CALL ||
            Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INDIR_BR ||
            safety::detail::isStackMemoryWrite(Op.Opcode) ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        if (Op.Opcode == NdOp::INTRINSIC &&
            !isMIPSRegisterPreservingGuard(Op, Target))
          return false;
      }
    }
  }
  return true;
}

// A tail stub has no instruction bytes of its own. Authenticate the edge
// that reaches it instead. A block may contain straight-line instructions
// before the stub when the path falls through into the next procedure.
bool hasDirectEntryEdge(const LowFunc &Low, const LowBlock &Block,
                        const LowInstructionBoundary &Tail) {
  if (!isSyntheticTailCall(Block, Tail) || Tail.OpCount != 2 ||
      Tail.Size != kTailCallStubSpan || Tail.DelaySlot ||
      Tail.Immediate != Tail.Address ||
      Tail.ControlFlags != (LowInstructionControlFlag::Call |
                            LowInstructionControlFlag::Return) ||
      Tail.TargetMode != LowInstructionTargetMode::Preserve ||
      !Block.Succs.empty() || !Block.ExceptionalSuccs.empty() ||
      !Block.ExceptionalPreds.empty() || Block.Id < 0 ||
      size_t(Block.Id) >= Low.Blocks.size() || &Low.Blocks[Block.Id] != &Block)
    return false;
  for (const auto &I : llvm::drop_end(Block.InstructionBoundaries)) {
    if (I.Control != LowInstructionControl::None || I.DelaySlot ||
        I.ControlFlags != LowInstructionControlFlag::None ||
        I.Size != sizeof(uint32_t))
      return false;
  }
  if (Block.Preds.empty())
    return &Block == &Low.Blocks.front() && Block.StartAddr == Low.Entry &&
           Block.InstructionBoundaries.size() > 1;
  for (int Id : Block.Preds) {
    if (Id < 0 || size_t(Id) >= Low.Blocks.size())
      return false;
    const auto &Pred = Low.Blocks[Id];
    if (Pred.Id != Id || Pred.Succs.size() > 2 || !Pred.hasSucc(Block.Id) ||
        Pred.InstructionBoundaries.empty() || Pred.Ops.empty())
      return false;
    const auto &Edge = Pred.InstructionBoundaries.back();
    const auto &Branch = Pred.Ops.back();
    if (Edge.Control != LowInstructionControl::Branch ||
        Edge.ControlFlags != (LowInstructionControlFlag::Branch |
                              LowInstructionControlFlag::Conditional) ||
        Edge.TargetMode != LowInstructionTargetMode::Preserve ||
        !Edge.Immediate || !Edge.OpCount || Branch.Addr != Edge.Address ||
        Branch.Seq < 0 || Branch.Opcode != NdOp::COND_BR ||
        Branch.NumInputs != 2 || !Branch.Inputs[0].isConst() ||
        Branch.Inputs[0].Offset != *Edge.Immediate)
      return false;
    // Both successors are physical destinations, including the path
    // that starts immediately after the slot.
    if (Pred.Succs.size() != (*Edge.Immediate == Pred.EndAddr ? 1u : 2u))
      return false;
    bool Taken = false, FallsThrough = false;
    for (int Next : Pred.Succs) {
      if (Next < 0 || size_t(Next) >= Low.Blocks.size() ||
          Low.Blocks[Next].Id != Next)
        return false;
      Taken |= Low.Blocks[Next].StartAddr == *Edge.Immediate;
      FallsThrough |= Low.Blocks[Next].StartAddr == Pred.EndAddr;
    }
    if (!Taken || !FallsThrough)
      return false;
  }
  return true;
}

// In a delayed JR through t9 the target is sampled before the slot. A
// prototype can describe the call, but cannot supply a missing snapshot
// or change the register forwarded by the synthetic return.
bool capturesTailTargetBeforeSlot(const LowBlock &Block,
                                  const LowInstructionBoundary &Boundary,
                                  Arch Target) {
  if (!Boundary.DelaySlot || Boundary.DelaySlot->FirstOp != 1 ||
      Boundary.OpCount != 3 + uint64_t(Boundary.DelaySlot->OpCount) ||
      Boundary.Mode != InstructionMode::Default ||
      Boundary.TargetMode != LowInstructionTargetMode::Preserve ||
      Boundary.Immediate ||
      !hasLowInstructionControlFlag(Boundary.ControlFlags,
                                    LowInstructionControlFlag::Indirect))
    return false;
  const auto &TRI = getTargetRegInfo(Target);
  const auto Ops =
      llvm::ArrayRef(Block.Ops).slice(Boundary.FirstOp, Boundary.OpCount);
  const auto &Snapshot = Ops.front().Output;
  if (Snapshot != NdVar::tmp(Snapshot.Offset, TRI.FullRegWidth) ||
      llvm::any_of(Ops.drop_front().drop_back(2), [&](const LowOp &Op) {
        return Op.Output.isTemp() && Op.Output.Offset == Snapshot.Offset;
      }))
    return false;
  LowOp Capture;
  Capture.Opcode = NdOp::COPY;
  Capture.Addr = Boundary.Address;
  Capture.Output = Snapshot;
  Capture.addInput(NdVar::reg(mipsreg::T9, TRI.FullRegWidth));
  LowOp Call;
  Call.Opcode = NdOp::INDIR_CALL;
  Call.Addr = Boundary.Address;
  Call.Seq = Capture.Seq + 1;
  Call.Output = NdVar::reg(TRI.IntReturnReg, TRI.integerReturnWordBytes());
  Call.addInput(Snapshot);
  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.Addr = Boundary.Address;
  Ret.Seq = Call.Seq + 1;
  Ret.addInput(Call.Output);
  return Ops.front() == Capture && Ops[Ops.size() - 2] == Call &&
         Ops.back() == Ret;
}

// A tail's synthetic return forwards the callee result. Recover the
// physical RA separately, after the last real call and the delay slot.
// Accept one complete restore, possibly before a branch into the epilogue.
// A join without a local restore, a truncated word or another call would
// need a different proof.
const MedVar *restoredTailLink(const MedFunc &Function, const MedBlock &Exit,
                               const safety::detail::ExactPhiGraph &Graph,
                               unsigned Width, size_t &Remaining) {
  const MedBlock *Block = &Exit;
  auto Ops = llvm::ArrayRef(Block->Ops).drop_back(2);
  for (size_t Left = Function.Blocks.size(); Left && Remaining; --Left) {
    --Remaining;
    while (!Ops.empty()) {
      if (!Remaining)
        return nullptr;
      --Remaining;
      const auto &Op = Ops.back();
      Ops = Ops.drop_back();
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          !Op.IntrinsicOutputs.empty())
        return nullptr;
      const auto &Out = Op.Output;
      if (Out.Kind != MedVar::Reg || !Out.Size ||
          (Out.RegOff <= mipsreg::RA ? mipsreg::RA - Out.RegOff >= Out.Size
                                     : Out.RegOff - mipsreg::RA >= Width))
        continue;
      if (Out.RegOff != mipsreg::RA || Out.Size != Width || Op.Dead ||
          Op.Opcode != NdOp::COPY || Op.NumInputs != 1 || Ops.empty())
        return nullptr;
      const auto &Read = Ops.back();
      if (Read.Dead || Read.Opcode != NdOp::LOAD || Read.Addr != Op.Addr ||
          Read.Output.Kind != MedVar::Temp || Read.Output.Size != Width ||
          Read.Output != Op.Inputs[0])
        return nullptr;
      return &Out;
    }
    if (Block->isFunctionEntry(Function.Entry) || Block->isRuntimeEntry() ||
        Block->Preds.size() != 1 ||
        !Graph.hasCompleteNormalPredecessors(*Block))
      return nullptr;
    Block = Graph.blockById(Block->Preds.front());
    Ops = Block->Ops;
  }
  return nullptr;
}

bool forwardsTailWord(const MedBlock &Block, const MedOp &Call,
                      Arch Architecture) {
  const auto &TRI = getTargetRegInfo(Architecture);
  const unsigned Width = TRI.integerReturnWordBytes();
  if (Block.Ops.size() < 2 || &Call != &Block.Ops[Block.Ops.size() - 2] ||
      !Call.CallSiteId || Call.DoesNotReturn || !Call.NumInputs ||
      Call.Inputs[0].Size != TRI.addressRegisterBytes() ||
      Call.Output.Kind != MedVar::Reg ||
      Call.Output.RegOff != TRI.IntReturnReg || Call.Output.Size != Width)
    return false;
  const auto &Ret = Block.Ops.back();
  return Ret.Opcode == NdOp::RETURN && Ret.IsTailCall &&
         Ret.Addr == Call.Addr && Ret.NumInputs == 1 &&
         Ret.Inputs[0] == Call.Output && Ret.Inputs[0].Size == Width &&
         Ret.Inputs[0].RegOff == TRI.IntReturnReg;
}

bool forwardsTailResult(const MedBlock &Block, const MedOp &Call, va_t Target,
                        Arch Architecture) {
  return Call.Opcode == NdOp::CALL && !Call.SourceCallHint &&
         !Call.ScalarCallSignature && Call.NumInputs &&
         Call.Inputs[0].isConst() && Call.Inputs[0].ConstVal == Target &&
         forwardsTailWord(Block, Call, Architecture);
}

} // namespace

void recoverMIPSTransferSpills(
    MedFunc &Function, Arch Target, va_t GP,
    llvm::function_ref<bool(va_t)> IsByteTransferSlot) {
  if (Function.SkippedSSA)
    return;
  const auto &TRI = getTargetRegInfo(Target);
  mips::NativeCallSites Calls;
  MedEntryStackOffsets Offsets(Function, Target, BinaryFormat::ELF);
  const auto Offset = [&](const MedVar &V) { return Offsets.query(V); };
  size_t Work = Function.Blocks.size();
  for (const auto &Block : Function.Blocks) {
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return;
    Work += Block.Ops.size();
    for (const auto &[I, Op] : llvm::enumerate(Block.Ops)) {
      if (Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          safety::detail::isAtomicMemoryAccess(Op.Opcode) ||
          Op.Opcode == NdOp::CALL)
        return;
      if (Op.Opcode == NdOp::INTRINSIC && !isMemoryPreservingGuard(Op, Target))
        return;
      if (Op.Opcode == NdOp::INDIR_CALL)
        Calls[&Block].push_back(I);
      if (Op.Opcode == NdOp::STORE) {
        const auto At = Offset(Op.Inputs[0]);
        if (!At || *At < -limits::ir::kSourceFrameAnalysisMaxFrame ||
            *At > -int64_t(Op.Inputs[1].Size))
          return;
      }
    }
  }
  if (Calls.empty())
    return;

  // Collect exact SSA reloads before a call. At this point calls are only
  // provisionally transparent: commit nothing until all of their real
  // targets, argument areas and destination writes preserve every spill.
  size_t Remaining = limits::ir::kSourceFrameAnalysisRemaining;
  MedDefSiteIndex Defs(Function);
  bool HasGP = false;
  llvm::SmallVector<std::pair<MedVar *, MedVar>, 8> Replacements;
  llvm::SmallVector<std::pair<int64_t, uint16_t>, 8> Spills;
  for (auto &Block : Function.Blocks) {
    auto It = Calls.find(&Block);
    if (It == Calls.end())
      continue;
    for (size_t I = 0; I < It->second.back(); ++I) {
      const auto &Load = Block.Ops[I];
      auto &Use = Block.Ops[I + 1];
      if (Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
          Load.Output.Size < TRI.PointerSize ||
          (Use.Opcode != NdOp::COPY && Use.Opcode != NdOp::INT_SEXT) ||
          Use.NumInputs != 1 || Use.Inputs[0] != Load.Output)
        continue;
      const auto At = Offset(Load.Inputs[0]);
      if (!At || *At < -limits::ir::kSourceFrameAnalysisMaxFrame ||
          *At > -int64_t(Load.Output.Size))
        continue;
      if (Remaining < Work)
        return;
      Remaining -= Work;
      const auto Reaching = safety::detail::reachingStackValues(
          Function, Block.Id, int(I), *At, Load.Output.Size, Offset,
          [](const MedVar &) { return true; },
          [](const MedVar &) { return true; }, true, false,
          [](const MedOp &, int64_t, uint16_t) { return true; });
      if (!Reaching.Complete || Reaching.Values.size() != 1)
        continue;
      MedVar V = Reaching.Values.front();
      // n32 SW takes only the low word of a sign-extended linked GP.
      // Restore address provenance only from the completed PIC calculation,
      // not from an integer that happens to equal GP.
      auto D = Defs.find(V);
      if (D.Ambiguous)
        return;
      if (isMIPSN32(Target) && D.Op && D.Op->Opcode == NdOp::SUBBYTES &&
          D.Op->NumInputs == 2 && V.Size == 4 && D.Op->Inputs[0].Size == 8 &&
          D.Op->Inputs[1].isConst() && !D.Op->Inputs[1].ConstVal)
        D = Defs.find(D.Op->Inputs[0]);
      if (!D.Ambiguous && D.Op && D.Op->Opcode == NdOp::COPY &&
          D.Op->NumInputs == 1) {
        const auto &Address = D.Op->Inputs[0];
        if (Address.isConst() && isExactAddressProvenance(Address.Provenance) &&
            Address.ConstVal == GP && V.Size == TRI.PointerSize) {
          V = MedVar::makeConst(V.Size == 4 ? uint32_t(GP) : GP, V.Size,
                                Address.Provenance, Address.AddressOwnerVA);
          HasGP = true;
        }
      }
      Replacements.emplace_back(&Use.Inputs[0], V);
      Spills.emplace_back(*At, Load.Output.Size);
    }
  }
  if (!HasGP)
    return;
  const auto Pointers = sourceCallStackPointers(Function, Target, Remaining);
  const auto PrivateStart = [&](const MedOp &Call) -> std::optional<int64_t> {
    const auto P = Pointers.find(&Call);
    if (P == Pointers.end() || Call.CalleeStackArgs > 3 ||
        Call.CalleeVariadicFrom >= 0 || Call.CalleeVariadicRegisterFrom >= 0)
      return std::nullopt;
    const auto SP = Offset(P->second);
    if (!SP || *SP >= 0 || *SP < -limits::ir::kSourceFrameAnalysisMaxFrame ||
        *SP % (isMIPSO32(Target) ? 8 : 16))
      return std::nullopt;
    return *SP + (isMIPSO32(Target) ? 16 : 0);
  };
  // The first invalid reload would need a preceding clobber. The reaching
  // definitions exclude ordinary writes, and this all-calls check excludes
  // the first such clobber by a transfer. Leave the GOT loads themselves
  // untouched: the linked GP gives an address, not a runtime callee value.
  for (auto &[Operand, V] : Replacements)
    std::swap(*Operand, V);
  Offsets.invalidate();
  mips::GuardedCalls Checked;
  llvm::SmallVector<std::pair<MedVar *, va_t>, 4> Slots;
  const auto Observe = [&](const MedBlock &B, const MedCallTarget &T) {
    if (isMIPSN32(Target)) {
      auto &Block = Function.Blocks[&B - Function.Blocks.data()];
      auto &Load = Block.Ops[T.LoadIndex];
      auto &Address = Load.Inputs[0];
      Slots.emplace_back(&Address, T.Address);
      // The guard and LW must use the same address. Preserve both operations
      // in place, including any fault before the runtime slot is read.
      if (T.LoadIndex) {
        auto &Guard = Block.Ops[T.LoadIndex - 1];
        if (Guard.Addr == Load.Addr && isMemoryPreservingGuard(Guard, Target) &&
            Guard.Inputs[0].ConstVal == uint64_t(Intrinsic::RequireAligned) &&
            Guard.Inputs[1].Size == Address.Size && Guard.Inputs[1] == Address)
          Slots.emplace_back(&Guard.Inputs[1], T.Address);
      }
    }
  };
  if (!boundedDestinationEnd(Calls, TRI, IsByteTransferSlot, PrivateStart,
                             Offset, Checked, Remaining, Spills, Observe)) {
    for (auto &[Operand, V] : Replacements)
      std::swap(*Operand, V);
    return;
  }
  // Reattach the complete ELF32 address to the original LW, as in the
  // PIC projection of a register-resident GP. The IAT/GOT value is still
  // loaded at run time. Replaying a truncated GP as pointer arithmetic
  // instead loses the slot's identity in the LLVM address resolver.
  for (auto [Operand, Slot] : Slots) {
    auto &Address = *Operand;
    const uint64_t Bits =
        Address.Size == 8 ? llvm::SignExtend64<32>(Slot) : Slot;
    Address = MedVar::makeConst(Bits, Address.Size,
                                ConstantAddressProvenance::DataAddress, Slot);
  }
}

bool hasMIPSSourceReturnTargets(
    const LowFunc &Low, const MedFunc &Function, Arch Target,
    BinaryFormat Format, unsigned SourceResultOperands,
    llvm::ArrayRef<uint32_t> StaticAllocatorCalls, bool *UsedAllocator,
    bool *PrivateStores, llvm::ArrayRef<uint64_t> SavedFPRs,
    llvm::function_ref<bool(va_t)> IsByteTransferSlot,
    MIPSReturnFrameFacts *Frames, llvm::function_ref<bool(va_t)> IsLocalEntry,
    llvm::ArrayRef<MIPSImportedPointer> ImportedPointers,
    llvm::ArrayRef<MIPSImportedBuffer> ImportedBuffers) {
  if (Frames) {
    Frames->WritesBelowEntry = false;
    Frames->UsesOnlyPrivateStack = false;
    Frames->NeededStackTarget = InvalidVA;
    Frames->NeedsCallees = false;
    Frames->ReturnedWord = MIPSReturnFrameFacts::WordOrigin::Unknown;
    Frames->NeededResultTarget = InvalidVA;
  }
  if (auto Error = validateLowInstructionBoundaries(
          Low, LowInstructionBoundaryRequirement::Required)) {
    llvm::consumeError(std::move(Error));
    return false;
  }
  if (Function.SkippedSSA || !Low.hasCompleteLiftCoverage() ||
      Low.ModuleAnalysisRoots.size() > 1 ||
      Low.OrdinaryModuleAnalysisRoots.size() > 1)
    return false;
  using Site = std::pair<va_t, int>;
  std::set<Site> Required;
  std::map<Site, Site> TailReturns;
  std::map<Site, va_t> DirectTails;
  std::optional<bool> Unframed;
  const auto KeepsTailContext = [&] {
    if (!Unframed)
      Unframed = preservesTailContext(Low, Target);
    return *Unframed;
  };
  for (const auto &Block : Low.Blocks)
    for (const auto &Boundary : Block.InstructionBoundaries) {
      if (Boundary.Control == LowInstructionControl::TailCall) {
        // CFG lowering appends a synthetic result return. The physical
        // link must be untouched or restored from its own private spill.
        if (Boundary.OpCount < 2 ||
            Boundary.FirstOp + Boundary.OpCount != Block.Ops.size())
          return false;
        const auto &Call = Block.Ops[Block.Ops.size() - 2];
        const auto &Return = Block.Ops.back();
        if ((Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL) ||
            Return.Opcode != NdOp::RETURN)
          return false;
        const Site Origin{Call.Addr, Call.Seq};
        const bool Synthetic = Call.Seq < 0 || Return.Seq < 0 ||
                               Boundary.Size == kTailCallStubSpan;
        if (Synthetic &&
            (Call.Opcode != NdOp::CALL || Call.Seq != kTailCallStubSequence ||
             Return.Seq != kTailCallStubSequence ||
             !hasDirectEntryEdge(Low, Block, Boundary) || !KeepsTailContext() ||
             !IsLocalEntry || !IsLocalEntry(Low.Entry)))
          return false;
        if (Call.Opcode == NdOp::CALL && Boundary.Immediate &&
            *Boundary.Immediate != Low.Entry && IsLocalEntry &&
            Format == BinaryFormat::ELF && !SourceResultOperands &&
            SavedFPRs.empty() && IsLocalEntry(*Boundary.Immediate)) {
          if (KeepsTailContext() || !PrivateStores) {
            auto Expected = directTailCallOperations(Target, Boundary.Address,
                                                     *Boundary.Immediate);
            Expected[0].Seq = Call.Seq;
            Expected[1].Seq = Return.Seq;
            if (hasLowInstructionControlFlag(
                    Boundary.ControlFlags,
                    LowInstructionControlFlag::Indirect) ||
                (Boundary.TargetMode != LowInstructionTargetMode::Preserve &&
                 Boundary.TargetMode !=
                     LowInstructionTargetMode::MIPSClassic) ||
                (!Synthetic &&
                 (Boundary.Address == *Boundary.Immediate ||
                  Return.Seq <= Call.Seq || Return.Seq - Call.Seq != 1)) ||
                Call != Expected[0] || Return != Expected[1] ||
                !DirectTails.emplace(Origin, *Boundary.Immediate).second ||
                !TailReturns.emplace(Site{Return.Addr, Return.Seq}, Origin)
                     .second)
              return false;
            continue;
          }
        }
        if (Low.Blocks.size() != 1) {
          if (Call.Opcode != NdOp::INDIR_CALL || SourceResultOperands ||
              !SavedFPRs.empty() || Format != BinaryFormat::ELF ||
              !IsLocalEntry || !IsLocalEntry(Low.Entry) ||
              !capturesTailTargetBeforeSlot(Block, Boundary, Target))
            return false;
          if (!KeepsTailContext() ||
              !TailReturns.emplace(Site{Return.Addr, Return.Seq}, Origin)
                   .second)
            return false;
          continue;
        }
        const unsigned Width = getTargetRegInfo(Target).FullRegWidth;
        for (size_t I = 0; I < Block.Ops.size(); ++I) {
          const auto &Op = Block.Ops[I];
          if (writesReturnContext(Op.Output, Width))
            return false;
          if (I + 2 >= Block.Ops.size())
            continue;
          if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
              Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::BRANCH ||
              Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::INDIR_BR ||
              Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE ||
              Op.Opcode == NdOp::INTRINSIC)
            return false;
        }
        TailReturns.emplace(Site{Return.Addr, Return.Seq},
                            Site{Call.Addr, Call.Seq});
      } else {
        for (size_t I = Boundary.FirstOp;
             I < Boundary.FirstOp + Boundary.OpCount; ++I)
          if (const auto &Op = Block.Ops[I]; Op.Opcode == NdOp::RETURN)
            Required.emplace(Op.Addr, Op.Seq);
      }
    }
  if (Required.empty() && TailReturns.empty())
    return SavedFPRs.empty();
  const bool RestoreTails = Unframed && !*Unframed;
  if (RestoreTails) {
    const unsigned Width = getTargetRegInfo(Target).FullRegWidth;
    for (const auto &B : Low.Blocks) {
      for (const auto &I : B.InstructionBoundaries)
        if (I.Mode != InstructionMode::Default &&
            I.Mode != InstructionMode::MIPSClassic)
          return false;
      // Stack pointers at calls track whole register definitions.
      for (const auto &Op : B.Ops)
        if (writesReturnContext(Op.Output, Width) &&
            (Op.Output.Size != Width || (Op.Output.Offset != mipsreg::SP &&
                                         Op.Output.Offset != mipsreg::RA)))
          return false;
    }
  }
  llvm::SmallVector<const MedBlock *, 2> TailExits;
  std::set<Site> QualifiedTails;
  using Key = std::tuple<int, int, int, uint64_t, uint16_t>;
  const auto key = [](const MedVar &V) -> Key {
    return {int(V.Kind), V.Id, V.SSAVer, V.RegOff, V.Size};
  };
  std::vector<MedVar> MemoryAddresses;
  std::map<const MedBlock *, int> BlockIndices;
  const auto &TRI = getTargetRegInfo(Target);
  const unsigned SPBytes = TRI.addressRegisterBytes();
  const auto WritesSP = [&](const MedVar &Out) {
    return Out.Kind == MedVar::Reg && Out.Size &&
           Out.RegOff < TRI.StackPointer + SPBytes &&
           Out.RegOff + Out.Size > TRI.StackPointer;
  };
  bool QualifiedMemory = true;
  bool HasStores = false;
  bool AdjustsStack = false;
  llvm::SmallVector<const MedOp *, 2> MergeStores;
  size_t CallCount = 0;
  mips::NativeCallSites NativeCalls;
  mips::NativeCallSites DestinationCalls;
  struct CallFrame {
    llvm::SmallVector<SourceABIValueLocation, 8> Inputs;
    unsigned NumericResultBytes = 0;
    std::optional<MIPSImportedPointer::Kind> PointerOrigin;
  };
  std::map<const MedOp *, CallFrame> Calls;
  size_t Remaining = limits::ir::kSourceFrameAnalysisRemaining;
  for (size_t I = 0; I < Function.Blocks.size(); ++I) {
    const auto &Block = Function.Blocks[I];
    if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
      return false;
    BlockIndices.emplace(&Block, I);
    for (const auto &Op : Block.Ops) {
      AdjustsStack |= WritesSP(Op.Output);
      const bool NoDataWrite =
          Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst() &&
          (Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSRequireWord) ||
           Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSTrapIf) ||
           mips::mergeLoad(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) ||
           mips::isBarrier(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) ||
           mips::isDSPControlIntrinsic(
               static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) ||
           mips::isPureScalarValue(
               static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) ||
           mips::isScalarFPArithmetic(
               static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) ||
           mips::isScalarFPControl(
               static_cast<Intrinsic>(Op.Inputs[0].ConstVal))) &&
          mipsScalarMedShapeIsValid(Op, Target);
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) && Op.NumInputs)
        MemoryAddresses.push_back(Op.Inputs[0]);
      HasStores |= safety::detail::isStackMemoryWrite(Op.Opcode);
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // A terminal transfer runs after the frame has been dismantled.
        // Its arguments and outgoing area cannot affect an earlier restore.
        // Check the physical stack and link at this exact site below.
        if (RestoreTails && Op.IsTailCall) {
          const Site Origin{Op.Addr, Op.OriginSeq};
          auto It = DirectTails.find(Origin);
          if (It == DirectTails.end() || !Block.Succs.empty() ||
              !forwardsTailResult(Block, Op, It->second, Target) ||
              !QualifiedTails.insert(Origin).second)
            return false;
          TailExits.push_back(&Block);
          continue;
        }
        ++CallCount;
        if (Op.SourceCallHint && Op.SourceCallHint->Signature.MIPSRecords) {
          const auto &Signature = Op.SourceCallHint->Signature;
          const auto Pieces = sourceABIParameters(Signature);
          const bool Hidden = Signature.ReturnLocation.Kind ==
                              SourceABICarrierKind::IndirectResultPointer;
          if (Op.NumInputs != Pieces.size() + 1 + unsigned(Hidden))
            return false;
          auto &Frame = Calls[&Op];
          for (const auto &P : Pieces)
            Frame.Inputs.push_back(P.Location);
          if (Hidden) {
            Frame.Inputs.push_back(Signature.ReturnLocation);
            MemoryAddresses.push_back(Op.Inputs[Op.NumInputs - 1]);
          }
          // A complete scalar-only object returned by a qualified call can
          // be spilled as data after its non-frame operands are proven. A
          // pointer field or padding cannot provide that byte provenance.
          const auto Members = sourceValueMembers(Signature.ReturnType);
          unsigned Covered = 0;
          for (const auto &M : Members) {
            if (M.ByteOffset != Covered || (M.Type->Kind != NdTypeKind::Int &&
                                            M.Type->Kind != NdTypeKind::Float))
              break;
            Covered += M.Type->Size;
          }
          if (Signature.ReturnType->Kind == NdTypeKind::Float ||
              ((Hidden || !Signature.ReturnComponents.empty()) &&
               Covered == Signature.ReturnType->Size))
            Frame.NumericResultBytes = Signature.ReturnType->Size;
        } else if (const auto Signature =
                       boundFloatingCallArguments(Op, Target, Format)) {
          auto &Frame = Calls[&Op];
          for (const auto &P : Signature->Scalars)
            Frame.Inputs.push_back(
                {P.Kind, P.Register, P.StackOffset, P.Bytes});
          // Only the declared scalar bytes have a numerical origin. The
          // target and every argument still need their own non-frame proof.
          if (Signature->ReturnKind == NdTypeKind::Float ||
              Signature->ReturnKind == NdTypeKind::Int)
            Frame.NumericResultBytes = Signature->ReturnBytes;
          else if (Signature->ReturnKind == NdTypeKind::Ptr &&
                   Signature->ReturnBytes == TRI.PointerSize &&
                   Op.CallSiteId && !Op.IsTailCall && !Op.DoesNotReturn) {
            const auto It =
                std::ranges::lower_bound(ImportedPointers, Op.CallSiteId, {},
                                         &MIPSImportedPointer::CallSiteId);
            if (It != ImportedPointers.end() &&
                It->CallSiteId == Op.CallSiteId) {
              const auto &Args = Signature->Scalars;
              if (It->Origin == MIPSImportedPointer::LibraryStorage) {
                if (Args.empty() && Op.NumInputs == 1)
                  Frame.PointerOrigin = It->Origin;
              } else if (!Args.empty() &&
                         (It->Origin == MIPSImportedPointer::Allocation ||
                          (Args.front().Pointer &&
                           Args.front().Bytes == TRI.PointerSize))) {
                Frame.PointerOrigin = It->Origin;
              }
            }
          }
          if (Frame.PointerOrigin == MIPSImportedPointer::Destination &&
              Op.NumInputs == 4)
            DestinationCalls[&Block].push_back(&Op - Block.Ops.data());
        } else {
          NativeCalls[&Block].push_back(&Op - Block.Ops.data());
        }
        if (Op.IsTailCall) {
          const Site Origin{Op.Addr, Op.OriginSeq};
          auto Direct = DirectTails.find(Origin);
          // Capturing t9 proves no prototype. Require a bound integer call
          // and the complete, unmodified v0 on the terminal edge.
          if (Op.Opcode == NdOp::INDIR_CALL && Low.Blocks.size() > 1) {
            const auto &Signature = Op.ScalarCallSignature;
            if (!Calls.contains(&Op) || !Signature || Signature->FixedCount ||
                Signature->ReturnKind != NdTypeKind::Int ||
                llvm::any_of(Signature->Scalars,
                             [](const auto &P) {
                               return P.Kind !=
                                      SourceABICarrierKind::IntegerRegister;
                             }) ||
                !Block.Succs.empty() || !Block.ExceptionalSuccs.empty() ||
                !forwardsTailWord(Block, Op, Target))
              return false;
          } else if (!Calls.contains(&Op) &&
                     (Direct == DirectTails.end() ||
                      !forwardsTailResult(Block, Op, Direct->second, Target)))
            return false;
          if (!QualifiedTails.insert(Origin).second)
            return false;
        }
      }
      if (Op.Opcode == NdOp::INTRINSIC && !NoDataWrite &&
          (Op.NumInputs != 3 || !Op.Inputs[0].isConst() ||
           Op.Inputs[0].ConstVal != uint64_t(Intrinsic::RequireAligned))) {
        if (Op.NumInputs && Op.Inputs[0].isConst() &&
            mips::mergeStore(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
            mipsScalarMedShapeIsValid(Op, Target))
          MergeStores.push_back(&Op);
        else
          QualifiedMemory = false;
      }
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None)
        QualifiedMemory = false;
    }
  }
  const bool HasCalls = CallCount != 0;
  std::map<int, MedVar> BlockSP;
  if (RestoreTails && (!HasCalls || !QualifiedMemory || !MergeStores.empty() ||
                       TailExits.size() != DirectTails.size()))
    return false;
  auto CallSP =
      (HasCalls || PrivateStores) && QualifiedMemory
          ? sourceCallStackPointers(Function, Target, Remaining, BlockSP)
          : std::map<const MedOp *, MedVar>{};
  for (const auto &[Call, SP] : CallSP)
    MemoryAddresses.push_back(SP);
  // One static call can produce and consume different words on a loop edge.
  const bool MayForward = (isMIPSN32(Target) || isMIPSN64(Target)) &&
                          (!NativeCalls.empty() || !DestinationCalls.empty());
  // n32/n64 also use the bounds to check a caller's outgoing area.
  // For classic 32-bit o32 only a spilled result needs the stack walk.
  const bool CheckStackLeaf =
      Frames && !HasCalls && !PrivateStores && QualifiedMemory &&
      (isMIPSN32(Target) || isMIPSN64(Target) ||
       (isMIPSO32(Target) && !isMIPS64(Target) && HasStores)) &&
      Format == BinaryFormat::ELF && SavedFPRs.empty() &&
      !SourceResultOperands && MergeStores.empty();
  // Stack adjustments also need offsets when a leaf reserves space but
  // does not touch it. Keep those queries separate from the evidence of
  // a read used to qualify argument origins below.
  const bool NoMemory = MemoryAddresses.empty();
  const bool CheckStackBounds = CheckStackLeaf && (!NoMemory || AdjustsStack);
  const bool LinearStackLeaf =
      CheckStackLeaf && Low.Blocks.size() == 1 && Function.Blocks.size() == 1;
  const bool BranchedStackLeaf = CheckStackBounds && Low.Blocks.size() > 1 &&
                                 Low.Blocks.size() == Function.Blocks.size();
  if ((MayForward || PrivateStores || BranchedStackLeaf ||
       (LinearStackLeaf && CheckStackBounds)) &&
      QualifiedMemory) {
    for (const auto &Entry : BlockSP)
      MemoryAddresses.push_back(Entry.second);
    for (const auto &B : Function.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Output.Kind == MedVar::Reg &&
            (Op.Output.RegOff == TRI.StackPointer ||
             (MayForward && IsByteTransferSlot &&
              Op.Output.RegOff == TRI.IntParamRegs.front())))
          MemoryAddresses.push_back(Op.Output);
  }
  std::map<Key, std::optional<int64_t>> Offsets;
  if (QualifiedMemory) {
    const auto Values =
        entryStackOffsets(Function, MemoryAddresses, Target, Format);
    for (size_t I = 0; I < Values.size(); ++I)
      Offsets.emplace(key(MemoryAddresses[I]), Values[I]);
  }
  const auto Offset = [&](const MedVar &V) -> std::optional<int64_t> {
    const auto It = Offsets.find(key(V));
    return It == Offsets.end() ? std::nullopt : It->second;
  };
  for (const auto *Exit : TailExits) {
    const auto It = CallSP.find(&Exit->Ops[Exit->Ops.size() - 2]);
    if (It == CallSP.end() || Offset(It->second) != 0)
      return false;
    CallSP.erase(It);
  }
  // A direct callee whose stores and borrowed destinations all end below
  // its entry SP cannot overwrite a spill above call SP. Require this of
  // every call before using a common boundary. An unknown target or an
  // open argument area must not inherit another call's proof.
  std::optional<int64_t> ConfinedStart;
  if (Frames && MayForward && QualifiedMemory && Format == BinaryFormat::ELF &&
      !PrivateStores && SavedFPRs.empty() && Calls.empty() &&
      MergeStores.empty() && CallSP.size() == CallCount) {
    int64_t Start = -limits::ir::kSourceFrameAnalysisMaxFrame;
    const bool Direct = llvm::all_of(CallSP, [&](const auto &Site) {
      const auto &Call = *Site.first;
      const auto SP = Offset(Site.second);
      if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
          !Call.Inputs[0].isConst() || Call.SourceCallHint ||
          !Call.CallSiteId || Call.IsTailCall || Call.DoesNotReturn ||
          Call.CalleeStackArgs > 0 || Call.CalleeVariadicFrom >= 0 ||
          Call.CalleeVariadicRegisterFrom >= 0 || !SP || *SP >= 0 ||
          *SP < -limits::ir::kSourceFrameAnalysisMaxFrame || *SP % 16)
        return false;
      Start = std::max(Start, *SP);
      return !Frames->ConfinedCallees ||
             Frames->ConfinedCallees->contains(Call.Inputs[0].ConstVal);
    });
    if (Direct && Frames->ConfinedCallees)
      ConfinedStart = Start;
    else if (Direct)
      Frames->NeedsCallees = true;
  }
  if (!SavedFPRs.empty() &&
      (!QualifiedMemory || !MergeStores.empty() ||
       !usesOnlySavedFPRSpills(Function, SavedFPRs, SourceResultOperands,
                               Offset, Remaining)))
    return false;
  safety::detail::ExactPhiGraph Graph(Function);
  // The write check also applies to multi-block saves. A leaf that closes
  // a caller's unknown stack extent must additionally account for every
  // read and restore its entry SP at its physical return.
  const auto PrivateAccesses = [&](const MedBlock &B, bool CheckReads) {
    if (CheckReads && (B.Role != MedBlockRole::Machine ||
                       !mips::isClosedLeafBlock(Function, B, Target, Graph) ||
                       llvm::any_of(B.Phis, [&](const auto &Phi) {
                         return WritesSP(Phi.Output);
                       })))
      return false;
    const auto Entry = BlockSP.find(B.Id);
    std::optional<int64_t> SP =
        Entry == BlockSP.end() ? std::nullopt : Offset(Entry->second);
    if (CheckReads) {
      if (&B == &Function.Blocks.front() && B.StartAddr == Function.Entry)
        SP = 0;
      else if (!SP)
        return false;
    }
    for (const MedOp &Op : B.Ops) {
      if (Op.Opcode == NdOp::INDIR_BR)
        return false;
      if (CheckReads && safety::detail::isAtomicMemoryAccess(Op.Opcode))
        return false;
      if (Op.Opcode == NdOp::STORE || (CheckReads && Op.Opcode == NdOp::LOAD)) {
        const auto *Addr = safety::detail::memoryAddress(Op);
        const auto *Value = Op.Opcode == NdOp::LOAD
                                ? &Op.Output
                                : safety::detail::storedValue(Op);
        const auto At = Addr ? Offset(*Addr) : std::nullopt;
        if (!Value || !Value->Size || !SP ||
            *SP < -limits::ir::kSourceFrameAnalysisMaxFrame || !At ||
            *At < *SP || *At >= 0 || *At + Value->Size > 0)
          return false;
      }
      const auto &Out = Op.Output;
      if (WritesSP(Out)) {
        SP = Out.RegOff == TRI.StackPointer && Out.Size == SPBytes
                 ? Offset(Out)
                 : std::nullopt;
        if (CheckReads &&
            (!SP || *SP > 0 || *SP < -limits::ir::kSourceFrameAnalysisMaxFrame))
          return false;
      }
    }
    return !CheckReads || B.Ops.back().Opcode != NdOp::RETURN || SP == 0;
  };
  if (PrivateStores)
    *PrivateStores = QualifiedMemory && MergeStores.empty() &&
                     llvm::all_of(Function.Blocks, [&](const MedBlock &B) {
                       return PrivateAccesses(B, false);
                     });
  MedDefSiteIndex Definitions(Function);
  std::optional<safety::detail::StackSlotGraph> StackFlow;
  const auto StackGraph = [&]() -> const safety::detail::StackSlotGraph & {
    if (!StackFlow)
      StackFlow.emplace(Function);
    return *StackFlow;
  };
  // Establish merge-store provenance before any whole-slot load can supply
  // evidence. A merge that touches private bytes needs the byte-level walk.
  const bool RecordFrameMemory = QualifiedMemory;
  QualifiedMemory &= MergeStores.empty();
  const auto BeforeFrameEscape = [&](const MedBlock &LoadBlock,
                                     size_t LoadIndex) {
    // An external read cannot recover this function's frame address before
    // any operation publishes it. Private stack saves are harmless here;
    // external stores and calls need a stronger memory contract. Visit every
    // predecessor, including a loop's later operations on its back edge.
    llvm::SmallPtrSet<const MedBlock *, 16> Seen;
    std::vector<std::pair<const MedBlock *, size_t>> Pending{
        {&LoadBlock, LoadIndex}};
    bool ReachesEntry = false;
    while (!Pending.empty()) {
      const auto [Block, End] = Pending.back();
      Pending.pop_back();
      if (End == Block->Ops.size() && !Seen.insert(Block).second)
        continue;
      if (!Graph.hasCompleteNormalPredecessors(*Block))
        return false;
      for (size_t I = 0; I < End; ++I) {
        if (!Remaining)
          return false;
        --Remaining;
        const auto &Op = Block->Ops[I];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
          return false;
        if (Op.Opcode != NdOp::STORE)
          continue;
        const auto *Address = safety::detail::memoryAddress(Op);
        const auto *Value = safety::detail::storedValue(Op);
        const auto At = Address ? Offset(*Address) : std::nullopt;
        if (!Value || !At || *At >= 0 ||
            *At < -limits::ir::kSourceFrameAnalysisMaxFrame ||
            *At + Value->Size > 0)
          return false;
      }
      if (Block->isFunctionEntry(Function.Entry))
        ReachesEntry = true;
      else if (Block->Preds.empty())
        return false;
      for (int Id : Block->Preds) {
        const auto *Pred = Graph.blockById(Id);
        Pending.emplace_back(Pred, Pred->Ops.size());
      }
    }
    return ReachesEntry;
  };
  // An exact store is necessary even if the proof later splits a wider
  // load. Index possible sources once, without treating them as reachable:
  // every hit still needs the flow, call and escape checks at the load.
  std::optional<llvm::DenseSet<std::pair<int64_t, unsigned>>> StoredSlots;
  const auto HasStore = [&](int64_t At, unsigned Bytes) {
    if (!StoredSlots) {
      StoredSlots.emplace();
      for (const MedBlock &Block : Function.Blocks)
        for (const MedOp &Write : Block.Ops) {
          const auto *Value = safety::detail::storedValue(Write);
          if (!Value)
            continue;
          const auto *Address = safety::detail::memoryAddress(Write);
          if (!Address)
            continue;
          if (const auto Start = Offset(*Address))
            StoredSlots->insert({*Start, Value->Size});
        }
    }
    return StoredSlots->contains({At, Bytes});
  };
  std::map<Key, bool> Results;
  std::set<Key> Active;
  using SliceKey = std::tuple<Key, unsigned, unsigned>;
  struct Failure {
    bool Cycle;
    std::optional<va_t> Needed;
  };
  struct NonFrameFacts {
    llvm::DenseSet<SliceKey> Proven;
    llvm::DenseSet<SliceKey> Active;
    llvm::DenseMap<SliceKey, Failure> Failed;
  };
  NonFrameFacts Independent, Inductive;
  size_t DepthStops = 0;
  size_t ResultRequests = 0;
  const auto NeedResult = [&](va_t Callee) {
    ++ResultRequests;
    Frames->NeededResultTarget = Callee;
  };
  std::optional<Key> AssumedPhi;
  std::map<int, std::set<int>> LoopEdges;
  size_t Cycles = 0;
  // A caller can account for the physical integer arguments of a register-only
  // leaf. Other live-ins, including the caller's saved registers, may carry a
  // pointer to the caller's own frame. They cannot justify publishing v0.
  const auto IntegerLayout = TRI.integerArgumentLayout(Format);
  using WordOrigin = MIPSReturnFrameFacts::WordOrigin;
  // A read-only leaf can choose among external reads in different blocks.
  // Keep the original block coverage for that proof. returnsLeafWord checks
  // every edge, branch predicate and returned word. External reads exclude
  // all register live-ins, including arguments.
  const bool CheckReadOnlyLeaf = Frames && !HasCalls && QualifiedMemory &&
                                 !HasStores && MergeStores.empty() &&
                                 !SourceResultOperands && SavedFPRs.empty() &&
                                 (Function.Blocks.size() == 1 || NoMemory ||
                                  Function.Blocks.size() == Low.Blocks.size());
  // A private spill can transport an argument just like a register copy.
  // Restrict its live-ins before caching any value proofs. Only publish
  // the result after checking the extent of every load and store below.
  const bool CheckSpilledLeaf =
      HasStores && (LinearStackLeaf || BranchedStackLeaf);
  std::function<bool(const MedVar &, unsigned, unsigned)> NonFrameBytes;
  const auto IsNonFrame = [&](const MedVar &V) {
    return NonFrameBytes(V, 0, V.Size);
  };
  const auto DirectResultIsNonFrame = [&](const MedBlock &Block,
                                          const MedOp &Call) {
    if (!Frames || (!MayForward && !isMIPSO32(Target)) || !QualifiedMemory ||
        !MergeStores.empty() || PrivateStores || !SavedFPRs.empty() ||
        Calls.contains(&Call) || Call.Opcode != NdOp::CALL ||
        Call.NumInputs != 1 || !Call.Inputs[0].isConst() || !Call.CallSiteId ||
        Call.SourceCallHint || Call.IsTailCall || Call.DoesNotReturn ||
        Call.CalleeStackArgs > 0 || Call.CalleeVariadicFrom >= 0 ||
        Call.CalleeVariadicRegisterFrom >= 0 ||
        Call.Output.Kind != MedVar::Reg ||
        Call.Output.RegOff != TRI.IntReturnReg ||
        Call.Output.Size != TRI.addressRegisterBytes())
      return false;
    const auto TargetVA = Call.Inputs[0].ConstVal;
    auto Origin = WordOrigin::Unknown;
    if (const auto *Origins = Frames->CalleeResults)
      if (auto It = Origins->find(TargetVA); It != Origins->end())
        Origin = It->second;
    if (Origin == WordOrigin::Unknown) {
      NeedResult(TargetVA);
      return false;
    }
    if (Origin == WordOrigin::ExternalRead &&
        !BeforeFrameEscape(Block, &Call - Block.Ops.data()))
      return false;
    // The result may be any incoming argument. Check the physical values
    // at this transfer, including the delay slot, before sharing its origin
    // with a later call or memory access. A guard on a different use of the
    // same value cannot establish that it is safe here.
    mips::NativeCallSites Site;
    Site[&Block].push_back(&Call - Block.Ops.data());
    return nativeArgumentsAreNonFrame(Function, Site, {}, Frames, TRI, Format,
                                      Graph, Remaining, IsNonFrame);
  };
  NonFrameBytes = [&](const MedVar &V, unsigned First, unsigned Bytes) {
    if (!Bytes || First + Bytes > V.Size)
      return false;
    if (V.isConst())
      return true;
    const SliceKey K{key(V), First, Bytes};
    if (AssumedPhi == key(V) || Independent.Proven.count(K) ||
        (AssumedPhi && Inductive.Proven.count(K)))
      return true;
    if (!Remaining || Independent.Active.size() + Inductive.Active.size() >=
                          limits::ir::kMIPSReturnIdentityDepth) {
      ++DepthStops;
      return false;
    }
    auto &Facts = AssumedPhi ? Inductive : Independent;
    if (const auto It = Facts.Failed.find(K); It != Facts.Failed.end()) {
      // Keep the loop check and the caller's module recheck observable
      // even when the same failed slice occurs in several PHI arms.
      --Remaining;
      Cycles += It->second.Cycle;
      if (It->second.Needed)
        NeedResult(*It->second.Needed);
      return false;
    }
    const size_t PriorCycles = Cycles;
    const size_t PriorStops = DepthStops;
    const size_t PriorRequests = ResultRequests;
    if (!Facts.Active.insert(K).second) {
      ++Cycles;
      return false;
    }
    --Remaining;
    const auto D = Definitions.find(V);
    bool Safe = false;
    if (!D.Ambiguous && safety::detail::isAuthenticatedNonFrameEntryRegister(
                            Function, V, TRI.StackPointer, TRI.FramePointer)) {
      // A load through an incoming argument can observe the caller's
      // spill slots. Only follow external reads rooted independently of
      // all register live-ins. Keep the loads and their guards intact.
      Safe = (!CheckReadOnlyLeaf && !CheckSpilledLeaf) ||
             ((NoMemory || CheckSpilledLeaf) && V.Size == TRI.FullRegWidth &&
              llvm::is_contained(IntegerLayout.Registers, V.RegOff));
    } else if (!D.Ambiguous && D.Phi &&
               Graph.hasCompleteIncoming(BlockIndices.at(D.Block), *D.Phi)) {
      const size_t Before = Cycles;
      Safe = llvm::all_of(D.Phi->Args, [&](const auto &A) {
        return NonFrameBytes(A.second, First, Bytes);
      });
      if (!Safe && !AssumedPhi && Cycles != Before &&
          D.Block->Id == BlockIndices.at(D.Block)) {
        auto [It, New] = LoopEdges.try_emplace(D.Block->Id);
        if (New)
          It->second = loopPredecessors(Function, *D.Block, Remaining);
        const auto &Back = It->second;
        // The initial value must be non-frame in full before an update may
        // use any of its bytes, even when the original query was a slice.
        if (!Back.empty() && llvm::all_of(D.Phi->Args, [&](const auto &A) {
              return Back.contains(A.first) || IsNonFrame(A.second);
            })) {
          AssumedPhi = key(V);
          Safe = llvm::all_of(D.Phi->Args, [&](const auto &A) {
            return !Back.contains(A.first) || IsNonFrame(A.second);
          });
          // A proof under one induction hypothesis is private to it.
          Inductive.Proven.clear();
          Inductive.Failed.clear();
          AssumedPhi.reset();
        }
      }
    } else if (!D.Ambiguous && D.Op) {
      const auto &Op = *D.Op;
      // External memory cannot contain a pointer into this newly allocated
      // frame unless it escaped. PreservesCall separately requires that no
      // store or call operand exposes it, including before the RA save.
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::CAST:
        Safe = Op.NumInputs == 1 && NonFrameBytes(Op.Inputs[0], First, Bytes);
        break;
      case NdOp::SUBBYTES:
        Safe =
            Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
            Op.Inputs[1].ConstVal <= Op.Inputs[0].Size &&
            NonFrameBytes(Op.Inputs[0], First + Op.Inputs[1].ConstVal, Bytes);
        break;
      case NdOp::CONCAT:
        if (Op.NumInputs == 2) {
          const auto Low = Op.Inputs[1].Size;
          const auto End = First + Bytes;
          Safe = (First >= Low ||
                  NonFrameBytes(Op.Inputs[1], First,
                                std::min<unsigned>(End, Low) - First)) &&
                 (End <= Low ||
                  NonFrameBytes(Op.Inputs[0], First > Low ? First - Low : 0,
                                End - std::max<unsigned>(First, Low)));
        }
        break;
      case NdOp::LOAD:
        if (Op.NumInputs == 1 && QualifiedMemory) {
          if (HasCalls && IsNonFrame(Op.Inputs[0]))
            Safe = true;
          else if (const auto At = Offset(Op.Inputs[0]);
                   At && *At < 0 && *At + Op.Output.Size <= 0) {
            // Fixed stack arguments are loaded into explicit call operands.
            // Trace their exact reaching stores; a frame address stored there
            // is still an escape, and an intervening unknown call invalidates
            // the proof. Only the bytes this operand reads matter.
            const auto FromStores = [&](auto &&Self, unsigned Begin,
                                        unsigned Size) -> bool {
              const unsigned Start = std::max(Begin, First);
              const unsigned End = std::min(Begin + Size, First + Bytes);
              if (Start >= End)
                return true;
              const bool Little = archLittleEndian(Target);
              const unsigned MemoryByte =
                  Little ? Begin : Op.Output.Size - Begin - Size;
              const int64_t Address = *At + MemoryByte;
              // A narrower reload may select part of an aligned GPR spill.
              // Check the whole enclosing slot at the load, then translate
              // the memory displacement to the stored value's byte order.
              const unsigned MaxWidth =
                  CheckSpilledLeaf && Size == Op.Output.Size &&
                          llvm::isPowerOf2_32(Size)
                      ? std::max<unsigned>(TRI.FullRegWidth, Size)
                      : Size;
              for (unsigned Width = Size; Width <= MaxWidth; Width *= 2) {
                if (!Remaining)
                  return false;
                --Remaining;
                const unsigned Skip =
                    Width == Size ? 0 : uint64_t(Address) % Width;
                const int64_t Slot = Address - Skip;
                if (Skip + Size > Width || !HasStore(Slot, Width))
                  continue;
                const auto Reaching = [&](auto Preserves) {
                  return safety::detail::reachingStackValues(
                      StackGraph(), D.Block->Id, int(&Op - D.Block->Ops.data()),
                      Slot, Width, Offset,
                      [&](const MedVar &Address) {
                        return !IsNonFrame(Address);
                      },
                      [](const MedVar &) { return true; }, true, true,
                      Preserves);
                };
                const auto Preserved = [&](const MedOp &, int64_t At,
                                           uint16_t Width) {
                  return At >= *ConfinedStart && At <= -int64_t(Width);
                };
                const auto Reached =
                    ConfinedStart ? Reaching(Preserved) : Reaching(nullptr);
                if (!Reached.Reachable)
                  return false;
                if (!Reached.Complete)
                  continue;
                const unsigned Lane = Little ? Skip : Width - Skip - Size;
                return llvm::all_of(Reached.Values, [&](const MedVar &Stored) {
                  return NonFrameBytes(Stored, Lane + Start - Begin,
                                       End - Start);
                });
              }
              // GCC can assemble one double from separate word stores.
              // Prove every requested byte on every predecessor, retaining
              // the existing rejection of unknown writes and frame escapes.
              if (Size == 1)
                return false;
              const unsigned Half = Size / 2;
              return Self(Self, Begin, Half) &&
                     Self(Self, Begin + Half, Size - Half);
            };
            Safe = FromStores(FromStores, 0, Op.Output.Size);
          } else if (!At && IsNonFrame(Op.Inputs[0])) {
            Safe = BeforeFrameEscape(*D.Block, &Op - D.Block->Ops.data());
          }
        }
        break;
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        if (!QualifiedMemory && !MergeStores.empty())
          break;
        // A translated message may still point into one of the input
        // strings, and a resize can keep its original buffer. Require the
        // target and every argument to exclude this frame.
        if (UsedAllocator && isMIPSN32(Target) &&
            Op.Opcode == NdOp::INDIR_CALL && Op.Output.Kind == MedVar::Reg &&
            Op.Output.RegOff == TRI.IntReturnReg &&
            Op.Output.Size == TRI.addressRegisterBytes() &&
            llvm::is_contained(StaticAllocatorCalls, Op.CallSiteId) &&
            BeforeFrameEscape(*D.Block, &Op - D.Block->Ops.data())) {
          // A bound allocator returns null or fresh storage disjoint from this
          // frame. The scan verifies the image's writes and reachable calls.
          Safe = true;
          *UsedAllocator = true;
          break;
        }
        if (const auto Call = Calls.find(&Op);
            Call != Calls.end() &&
            (First + Bytes <= Call->second.NumericResultBytes ||
             (Call->second.PointerOrigin &&
              First + Bytes <= TRI.PointerSize))) {
          if (Call->second.PointerOrigin == MIPSImportedPointer::Allocation &&
              !BeforeFrameEscape(*D.Block, &Op - D.Block->Ops.data()))
            break;
          Safe = IsNonFrame(Op.Inputs[0]);
          for (size_t I = 0; Safe && I < Call->second.Inputs.size(); ++I)
            Safe = NonFrameBytes(Op.Inputs[I + 1], 0,
                                 Call->second.Inputs[I].ValueBytes);
        } else if (key(Op.Output) == key(V))
          Safe = DirectResultIsNonFrame(*D.Block, Op);
        break;
      case NdOp::INT_EQUAL:
      case NdOp::INT_NOTEQUAL:
      case NdOp::INT_LESS:
      case NdOp::INT_SLESS:
      case NdOp::INT_LESSEQUAL:
      case NdOp::INT_SLESSEQUAL:
      case NdOp::INT_LEFT:
      case NdOp::INT_RIGHT:
      case NdOp::INT_ASHR:
        // A comparison can control a conditional move. Both its inputs,
        // like a shift's value and count, must have independent origins.
        Safe = medScalarInputWidthsCompatible(Op, TRI.addressRegisterBytes()) &&
               Op.Output.Size ==
                   (yieldsTruthValue(Op.Opcode) ? 1 : Op.Inputs[0].Size) &&
               IsNonFrame(Op.Inputs[0]) && IsNonFrame(Op.Inputs[1]);
        break;
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_AND:
      case NdOp::INT_NOT:
      case NdOp::INT_OR:
      case NdOp::INT_XOR:
      case NdOp::INT_MULT:
      case NdOp::SELECT:
        Safe = Op.NumInputs &&
               llvm::all_of(llvm::ArrayRef(Op.Inputs.data(), Op.NumInputs),
                            IsNonFrame);
        break;
      case NdOp::INTRINSIC:
        Safe =
            Op.NumInputs && Op.Inputs[0].isConst() &&
            mips::isScalarFPArithmetic(
                static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
            mipsScalarMedShapeIsValid(Op, Target) &&
            llvm::all_of(llvm::ArrayRef(Op.Inputs.data() + 1, Op.NumInputs - 1),
                         IsNonFrame);
        break;
      default:
        break;
      }
    }
    Facts.Active.erase(K);
    if (Safe) {
      // A recursive failure may have depended on this unfinished proof,
      // e.g. a load of the result of a call whose inputs we were checking.
      Facts.Proven.insert(K);
      Facts.Failed.clear();
    } else if (Remaining && DepthStops == PriorStops) {
      // A shallower use can finish a query that hit the depth limit.
      Failure F{Cycles != PriorCycles, std::nullopt};
      if (ResultRequests != PriorRequests)
        F.Needed = Frames->NeededResultTarget;
      Facts.Failed.try_emplace(K, F);
    }
    return Safe;
  };
  if (RecordFrameMemory && !MergeStores.empty()) {
    // Neither the destination nor the bytes published by a partial store
    // may derive from this frame. Evaluate all operands with load-based
    // provenance disabled so no merge can justify ignoring its own write.
    QualifiedMemory = llvm::all_of(MergeStores, [&](const MedOp *Op) {
      return IsNonFrame(Op->Inputs[1]) && IsNonFrame(Op->Inputs[2]);
    });
  }
  const auto CallPrivateStart =
      [&](const MedOp &Call) -> std::optional<int64_t> {
    const auto P = CallSP.find(&Call);
    if (P == CallSP.end())
      return std::nullopt;
    const auto SP = Offset(P->second);
    if (!SP || *SP % (isMIPSO32(Target) ? 8 : 16) ||
        *SP < -limits::ir::kSourceFrameAnalysisMaxFrame)
      return std::nullopt;
    const int64_t SlotBytes = isMIPSO32(Target) ? 4 : 8;
    int64_t Extent = isMIPSO32(Target) ? 16 : 0;
    if (const auto S = Calls.find(&Call); S != Calls.end()) {
      for (const auto &A : S->second.Inputs)
        if (A.Kind == SourceABICarrierKind::Stack) {
          const auto End = A.EntryStackOffset + A.ValueBytes;
          // A big-endian n64 float occupies the first word, but the callee
          // still owns its complete eight-byte argument slot.
          Extent =
              std::max(Extent, (End + SlotBytes - 1) / SlotBytes * SlotBytes);
        }
    } else if (Call.CalleeStackArgs > int(IntegerLayout.Registers.size())) {
      Extent = std::max<int64_t>(
          Extent, IntegerLayout.CallStackBase +
                      (Call.CalleeStackArgs - IntegerLayout.Registers.size()) *
                          SlotBytes);
    }
    return *SP + Extent;
  };
  // A saved frame pointer does not publish its value when every call leaves
  // the complete spill slot private. Use the same outgoing-area boundary as
  // the saved-link proof, but require a complete argument extent before
  // admitting pointer spills. An unknown or open variadic call can read more
  // stack arguments than the ABI's minimum outgoing area.
  const auto ClosedPrivateStart =
      [&](const MedOp &Call) -> std::optional<int64_t> {
    if (!Calls.contains(&Call)) {
      if (Call.CalleeVariadicFrom >= 0 || Call.CalleeVariadicRegisterFrom >= 0)
        return std::nullopt;
      if (Call.CalleeStackArgs < 0) {
        if (!Frames || !MayForward || !HasStores || PrivateStores ||
            !SavedFPRs.empty() || Call.Opcode != NdOp::CALL ||
            Call.NumInputs != 1 || !Call.Inputs[0].isConst() ||
            Call.SourceCallHint || !Call.CallSiteId || Call.DoesNotReturn ||
            Call.IsTailCall || !IsLocalEntry)
          return std::nullopt;
        const auto Entry = Call.Inputs[0].ConstVal;
        if (!Frames->PrivateStackLeaves) {
          if (Frames->NeededStackTarget == InvalidVA)
            Frames->NeededStackTarget = Entry;
          return std::nullopt;
        }
        if (!Frames->PrivateStackLeaves->contains(Entry) ||
            !IsLocalEntry(Entry))
          return std::nullopt;
      }
    }
    return CallPrivateStart(Call);
  };
  std::optional<int64_t> SharedPrivateStart;
  if (CallSP.size() == CallCount)
    for (const auto &Entry : CallSP) {
      const auto &Call = *Entry.first;
      const auto Start = ClosedPrivateStart(Call);
      if (!Start) {
        SharedPrivateStart.reset();
        break;
      }
      SharedPrivateStart =
          SharedPrivateStart ? std::max(*SharedPrivateStart, *Start) : *Start;
    }
  const auto PrivateFrameStore = [&](const MedOp &Op) {
    const auto At = Offset(Op.Inputs[0]);
    const auto Start = ConfinedStart ? ConfinedStart : SharedPrivateStart;
    return Start && At && *At >= *Start && *At + Op.Inputs[1].Size <= 0;
  };
  // Check the possible publication at the actual store. Neither this nor
  // a callee's result proves that the saved link survived any given write.
  const auto ResultStore = [&](const MedBlock &Block, const MedOp &Op) {
    if ((!MayForward && !isMIPSO32(Target)) || !QualifiedMemory ||
        !MergeStores.empty() || PrivateStores || !SavedFPRs.empty() ||
        !Calls.empty())
      return false;
    // SB, SH and a word store from a wide GPR take the low bytes of v0.
    // Follow the value sampled by the store, never a later write to v0.
    const MedVar *Result = &Op.Inputs[1];
    auto D = Definitions.find(*Result);
    if (!D.Ambiguous && D.Op && D.Op->Opcode == NdOp::SUBBYTES &&
        medScalarByteProjectionIsValid(*D.Op) && !D.Op->Inputs[1].ConstVal) {
      Result = &D.Op->Inputs[0];
      D = Definitions.find(*Result);
    }
    if (Result->Kind != MedVar::Reg || Result->RegOff != TRI.IntReturnReg ||
        Result->Size != TRI.addressRegisterBytes() || D.Ambiguous || !D.Op ||
        (D.Op->Opcode != NdOp::CALL && D.Op->Opcode != NdOp::INDIR_CALL) ||
        !IsNonFrame(Op.Inputs[0]))
      return false;
    // A terminal publication cannot expose the frame to an earlier call.
    // An opaque result still requires a suffix that cannot observe it.
    if (!Block.Succs.empty() || Block.Ops.back().Opcode != NdOp::RETURN)
      return false;
    for (const auto &After :
         llvm::ArrayRef(Block.Ops).drop_front(&Op - Block.Ops.data() + 1)) {
      if (!Remaining)
        return false;
      --Remaining;
      if (safety::detail::isStackMemoryWrite(After.Opcode) ||
          After.Opcode == NdOp::CALL || After.Opcode == NdOp::INDIR_CALL ||
          After.Opcode == NdOp::BRANCH || After.Opcode == NdOp::COND_BR ||
          After.Opcode == NdOp::INDIR_BR)
        return false;
      if (After.Opcode == NdOp::INTRINSIC &&
          !isMemoryPreservingGuard(After, Target))
        return false;
      if (After.Opcode == NdOp::LOAD) {
        const auto At =
            After.NumInputs == 1 ? Offset(After.Inputs[0]) : std::nullopt;
        if (!At || *At < -limits::ir::kSourceFrameAnalysisMaxFrame ||
            *At > -int64_t(After.Output.Size))
          return false;
      }
    }
    return true;
  };
  // Native calls preserve the caller's allocated private frame under the
  // platform ABI even when the callee has no fixed declaration. Check every
  // possible argument definition that can reach a native call. Registers
  // merged after the last call cannot expose the frame to that callee.
  // Check all stores and calls so an escape before the RA save cannot be
  // forgotten when reachingStackValues sees the later exact store. Reloading
  // a private pointer into an argument still has to prove non-frame provenance.
  const auto FrameIsUnexposed = [&](const mips::GuardedCalls &Guarded,
                                    std::optional<int64_t> TransferEnd =
                                        std::nullopt) {
    for (const auto &Block : Function.Blocks)
      for (const auto &Op : Block.Ops) {
        if (TransferEnd && Op.Opcode == NdOp::STORE) {
          // No write may replace a later import slot, even on a different
          // predecessor from the one containing its runtime load.
          const auto At = Offset(Op.Inputs[0]);
          if (!At || *At >= 0 || *At + Op.Inputs[1].Size > 0 ||
              *At < -limits::ir::kSourceFrameAnalysisMaxFrame)
            return false;
          // The entire suffix is above every outgoing area and borrowed
          // range. Saving FP there cannot expose it; a later argument
          // reloaded from the same slot still needs a provenance proof.
          if (*At >= *TransferEnd)
            continue;
        }
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
            !PrivateFrameStore(Op) && !Guarded.Spills.contains(&Op) &&
            !IsNonFrame(Op.Inputs[1]) &&
            (TransferEnd || !ResultStore(Block, Op)))
          return false;
        if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
          continue;
        if (RestoreTails && Op.IsTailCall)
          continue;
        if (!Op.NumInputs || !IsNonFrame(Op.Inputs[0]))
          return false;
        const auto Signature = Calls.find(&Op);
        for (unsigned I = 1; I < Op.NumInputs; ++I) {
          const auto &Arg = Op.Inputs[I];
          const auto Bytes = Signature == Calls.end()
                                 ? Arg.Size
                                 : Signature->second.Inputs[I - 1].ValueBytes;
          if (!NonFrameBytes(Arg, 0, Bytes)) {
            const auto It = Guarded.Arguments.find(&Op);
            if (It == Guarded.Arguments.end() ||
                !llvm::is_contained(It->second.Inputs, I))
              return false;
          }
        }
      }
    return nativeArgumentsAreNonFrame(Function, NativeCalls, Guarded, Frames,
                                      TRI, Format, Graph, Remaining,
                                      IsNonFrame);
  };
  // Register-only returns never need a frame exposure proof. Cache it for
  // functions that restore the incoming link from more than one stack load.
  std::optional<bool> UnexposedFrame;
  std::optional<int64_t> BorrowEnd;
  const auto FrameIsPrivate = [&] {
    if (!UnexposedFrame) {
      UnexposedFrame = !HasCalls || FrameIsUnexposed(mips::GuardedCalls{});
      if (!*UnexposedFrame && QualifiedMemory && !PrivateStores &&
          SavedFPRs.empty() && MergeStores.empty() &&
          Format == BinaryFormat::ELF && !ImportedBuffers.empty()) {
        mips::GuardedCalls Buffers;
        auto End =
            boundedBufferEnd(Function, TRI, ImportedBuffers, ClosedPrivateStart,
                             Definitions, Buffers, Remaining);
        if (End && FrameIsUnexposed(Buffers, End)) {
          BorrowEnd = End;
          UnexposedFrame = true;
        }
      }
      if (!*UnexposedFrame && MayForward && QualifiedMemory) {
        const auto BlockEntrySP = [&](int Id) -> std::optional<int64_t> {
          const auto It = BlockSP.find(Id);
          return It == BlockSP.end() ? std::nullopt : Offset(It->second);
        };
        const auto Guarded = mips::guardedResultArguments(
            Function, NativeCalls, TRI, Format, Graph, Definitions,
            {Offset, BlockEntrySP, ClosedPrivateStart}, Remaining, IsNonFrame);
        if (!Guarded.Arguments.empty() || !Guarded.Spills.empty())
          UnexposedFrame = FrameIsUnexposed(Guarded);
        // A bounded write only protects the suffix above it. Never publish
        // this narrower fact as privacy of arbitrary spills or record fields.
        if (!*UnexposedFrame && IsByteTransferSlot && !PrivateStores &&
            SavedFPRs.empty() && MergeStores.empty() &&
            Format == BinaryFormat::ELF) {
          // A single unaccounted call invalidates the common write bound.
          size_t Count = 0;
          for (const auto &[Block, Sites] : NativeCalls)
            llvm::append_range(DestinationCalls[Block], Sites);
          for (const auto &Entry : DestinationCalls)
            Count += Entry.second.size();
          if (Count != CallCount)
            return false;
          mips::GuardedCalls Transfers;
          auto End = boundedDestinationEnd(DestinationCalls, TRI,
                                           IsByteTransferSlot, CallPrivateStart,
                                           Offset, Transfers, Remaining);
          if (End && FrameIsUnexposed(Transfers, End)) {
            BorrowEnd = End;
            UnexposedFrame = true;
          }
        }
      }
    }
    return *UnexposedFrame;
  };
  const uint16_t LinkBytes = isMIPS64(Target) ? 8 : 4;
  uint64_t EntryRegister = mipsreg::RA;
  std::function<bool(const MedVar &)> Prove = [&](const MedVar &Value) {
    if (!Remaining || Value.isConst() || Value.Size != LinkBytes ||
        Active.size() >= limits::ir::kMIPSReturnIdentityDepth)
      return false;
    --Remaining;
    const Key Identity = key(Value);
    if (const auto It = Results.find(Identity); It != Results.end())
      return It->second;
    if (!Active.insert(Identity).second)
      return false;
    const auto Definition = Definitions.find(Value);
    bool Valid = false;
    if (!Definition.Ambiguous && Value.Kind == MedVar::Reg &&
        Value.RegOff == EntryRegister &&
        safety::detail::isAuthenticatedEntryRegisterLiveIn(Function, Value)) {
      Valid = true;
    } else if (!Definition.Ambiguous && Definition.Phi &&
               Graph.hasCompleteIncoming(BlockIndices.at(Definition.Block),
                                         *Definition.Phi)) {
      Valid = llvm::all_of(Definition.Phi->Args,
                           [&](const auto &Arg) { return Prove(Arg.second); });
    } else if (!Definition.Ambiguous && Definition.Op) {
      const auto &Op = *Definition.Op;
      if (const auto *Source = mips::copiedWord(Op))
        Valid = Prove(*Source);
      else if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
               QualifiedMemory) {
        const auto At = Offset(Op.Inputs[0]);
        if (At && *At <= -int64_t(LinkBytes) &&
            *At >= -limits::ir::kSourceFrameAnalysisMaxFrame) {
          const bool Private = FrameIsPrivate();
          const auto PreservesCall = [&](const MedOp &Call, int64_t At,
                                         uint16_t Size) {
            if (!Private || (BorrowEnd && At < *BorrowEnd))
              return false;
            const auto Start = CallPrivateStart(Call);
            return Start && At >= *Start && At + Size <= 0;
          };
          const auto Reaching = safety::detail::reachingStackValues(
              StackGraph(), Definition.Block->Id,
              int(&Op - Definition.Block->Ops.data()), *At, LinkBytes, Offset,
              [&](const MedVar &V) {
                return HasCalls ? !IsNonFrame(V) : !V.isConst();
              },
              // The complete function proof already distinguishes private
              // pointer spills from escapes. Do not invalidate the same
              // slot merely because one of those private stores contains FP
              // or SP. Exact writes, overlaps and each call's outgoing area
              // are still checked by this walk and PreservesCall.
              [](const MedVar &) { return true; }, true, HasCalls && !Private,
              PreservesCall);
          // Exact stores and complete calls must preserve this private slot.
          // Escaped frame addresses, overlap and unresolved writes reject it.
          Valid = Reaching.Complete && Reaching.Reachable &&
                  !Reaching.MayBeUninitialized && !Reaching.HasUnknownWrites &&
                  !Reaching.Values.empty() &&
                  llvm::all_of(Reaching.Values, Prove);
        }
      }
    }
    Active.erase(Identity);
    Results.emplace(Identity, Valid);
    return Valid;
  };
  for (const auto *Exit : TailExits) {
    const auto *Link =
        restoredTailLink(Function, *Exit, Graph, LinkBytes, Remaining);
    if (!Link || !Prove(*Link))
      return false;
  }
  const auto RecordCall =
      [&](const MedOp &Call) -> std::optional<mips::RecordFrameCall> {
    const auto It = Calls.find(&Call);
    if (It == Calls.end() || !Call.SourceCallHint ||
        !Call.SourceCallHint->Signature.MIPSRecords)
      return std::nullopt;
    if (const auto Start = CallPrivateStart(Call))
      return mips::RecordFrameCall{*Start, It->second.NumericResultBytes};
    return std::nullopt;
  };
  const bool SingleRecordExit =
      RecordFrameMemory && Required.size() == 1 && TailReturns.empty() &&
      llvm::any_of(Calls, [](const auto &C) {
        return C.first->SourceCallHint &&
               C.first->SourceCallHint->Signature.MIPSRecords;
      });
  const bool HasStackResult =
      SingleRecordExit && llvm::any_of(Calls, [&](const auto &C) {
        const auto &Inputs = C.second.Inputs;
        if (Inputs.empty() ||
            Inputs.back().Kind != SourceABICarrierKind::IndirectResultPointer)
          return false;
        const auto &Call = *C.first;
        return Offset(Call.Inputs[Call.NumInputs - 1]).value_or(0) < 0;
      });
  for (const auto &Block : Function.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::RETURN) {
        const Site Origin{Op.Addr, Op.OriginSeq};
        if (const auto Tail = TailReturns.find(Origin);
            Tail != TailReturns.end()) {
          if (!SavedFPRs.empty() || !QualifiedTails.erase(Tail->second))
            return false;
          TailReturns.erase(Tail);
          continue;
        }
        if (!Required.erase(Origin) ||
            Op.NumInputs != SourceResultOperands + 1 + SavedFPRs.size())
          return false;
        const auto &Link = Op.Inputs[SourceResultOperands];
        const auto RecordFrame = [&] {
          return SingleRecordExit &&
                 mips::preservesRecordFrameLink(Function, Op, Target,
                                                RecordCall, Remaining);
        };
        // Follow a stack result through its exact byte range before a general
        // frame-exposure walk can exhaust the shared budget on a copy loop.
        const bool CheckRecordFirst =
            SingleRecordExit &&
            (!QualifiedMemory || HasStackResult || !FrameIsPrivate());
        const bool LinkPreserved = CheckRecordFirst
                                       ? RecordFrame() || Prove(Link)
                                       : Prove(Link) || RecordFrame();
        if (!LinkPreserved)
          return false;
        for (size_t I = 0; I < SavedFPRs.size(); ++I) {
          EntryRegister = SavedFPRs[I];
          Results.clear();
          if (!Prove(Op.Inputs[SourceResultOperands + 1 + I]))
            return false;
        }
        if (!SavedFPRs.empty()) {
          EntryRegister = mipsreg::RA;
          Results.clear();
        }
      }
  if (!Required.empty() || !TailReturns.empty() || !QualifiedTails.empty())
    return false;
  // BorrowEnd was set only after checking every call, every ordinary store
  // and the full link save. Do not expose this fact for unbounded effects.
  if (Frames) {
    Frames->NeedsCallees = false;
    Frames->NeededResultTarget = InvalidVA;
    Frames->NeededStackTarget = InvalidVA;
    if (LinearStackLeaf)
      Frames->UsesOnlyPrivateStack =
          PrivateAccesses(Function.Blocks.front(), true);
    if (BranchedStackLeaf) {
      // Require one reaching SP definition per non-entry block. A join
      // with different stack adjustments cannot borrow either arm's bounds.
      sourceCallStackPointers(Function, Target, Remaining, BlockSP);
      Frames->UsesOnlyPrivateStack =
          Remaining && llvm::all_of(Function.Blocks, [&](const MedBlock &B) {
            return PrivateAccesses(B, true);
          });
    }
  }
  const bool PrivateWord = CheckSpilledLeaf && Frames->UsesOnlyPrivateStack;
  const bool ProvedLeafWord =
      (CheckReadOnlyLeaf || PrivateWord) &&
      mips::returnsLeafWord(Function, Target, Graph, IsNonFrame, Remaining);
  if (ProvedLeafWord)
    Frames->ReturnedWord = NoMemory || PrivateWord ? WordOrigin::NonFrame
                                                   : WordOrigin::ExternalRead;
  if (CheckStackLeaf && Function.Blocks.size() > 1 && !CheckStackBounds) {
    // A leaf can leave v0 undefined and still never access the caller's
    // stack. Reuse the closed edges of a proved result, or check the
    // original blocks independently without granting any result origin.
    Frames->UsesOnlyPrivateStack =
        llvm::all_of(Function.Blocks, [&](const MedBlock &B) {
          if (!ProvedLeafWord) {
            const size_t Cost = B.Ops.size() + B.Phis.size();
            if (Function.Blocks.size() != Low.Blocks.size() || Cost > Remaining)
              return false;
            Remaining -= Cost;
            if (!mips::isClosedLeafBlock(Function, B, Target, Graph))
              return false;
          }
          return llvm::none_of(
                     B.Phis,
                     [&](const auto &Phi) { return WritesSP(Phi.Output); }) &&
                 llvm::none_of(B.Ops, [&](const MedOp &Op) {
                   return WritesSP(Op.Output) || Op.Opcode == NdOp::LOAD ||
                          Op.Opcode == NdOp::STORE ||
                          safety::detail::isAtomicMemoryAccess(Op.Opcode);
                 });
        });
  }
  if (Frames && QualifiedMemory && !SourceResultOperands && !PrivateStores &&
      SavedFPRs.empty() && DirectTails.empty() && Format == BinaryFormat::ELF &&
      llvm::any_of(ImportedPointers, [](const auto &Pointer) {
        return Pointer.Origin == MIPSImportedPointer::Allocation;
      })) {
    const auto Allocates = [&](const MedOp &Call) {
      const auto It = Calls.find(&Call);
      // A resize may keep an old buffer unrelated to the caller's arguments.
      // Only malloc and calloc have exclusively size arguments.
      return It != Calls.end() &&
             It->second.PointerOrigin == MIPSImportedPointer::Allocation &&
             Call.ScalarCallSignature &&
             !Call.ScalarCallSignature->Scalars.front().Pointer &&
             Call.Output.Size == TRI.PointerSize && IsNonFrame(Call.Output);
    };
    if (mips::returnsAllocation(Function, Target, Definitions, Graph, Allocates,
                                Remaining))
      Frames->ReturnedWord = WordOrigin::NonFrame;
  }
  if (Frames && BorrowEnd && !RestoreTails)
    Frames->WritesBelowEntry =
        llvm::all_of(Function.Blocks, [&](const MedBlock &B) {
          return llvm::all_of(B.Ops, [&](const MedOp &Op) {
            return Op.Opcode != NdOp::INDIR_BR && !Op.DoesNotReturn &&
                   !safety::detail::isAtomicMemoryAccess(Op.Opcode) &&
                   (Op.Opcode != NdOp::INTRINSIC ||
                    isMemoryPreservingGuard(Op, Target));
          });
        });
  return true;
}

} // namespace neverd
