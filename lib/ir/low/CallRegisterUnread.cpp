//===- CallRegisterUnread.cpp - Unobserved callee register inputs --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bounded input-observation proofs independent of inferred source arguments.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ARMCallRegisters.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowInstructionOperations.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <deque>
#include <map>
#include <utility>
#include <vector>

namespace neverd {
namespace {

constexpr GPRFamilyMask AllGPRs =
    (GPRFamilyMask{1} << kX64VectorFamilyBase) - 1;

GPRFamilyMask readFamilies(const GPRReadWidths &Widths) {
  GPRFamilyMask Result = 0;
  for (unsigned I = 0; I < kX64VectorFamilyBase; ++I)
    if (Widths[I])
      Result |= GPRFamilyMask{1} << I;
  return Result;
}

struct CallerInputs {
  size_t Caller;
  GPRFamilyMask Live;
};

struct Observation {
  GPRFamilyMask Reads = 0;
  GPRFamilyMask EntryKills = 0;
  std::vector<CallerInputs> Callers;
};

bool opaqueEntry(const LocalRegisterEffect &Effect) {
  return Effect.Incomplete || Effect.Unknown || Effect.UnknownEntryReads ||
         Effect.UnknownObservers || Effect.Blocks.empty() ||
         Effect.VariadicFrom >= 0;
}

bool charge(size_t &Budget, size_t Work = 1) {
  if (Work > Budget)
    return false;
  Budget -= Work;
  return true;
}

GPRFamilyMask entryKills(const LocalRegisterEffect &Effect, size_t &Budget) {
  if (opaqueEntry(Effect))
    return 0;
  GPRFamilyMask Result = 0;
  for (const auto &Step : Effect.Blocks.front().Steps) {
    if (!Budget)
      return 0;
    --Budget;
    // Only the unconditional entry prefix is authoritative. In particular,
    // CALL's ABI output and may-write summaries are not definite writes.
    if (Step.Callee != InvalidVA || Step.UnknownCall || Step.UnknownTailCall ||
        Step.FixedArguments || Step.FixedTailCall || Step.TailCallee ||
        Step.Exits)
      break;
    Result |= Step.Kills;
  }
  return Result & AllGPRs;
}

// Track the original entry bits that can still reach each observation.
// Kills, including callee entry kills, are fixed before this walk. A direct
// call therefore needs only the intersection of its callee's eventual reads
// with the families reaching this call site.
bool collectObservations(const LocalRegisterEffect &Effect, size_t Caller,
                         const llvm::DenseMap<va_t, size_t> &Indices,
                         std::vector<Observation> &Nodes, size_t &Budget) {
  auto &Local = Nodes[Caller];
  if (opaqueEntry(Effect)) {
    Local.Reads = AllGPRs;
    return true;
  }
  if (!charge(Budget, Effect.Blocks.size()))
    return false;
  for (const auto &Block : Effect.Blocks) {
    if (!charge(Budget, Block.Succs.size()))
      return false;
    for (size_t S : Block.Succs)
      if (S >= Effect.Blocks.size()) {
        Local.Reads = AllGPRs;
        return true;
      }
  }

  struct BlockInputs {
    GPRFamilyMask Reached = 0, Pending = 0;
  };
  std::vector<BlockInputs> Inputs(Effect.Blocks.size());
  Inputs.front() = {AllGPRs, AllGPRs};
  std::deque<size_t> Work{0};
  llvm::SmallDenseMap<size_t, GPRFamilyMask, 8> Calls;
  while (!Work.empty()) {
    if (!charge(Budget))
      return false;
    const size_t B = Work.front();
    Work.pop_front();
    GPRFamilyMask Live = std::exchange(Inputs[B].Pending, 0);
    const auto &Block = Effect.Blocks[B];
    for (const auto &Step : Block.Steps) {
      if (!Live)
        break;
      if (!charge(Budget))
        return false;
      Local.Reads |= readFamilies(Step.Reads) & Live;
      // A pushed argument a call may read as a stack argument
      // (RegisterStep::SlotRead) is read for this proof.
      if (Step.SlotRead >= 0)
        Local.Reads |=
            (GPRFamilyMask{1} << Effect.SlotReads[Step.SlotRead].Family) & Live;
      if (Step.UnknownCall || Step.UnknownTailCall || Step.FixedArguments ||
          Step.FixedTailCall) {
        Local.Reads |= Live;
        Live = 0;
      } else if (Step.Callee != InvalidVA) {
        const auto Target = Indices.find(Step.Callee);
        if (Target == Indices.end()) {
          Local.Reads |= Live;
          Live = 0;
        } else {
          Calls[Target->second] |= Live;
          Live &= ~Nodes[Target->second].EntryKills;
        }
      } else {
        Live &= ~Step.Kills;
      }
      if (Step.Exits || Step.TailCallee)
        Live = 0;
    }
    if (!Live)
      continue;
    if (!charge(Budget, Block.Succs.size()))
      return false;
    for (size_t S : Block.Succs) {
      auto &Next = Inputs[S];
      const auto Added = Live & ~Next.Reached;
      if (!Added)
        continue;
      if (!Next.Pending)
        Work.push_back(S);
      Next.Pending |= Added;
      Next.Reached |= Added;
    }
  }
  for (const auto &[Callee, Live] : Calls)
    if (const auto Needed = Live & ~Local.Reads)
      Nodes[Callee].Callers.push_back({Caller, Needed});
  return true;
}

std::map<va_t, GPRFamilyMask>
proveUnreadInputs(const LocalRegisterEffectRefs &Funcs,
                  GPRFamilyMask Candidates, GPRFamilyMask ReturnRegisters,
                  size_t Budget) {
  if (!charge(Budget, Funcs.size()))
    return {};
  llvm::DenseMap<va_t, size_t> Indices;
  Indices.reserve(Funcs.size());
  std::vector<Observation> Nodes(Funcs.size());
  size_t I = 0;
  for (const auto &[Entry, Effect] : Funcs) {
    if (!Effect)
      return {};
    Indices.try_emplace(Entry, I);
    Nodes[I++].EntryKills = entryKills(*Effect, Budget);
  }
  I = 0;
  for (const auto &[Entry, Effect] : Funcs)
    if (!collectObservations(*Effect, I++, Indices, Nodes, Budget))
      return {};

  // Grow the least fixed point, including recursive call components. Only
  // newly observed bits propagate. Callee changes never rescan a caller CFG.
  std::deque<size_t> Work;
  std::vector<GPRFamilyMask> Pending(Nodes.size());
  for (I = 0; I < Nodes.size(); ++I)
    if (Nodes[I].Reads && !Nodes[I].Callers.empty()) {
      Pending[I] = Nodes[I].Reads;
      Work.push_back(I);
    }
  while (!Work.empty()) {
    const size_t Callee = Work.front();
    Work.pop_front();
    const auto Reads = std::exchange(Pending[Callee], 0);
    if (!charge(Budget, Nodes[Callee].Callers.size()))
      return {};
    for (const auto &[Caller, Live] : Nodes[Callee].Callers) {
      const auto Added = Live & Reads & ~Nodes[Caller].Reads;
      if (!Added)
        continue;
      Nodes[Caller].Reads |= Added;
      if (Nodes[Caller].Callers.empty())
        continue;
      if (!Pending[Caller])
        Work.push_back(Caller);
      Pending[Caller] |= Added;
    }
  }
  std::map<va_t, GPRFamilyMask> Unread;
  I = 0;
  for (const auto &[Entry, Effect] : Funcs) {
    const auto &Proof = Nodes[I++];
    // Return transport is not represented as an observation. Admit those
    // families only when the complete entry prefix destroys their entry bits.
    if (const auto Mask =
            Candidates & ~(ReturnRegisters & ~Proof.EntryKills) & ~Proof.Reads)
      Unread.emplace_hint(Unread.end(), Entry, Mask);
  }
  return Unread;
}

/// Project physical ARM argument reads into the register-flow solver. Keep
/// one step per block between calls: a read before a definite write always
/// observes the incoming word, even if it only takes a byte of that word.
bool armArgumentEffect(const LowFunc &Func, LocalRegisterEffect &Effect,
                       size_t &Budget) {
  if (Func.AnalysisOnly ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Func)) ||
      Func.Blocks.empty() || Func.Blocks.front().StartAddr != Func.Entry ||
      !charge(Budget, Func.Blocks.size()))
    return false;
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  const auto Registers = TRI.IntParamRegs;
  llvm::DenseMap<int, size_t> Index;
  for (const auto &[I, Block] : llvm::enumerate(Func.Blocks))
    Index.try_emplace(Block.Id, I);
  Effect.Blocks.resize(Func.Blocks.size());
  for (const auto &[I, Block] : llvm::enumerate(Func.Blocks)) {
    if (!Block.hasInstructionBoundaries() || !Block.ExceptionalSuccs.empty() ||
        !charge(Budget, Block.Ops.size()) ||
        !charge(Budget, Block.Succs.size()) ||
        !charge(Budget, Block.InstructionBoundaries.size()))
      return false;
    auto &Flow = Effect.Blocks[I];
    for (int Id : Block.Succs) {
      const auto Found = Index.find(Id);
      if (Found == Index.end())
        return false;
      Flow.Succs.push_back(Found->second);
    }
    const auto &Last = Block.InstructionBoundaries.back();
    if (Block.Succs.empty() && Last.Control != LowInstructionControl::Return &&
        Last.Control != LowInstructionControl::TailCall)
      return false;
    if (Last.Control == LowInstructionControl::Branch &&
        hasLowInstructionControlFlag(Last.ControlFlags,
                                     LowInstructionControlFlag::Conditional) &&
        Block.Succs.size() != 2)
      return false;

    RegisterStep Step;
    for (const auto &Insn : Block.InstructionBoundaries) {
      const auto Ops = checkedInstructionOperations(Block, Insn);
      if (!Ops || Insn.Control == LowInstructionControl::Terminator)
        return false;
      const bool Guarded = hasLowInstructionControlFlag(
          Insn.ControlFlags, LowInstructionControlFlag::Conditional);
      for (const LowOp &Op : *Ops) {
        if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_BR ||
            Op.Opcode == NdOp::INDIR_CALL)
          return false;
        for (unsigned N = 0; N < Op.NumInputs; ++N) {
          const NdVar &V = Op.Inputs[N];
          if (!V.isReg())
            continue;
          for (const auto &[K, Reg] : llvm::enumerate(Registers))
            if (!(Step.Kills & (GPRFamilyMask{1} << K)) &&
                V.Offset < Reg + TRI.PointerSize &&
                (V.Offset >= Reg || Reg - V.Offset < V.Size))
              Step.Reads[K] = TRI.PointerSize;
        }
        if (Op.Opcode == NdOp::CALL) {
          if (Guarded || !Op.NumInputs || !Op.Inputs[0].isConst() ||
              !charge(Budget))
            return false;
          Flow.Steps.push_back(Step);
          Step = {};
          Step.Callee = Op.Inputs[0].Offset;
          Step.TailCallee = Insn.Control == LowInstructionControl::TailCall;
          Flow.Steps.push_back(Step);
          Step = {};
          continue;
        }
        if (!Guarded && Op.Output.isReg() && Op.Output.Size == TRI.PointerSize)
          for (const auto &[K, Reg] : llvm::enumerate(Registers))
            if (Op.Output.Offset == Reg)
              Step.Kills |= GPRFamilyMask{1} << K;
      }
    }
    Flow.Steps.push_back(Step);
  }
  return true;
}

} // namespace

std::map<va_t, GPRFamilyMask>
proveUnreadCallRegisters(const LocalRegisterEffectRefs &Funcs) {
  // The register-flow body deliberately omits implicit return transport and
  // ordinary SP accesses. Never publish their absence as an observation proof.
  const auto &TRI = getTargetRegInfo(Arch::X64);
  GPRFamilyMask Candidates = AllGPRs;
  GPRFamilyMask ReturnRegisters = 0;
  for (unsigned Family = 0; Family < kX64VectorFamilyBase; ++Family) {
    const uint64_t Register = Family * sizeof(uint64_t);
    if (TRI.isStackPointer(Register) || TRI.isReturnControlReg(Register))
      Candidates &= ~(GPRFamilyMask{1} << Family);
    else if (TRI.isReturnReg(Register) ||
             llvm::is_contained(TRI.IntReturnRegs, Register))
      ReturnRegisters |= GPRFamilyMask{1} << Family;
  }
  return proveUnreadInputs(Funcs, Candidates, ReturnRegisters,
                           limits::ir::kCallRegisterUnreadWork);
}

std::map<va_t, GPRFamilyMask>
armUnreadTailArguments(llvm::ArrayRef<LowFunc> Functions,
                       llvm::function_ref<LowFunc(va_t)> ReadOmitted) {
  // The argument PHI proof only runs on functions containing a selection.
  // Check for a tail first, before looking through any operations.
  std::map<va_t, const LowFunc *> Targets;
  for (const LowFunc &F : Functions) {
    bool HasSelect = false;
    for (const LowBlock &Block : F.Blocks) {
      if (!Block.hasInstructionBoundaries())
        continue;
      const auto &Last = Block.InstructionBoundaries.back();
      if (Last.Control != LowInstructionControl::TailCall)
        continue;
      if (!HasSelect) {
        HasSelect = llvm::any_of(F.Blocks, [](const LowBlock &B) {
          return llvm::any_of(
              B.Ops, [](const LowOp &Op) { return Op.Opcode == NdOp::SELECT; });
        });
        if (!HasSelect)
          break;
      }
      if (const auto Ops = checkedInstructionOperations(Block, Last))
        for (const LowOp &Op : *Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
            Targets.try_emplace(Op.Inputs[0].Offset, nullptr);
    }
  }
  if (Targets.empty())
    return {};
  for (const LowFunc &F : Functions)
    if (auto Found = Targets.find(F.Entry); Found != Targets.end())
      Found->second = &F;
  size_t Budget = limits::ir::kCallRegisterUnreadWork;
  if (!charge(Budget, Targets.size()))
    return {};
  std::vector<LocalRegisterEffect> Effects;
  Effects.reserve(Targets.size());
  LocalRegisterEffectRefs Refs;
  for (const auto &[Entry, Body] : Targets) {
    LowFunc Omitted;
    if (!Body)
      Omitted = ReadOmitted(Entry);
    const LowFunc &F = Body ? *Body : Omitted;
    if (F.Entry != Entry || F.Blocks.empty())
      continue;
    auto &Effect = Effects.emplace_back();
    if (armArgumentEffect(F, Effect, Budget))
      Refs.emplace_hint(Refs.end(), Entry, &Effect);
    else
      Effects.pop_back();
    if (!Budget)
      return {};
  }
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  GPRFamilyMask Candidates = 0, Returns = 0;
  for (const auto &[K, Reg] : llvm::enumerate(TRI.IntParamRegs)) {
    Candidates |= GPRFamilyMask{1} << K;
    if (TRI.isReturnReg(Reg))
      Returns |= GPRFamilyMask{1} << K;
  }
  return proveUnreadInputs(Refs, Candidates, Returns, Budget);
}

} // namespace neverd
