//===- AArch64StoredCallbacks.h - Joined callback publications ---*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_AARCH64STOREDCALLBACKS_H
#define NEVERD_PIPELINE_AARCH64STOREDCALLBACKS_H

#include "neverd/ArchSupport.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxTargets.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <map>
#include <set>

namespace neverd::pipeline_detail {

/// The linker can relax just one arm of a callback choice to ADR. ADRP
/// alone is deliberately not an address root. Before narrowing an escape
/// at the join, recover *every* incoming value, including unrelaxed arms.
/// This is evidence for the store only, never a new register fact.
inline llvm::SmallVector<va_t, 4> aarch64StoredCallbacks(
    const BinaryImage &Img, const LowFunc &F, const LowBlock &Join,
    size_t StoreIndex, const NdVar &Reg, const std::map<int, size_t> &Positions,
    const std::set<va_t> &Entries, size_t &Work, bool &Exhausted) {
  const auto &K = *Img.AArch64LinuxKernel;
  if (Img.Arch != Arch::AArch64 || Img.IsRelocatable ||
      !Img.BytePatchRanges.empty() || F.AnalysisOnly ||
      !F.hasCompleteLiftCoverage() ||
      !F.UnsafeIndirectBranchAddresses.empty() || !Reg.isReg() ||
      Reg.Size != 8 || Reg.Offset > a64reg::X30 || Join.Preds.size() < 2 ||
      Join.Preds.size() > ::neverd::limits::pipeline::
                              kPipelineLowIRMaxExactAddressAlternatives ||
      !Join.ExceptionalPreds.empty() || Join.InstructionBoundaries.empty() ||
      Join.StartAddr % 4 || Join.StartAddr > InvalidVA - 4 ||
      Join.InstructionBoundaries.front().Address != Join.StartAddr ||
      Join.InstructionBoundaries.front().FirstOp != 0 ||
      StoreIndex >= Join.InstructionBoundaries.front().OpCount ||
      Join.InstructionBoundaries.front().Size != 4 ||
      hasLowInstructionControlFlag(
          Join.InstructionBoundaries.front().ControlFlags,
          LowInstructionControlFlag::InstructionGuard) ||
      (K.TableSize && K.AlternativeSites.empty()))
    return {};
  auto charge = [&](size_t N) {
    if (N > Work) {
      Exhausted = true;
      return false;
    }
    Work -= N;
    return true;
  };
  // Either lane of an STP may publish a callback. A register definition
  // earlier in this instruction would invalidate the incoming value.
  if (!charge(StoreIndex))
    return {};
  for (size_t I = 0; I < StoreIndex; ++I) {
    const auto &Op = Join.Ops[I];
    if (Op.Output.isReg() ||
        (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ADD &&
         Op.Opcode != NdOp::INT_SUB && Op.Opcode != NdOp::STORE))
      return {};
  }
  // No patch, live alternate entry or incoming fixup can bypass part of
  // the materialization. An entry at the definition itself is harmless.
  auto fixed = [&](va_t First, va_t End, bool IsDefinition) {
    const va_t Interior = First + (IsDefinition ? 4 : 0);
    if (K.mayPatchInstructions(Img, First, End) ||
        Img.hasUnappliedCodeRelocation(First, End - First) ||
        !K.exceptionSitesIn(First, End).empty())
      return false;
    const auto J =
        llvm::lower_bound(K.JumpLabels, First,
                          [](const auto &L, va_t PC) { return L.Site < PC; });
    if (J != K.JumpLabels.end() && J->Site < End)
      return false;
    for (va_t PC = First; PC < End; PC += 4) {
      if (K.isReplacementStorage(PC))
        return false;
      if (PC >= Interior &&
          (PC == F.Entry || PC == Img.Entry || Entries.contains(PC) ||
           F.ModuleAnalysisRoots.contains(PC) ||
           F.OrdinaryModuleAnalysisRoots.contains(PC) ||
           Img.VerifiedFunctionEntries.contains(PC) ||
           Img.RuntimeFunctionAddrs.contains(PC) ||
           Img.CodeNamedFunctionStarts.contains(PC) ||
           K.hasEmbeddedTextStart(PC)))
        return false;
    }
    return Interior == End ||
           (charge(K.JumpLabels.size()) && charge(K.Alternatives.size()) &&
            charge(K.ReplacementTransfers.size()) &&
            charge(K.ExceptionSites.size()) &&
            !linux_arm64::hasMetadataTarget(K, Interior, End));
  };
  llvm::SmallVector<va_t, 4> Targets;
  for (int ID : Join.Preds) {
    const auto It = Positions.find(ID);
    if (It == Positions.end())
      return {};
    const auto &P = F.Blocks[It->second];
    if (P.Succs.size() != 1 || !P.hasSucc(Join.Id) ||
        !P.ExceptionalPreds.empty() || !P.ExceptionalSuccs.empty() ||
        P.Ops.empty() || P.EndAddr <= P.StartAddr || P.EndAddr % 4 ||
        (P.EndAddr != Join.StartAddr && P.Ops.back().Opcode != NdOp::BRANCH))
      return {};
    va_t End = P.EndAddr;
    const LowOp *Add = nullptr;
    va_t Target = InvalidVA;
    for (const auto &I : llvm::reverse(P.InstructionBoundaries)) {
      if (!charge(1) || End < 4 || I.Address != End - 4 || I.Size != 4 ||
          I.Address < P.StartAddr || !I.OpCount || I.FirstOp >= P.Ops.size() ||
          I.OpCount > P.Ops.size() - I.FirstOp ||
          hasLowInstructionControlFlag(
              I.ControlFlags, LowInstructionControlFlag::InstructionGuard))
        return {};
      End = I.Address;
      const auto &Op = P.Ops[I.FirstOp + I.OpCount - 1];
      if (Op.Addr != End)
        return {};
      if (I.OpCount == 1 && Op.Opcode == NdOp::BRANCH && &Op == &P.Ops.back() &&
          Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
          Op.Inputs[0].Offset == Join.StartAddr)
        continue;
      if (I.OpCount == 1 && Op.Opcode == NdOp::NOP)
        continue;
      if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ADD) ||
          !Op.Output.isReg() || Op.Output.Size != 8)
        return {};
      // An ADD immediate may also copy its sources to temporaries. No
      // earlier operation of this instruction may write a register.
      if (!charge(I.OpCount))
        return {};
      for (size_t N = 0; N + 1 < I.OpCount; ++N) {
        const auto &Tmp = P.Ops[I.FirstOp + N];
        if (Tmp.Opcode != NdOp::COPY || Tmp.Output.isReg())
          return {};
      }
      if (Op.Output != Reg)
        continue;
      if (Op.Opcode == NdOp::INT_ADD && !Add && Op.NumInputs == 2 &&
          Op.Inputs[0] == Reg && Op.Inputs[1].isConst() &&
          Op.Inputs[1].Offset < kPageSize4K) {
        Add = &Op;
        continue;
      }
      if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst() || Op.Inputs[0].Size != 8)
        return {};
      const auto &Base = Op.Inputs[0];
      if (!Add && Base.Provenance == ConstantAddressProvenance::Address)
        Target = Base.Offset;
      else if (Add && Add->Addr == End + 4 && Base.Offset % kPageSize4K == 0 &&
               Base.Provenance == ConstantAddressProvenance::AddressFragment)
        Target = Base.Offset + Add->Inputs[1].Offset;
      break;
    }
    // Linked ELF supplies ordinary function symbols to the module entry
    // index. The flat Image supplies compressed kallsyms text starts.
    if (Target == InvalidVA || Target % 4 ||
        (!Entries.contains(Target) && !K.hasEmbeddedTextStart(Target)) ||
        Img.DataInCode.contains(Target) ||
        Img.isFunctionContinuationAt(Target) ||
        K.isReplacementStorage(Target) || !fixed(End, P.EndAddr, true))
      return {};
    Targets.push_back(Target);
  }
  if (!fixed(Join.StartAddr, Join.StartAddr + 4, false))
    return {};
  return Targets;
}

} // namespace neverd::pipeline_detail

#endif // NEVERD_PIPELINE_AARCH64STOREDCALLBACKS_H
