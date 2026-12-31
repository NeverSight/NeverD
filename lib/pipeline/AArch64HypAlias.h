//===- AArch64HypAlias.h - KVM address publication footprint -----*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_AARCH64HYPALIAS_H
#define NEVERD_PIPELINE_AARCH64HYPALIAS_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxTargets.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"

#include <bit>
#include <map>
#include <set>

namespace neverd::pipeline_detail {

// A kernel symbol, its linear alias and its hyp mapping can differ numerically.
// Prove only the storage published at these occurrences. Never substitute any
// of the three pointer values for another in the code or in the address solve.
struct HypPublications {
  const LowOp *Update = nullptr;
  const LowOp *Hint = nullptr;
  const LowOp *Call = nullptr;
  uint16_t Bytes = 0;
};

inline HypPublications
aarch64HypPublications(const BinaryImage &Img, const LowFunc &F,
                       const std::map<int, size_t> &Positions,
                       const std::set<va_t> &Entries, size_t &Work,
                       bool &Exhausted) {
  const auto &K = *Img.AArch64LinuxKernel;
  const auto &[Offset, Start, Array] = K.HypAlias;
  const auto [Base, Bytes] = Array;
  if (Img.IsRelocatable || !Img.BytePatchRanges.empty() || F.AnalysisOnly ||
      !F.hasCompleteLiftCoverage() ||
      !F.UnsafeIndirectBranchAddresses.empty() || !Bytes ||
      Bytes > UINT16_MAX || Bytes % 8 || Base % 8 || Base > InvalidVA - Bytes ||
      Offset.second != 8 || Start.second != 8 ||
      (Offset.first | Start.first) % 8 || Offset.first == Start.first ||
      (K.TableSize && K.AlternativeSites.empty()))
    return {};
  auto charge = [&](size_t N) {
    if (Work < N) {
      Exhausted = true;
      return false;
    }
    Work -= N;
    return true;
  };
  if (!charge(F.Blocks.size()) || !charge(Img.Segments.size() * 4) ||
      !Img.readVA(Base, Bytes) || !Img.readVA(Offset.first, 8) ||
      !Img.readVA(Start.first, 8))
    return {};
  // Both diamonds have a single straight-line fallthrough arm and a
  // bypass edge. Take the physical order from the CFG, not block IDs.
  auto block = [&](int Id) -> const LowBlock * {
    const auto I = Positions.find(Id);
    return I == Positions.end() ? nullptr : &F.Blocks[I->second];
  };
  auto diamond = [&](const LowBlock &Arm,
                     const LowBlock &Join) -> const LowBlock * {
    if (Arm.Preds.size() != 1 || Arm.Succs.size() != 1 ||
        Arm.Succs.front() != Join.Id || Join.Preds.size() != 2 ||
        !Arm.ExceptionalPreds.empty() || !Arm.ExceptionalSuccs.empty() ||
        !Join.ExceptionalPreds.empty() ||
        !llvm::is_contained(Join.Preds, Arm.Id))
      return nullptr;
    const auto *Head = block(Arm.Preds.front());
    return Head && Head->Succs.size() == 2 && Head->hasSucc(Arm.Id) &&
                   Head->hasSucc(Join.Id) && Head->ExceptionalSuccs.empty() &&
                   llvm::is_contained(Join.Preds, Head->Id)
               ? Head
               : nullptr;
  };
  const LowBlock *Update = nullptr;
  for (const auto &B : F.Blocks) {
    if (B.Ops.empty() || B.EndAddr - B.StartAddr != 20 ||
        !K.hypVAUpdateCapability(Img, B.StartAddr))
      continue;
    if (Update)
      return {};
    Update = &B;
  }
  if (!Update || Update->Succs.size() != 1)
    return {};
  const auto &Convert = Update->Ops.front();
  const NdVar Reg = Convert.Output;
  const auto *Pass = block(Update->Succs.front());
  if (!Pass || Pass->StartAddr != Update->EndAddr ||
      Convert.Opcode != NdOp::INTRINSIC || Convert.NumInputs != 3 ||
      Convert.Inputs[0] !=
          NdVar::cst(unsigned(Intrinsic::A64_LinuxAlternativeApplied), 2) ||
      Convert.Inputs[1] != Reg || !Reg.isReg() || Reg.Size != 8 ||
      Reg.Offset < a64reg::X19 || Reg.Offset > a64reg::X28 || Reg.Offset % 8)
    return {};
  const auto *Test = diamond(*Update, *Pass);
  if (!Test || Test->EndAddr != Update->StartAddr || Test->Preds.size() != 2 ||
      Test->StartAddr < 36)
    return {};
  const auto *Linear = block(Test->Preds.front());
  if (!Linear || Linear->EndAddr != Test->StartAddr)
    Linear = block(Test->Preds.back());
  if (!Linear || Linear->EndAddr != Test->StartAddr ||
      Linear->EndAddr - Linear->StartAddr != 28 || Linear->Ops.empty())
    return {};
  const auto *Head = diamond(*Linear, *Test);
  const va_t First = Linear->StartAddr - 8;
  if (!Head || Head->EndAddr != Linear->StartAddr || Head->StartAddr > First ||
      !charge(Test->Ops.size()) || !charge(Pass->Ops.size()))
    return {};
  // kvm_ksym_ref: ADR; B.cond; two page-relative loads; ADD; SUB; ORR.
  // The two boot words form kimage_voffset + memstart_addr. Check PAGE_OFFSET
  // against the linked kernel half, never against a rebased raw load address.
  const uint8_t *Code = Img.readVA(First, 36);
  if (!Code)
    return {};
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  const auto slot = [&](unsigned I, unsigned R) -> va_t {
    const auto PC = First + 4 * I;
    const auto Page = aarch64::decodePCRelativeAddress(word(I), PC);
    const uint32_t Load = word(I + 2);
    if (!Page || !(word(I) >> 31) ||
        (Load & 0xffc003ffu) != (0xf9400000u | R << 5 | R))
      return InvalidVA;
    return *Page + ((Load >> 10) & 0xfff) * 8;
  };
  const unsigned X = Reg.Offset / 8, A = word(2) & 31, B = word(3) & 31;
  const auto VAWidth = std::bit_width(~K.LinkedTextBase.value_or(Img.Base)) + 1;
  const auto &Map = Linear->Ops.back();
  if (A == B || A == X || B == X || A == 31 || B == 31 || (word(0) & 31) != X ||
      (word(0) >> 31) ||
      aarch64::decodePCRelativeAddress(word(0), First) != Base ||
      (word(1) & ~15u) != 0x54000100u || slot(2, A) != Offset.first ||
      slot(3, B) != Start.first ||
      word(6) != (0x8b000000u | B << 16 | A << 5 | A) ||
      word(7) != (0xcb000000u | A << 16 | X << 5 | A) || VAWidth >= 64 ||
      Map.Opcode != NdOp::INT_OR || Map.Output != Reg || Map.NumInputs != 2 ||
      Map.Inputs[0] != NdVar::reg(A * 8, 8) || !Map.Inputs[1].isConst() ||
      Map.Inputs[1].Offset != (~uint64_t{0} << VAWidth))
    return {};
  // The value must survive both prefixes, including narrow register writes.
  // Ordinary BL preserves x19..x28. Unknown implicit writers do not.
  auto preserved = [&](llvm::ArrayRef<LowOp> Prefix) {
    for (const LowOp &Op : Prefix)
      if ((Op.Output.isReg() && Op.Output.Offset == Reg.Offset) ||
          Op.Opcode == NdOp::INDIR_CALL ||
          (Op.Opcode == NdOp::INTRINSIC &&
           (!Op.NumInputs ||
            Op.Inputs[0] != NdVar::cst(unsigned(Intrinsic::Mrs), 2))))
        return false;
    return true;
  };
  if (!preserved(Test->Ops))
    return {};
  // kern_hyp_va is a validated, tied five-word callback on one arm. On
  // the other arm the very same register reaches the argument move.
  const auto Ops = llvm::ArrayRef(Pass->Ops);
  const auto Move = llvm::find_if(Ops, [&](const LowOp &Op) {
    return Op.Opcode == NdOp::COPY && Op.Output == NdVar::reg(a64reg::X4, 8) &&
           Op.NumInputs == 1 && Op.Inputs[0] == Reg;
  });
  if (Move == Ops.end() || !preserved(Ops.take_front(Move - Ops.begin())))
    return {};
  const auto Tail = Ops.drop_front(Move - Ops.begin() + 1);
  HypPublications Result{&Convert, nullptr, nullptr,
                         static_cast<uint16_t>(Bytes)};
  const va_t Next = Move->Addr + 4;
  if (Tail.empty())
    return {};
  if (Tail.front().Addr == Next && Tail.front().Opcode == NdOp::INTRINSIC &&
      Tail.front().NumInputs == 2 &&
      Tail.front().Inputs[0] == NdVar::cst(unsigned(Intrinsic::Hvc), 2)) {
    Result.Call = &Tail.front();
  } else {
    // Only an optional BL __arm_smccc_sve_check may intervene. It changes
    // x0's hint, not the pointer in x4. Both the BL and HVC observe x4.
    const auto Alts = aarch64LinuxAlternativesFrom(Img, Next);
    if (Alts.empty() || Alts.front().Site != Next || Alts.front().Size != 4 ||
        Pass->EndAddr != Next + 4 || Pass->Succs.size() != 2 ||
        Tail.size() != 3 || Tail.back().Opcode != NdOp::COND_BR)
      return {};
    const auto *Hint = block(Pass->Succs.front());
    const auto *Invoke = block(Pass->Succs.back());
    if (!Hint || !Invoke)
      return {};
    if (Hint->StartAddr != Alts.front().Replacement)
      std::swap(Hint, Invoke);
    if (Hint->StartAddr != Alts.front().Replacement || Hint->Ops.size() != 2 ||
        Hint->EndAddr != Hint->StartAddr + 4 || Invoke->StartAddr != Next + 4 ||
        Invoke->Ops.empty() || diamond(*Hint, *Invoke) != Pass)
      return {};
    const auto &Call = Hint->Ops.back();
    if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
        !Call.Inputs[0].isConst())
      return {};
    const auto It = K.RoutineABIs.find(Call.Inputs[0].Offset);
    if (It == K.RoutineABIs.end() ||
        It->second != AArch64LinuxRoutineABI::SmcccSVECheck)
      return {};
    Result.Hint = &Call;
    Result.Call = &Invoke->Ops.front();
  }
  if (Result.Call->Opcode != NdOp::INTRINSIC || Result.Call->NumInputs != 2 ||
      Result.Call->Inputs[0] != NdVar::cst(unsigned(Intrinsic::Hvc), 2) ||
      !Result.Call->Inputs[1].isConst() || Result.Call->Inputs[1].Offset)
    return {};
  const va_t End = Result.Call->Addr + 4;
  if (End <= First || !charge((End - First) / 4) ||
      K.mayPatchInstructions(Img, First, Update->StartAddr) ||
      K.mayPatchInstructions(Img, Update->EndAddr, Next) ||
      K.mayPatchInstructions(Img, Result.Call->Addr, End) ||
      Img.hasUnappliedCodeRelocation(First, End - First) ||
      !K.exceptionSitesIn(First, End).empty())
    return {};
  const auto J = llvm::lower_bound(
      K.JumpLabels, First, [](const auto &L, va_t PC) { return L.Site < PC; });
  if (J != K.JumpLabels.end() && J->Site < End)
    return {};
  for (va_t PC = First + 4; PC < End; PC += 4)
    if (PC == Img.Entry || PC == F.Entry || Entries.contains(PC) ||
        F.ModuleAnalysisRoots.contains(PC) ||
        F.OrdinaryModuleAnalysisRoots.contains(PC) ||
        Img.VerifiedFunctionEntries.contains(PC) ||
        Img.RuntimeFunctionAddrs.contains(PC) ||
        Img.CodeNamedFunctionStarts.contains(PC) ||
        K.hasEmbeddedTextStart(PC) || K.isReplacementStorage(PC))
      return {};
  if (!charge(K.JumpLabels.size()) || !charge(K.Alternatives.size()) ||
      !charge(K.ReplacementTransfers.size()) ||
      !charge(K.ExceptionSites.size()) ||
      linux_arm64::hasMetadataTarget(K, First + 4, End))
    return {};
  return Result;
}

} // namespace neverd::pipeline_detail

#endif // NEVERD_PIPELINE_AARCH64HYPALIAS_H
