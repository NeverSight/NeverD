//===- AArch64DispatchDomain.h - Relative dispatch proofs -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared ownership and register evidence for AArch64 relative tables.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_JUMPTABLE_AARCH64DISPATCHDOMAIN_H
#define NEVERD_IR_LOW_JUMPTABLE_AARCH64DISPATCHDOMAIN_H

#include "neverd/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::guard_detail {

// Match the entire non-flag-setting register update, not a position
// formerly occupied by copies of the flag operands. A W write must
// update the corresponding X register and nothing else.
inline bool simpleDispatchUpdate(const auto &Ops, NdOp Opcode) {
  if (Ops.empty())
    return false;
  const auto &Update = Ops.front();
  if (Update.Opcode != Opcode || Update.NumInputs != 2 ||
      !Update.Output.isReg() || !Update.Inputs[0].isReg() ||
      Update.Inputs[0].Size != Update.Output.Size ||
      !Update.Inputs[1].isConst())
    return false;
  if (Update.Output.Size == 8)
    return Ops.size() == 1;
  if (Update.Output.Size != 4 || Ops.size() != 2)
    return false;
  const auto &Extend = Ops.back();
  return Extend.Opcode == NdOp::INT_ZEXT && Extend.NumInputs == 1 &&
         Extend.Inputs[0] == Update.Output && Extend.Output.isReg() &&
         Extend.Output.Size == 8 &&
         Extend.Output.Offset == Update.Output.Offset;
}

inline bool signedRelativeDispatch(const auto &T) {
  return T.EntrySize == 4 && (!T.EntryStride || T.EntryStride == 4) &&
         T.EntryScale == 1 && T.HasBaseAddr && T.HasTargetBase &&
         T.IsRelative && T.IsSigned && !T.RelocAbsolute && !T.PreScaledIndex &&
         !T.NormBase && !T.NormShift && T.Stride == 1 &&
         T.ExplicitTargets.empty() && T.TableLoadSeq == 0;
}

/// No primary or dynamically selectable instruction may disagree with the
/// private decode of an as-yet undiscovered case. The decoder never extends
/// the real CFG; publication still belongs to the ordinary table resolver.
inline bool fixedDispatchInstructions(const BinaryImage &Img, va_t First,
                                      va_t End, bool Indexed) {
  if ((Img.Entry > First && Img.Entry < End) ||
      !Img.isCodeRange(First, End - First))
    return false;
  if (const auto *K = Img.AArch64LinuxKernel.get()) {
    const auto Text = std::upper_bound(K->EmbeddedTextStarts.begin(),
                                       K->EmbeddedTextStarts.end(), First);
    if (Text != K->EmbeddedTextStarts.end() && *Text < End)
      return false;
    const auto B = std::lower_bound(
        K->JumpLabels.begin(), K->JumpLabels.end(), First,
        [](const auto &Item, va_t PC) { return Item.Site < PC; });
    if (K->mayPatchInstructions(Img, First, End) ||
        (B != K->JumpLabels.end() && B->Site < End) ||
        !K->exceptionSitesIn(First, End).empty())
      return false;
  } else if (Img.hasBytePatchIn(First, End - First))
    return false;
  // Reject any separately described function, including an alias rooted
  // in the middle of an arm. KnownCodeRanges is sorted by start.
  const auto Next = std::upper_bound(
      Img.KnownCodeRanges.begin(), Img.KnownCodeRanges.end(), First,
      [](va_t PC, const auto &Range) { return PC < Range.first; });
  if (Next != Img.KnownCodeRanges.end() && Next->first < End)
    return false;
  if (!Indexed)
    for (const auto &Sym : Img.Symbols)
      if (Sym.IsFunc && Sym.Addr > First && Sym.Addr < End)
        return false;
  const auto Unapplied = Img.UnappliedCodeRelocations.lower_bound(First);
  return Unapplied == Img.UnappliedCodeRelocations.end() ||
         Unapplied->first >= End;
}

inline bool closedDispatchRegion(const BinaryImage &Img, va_t Source, va_t End,
                                 const auto &Insns,
                                 const ExecutableCodeOwnerIndex *Owners,
                                 const auto &InsideRoot, const auto &Charge,
                                 va_t SlotSource = InvalidVA) {
  const auto *Kernel = Img.AArch64LinuxKernel.get();
  // Prepay the bounded private decode and all ordinary incoming edges.
  // Only a table with individually checked slots may enter the region.
  const size_t Words = (End - Source) / 4;
  const bool Indexed = Owners && Owners->fragmentLookupWork(Img);
  if (!Charge(Words * 8192) || !Charge(Img.Segments.size(), 16) ||
      !Charge(Img.Sections.size(), 16) || !Charge(Insns.size(), 16) ||
      !Charge(Img.BytePatchRanges.size(), 2) ||
      (Kernel && Kernel->AlternativeSites.empty() &&
       !Charge(Kernel->TableSize / 4)) ||
      (!Indexed && !Charge(Img.Symbols.size(), 2)) ||
      !fixedDispatchInstructions(Img, Source, End, Indexed))
    return false;
  for (va_t PC = Source + 4; PC < End; PC += 4)
    if (InsideRoot(PC) || Img.DataInCode.count(PC) ||
        (Indexed && Img.hasFunctionSymbolAt(PC, Owners)) ||
        Img.RuntimeFunctionAddrs.count(PC) ||
        Img.VerifiedFunctionEntries.count(PC) ||
        (Img.AArch64LinuxKernel &&
         Img.AArch64LinuxKernel->isReplacementStorage(PC)))
      return false;
  for (const auto &[PC, R] : Insns) {
    if (PC >= Source && PC < End)
      continue;
    if (R.BranchTarget > Source && R.BranchTarget < End)
      return false;
    if (!Charge(R.JumpTableTargets.size()))
      return false;
    if (PC == SlotSource)
      continue;
    for (va_t T : R.JumpTableTargets)
      if (T > Source && T < End)
        return false;
  }
  return true;
}

// A dense switch can select a suffix of another switch's input domain:
// for example, cases 0/1 leave, cases 2..N fall through a sequence of
// register saves and then dispatch on i - 2. Use the *ordered* targets
// of a previously authenticated load. The size of adjacent storage is
// never a domain bound.
inline std::optional<uint32_t>
fallthroughSuffixBound(const BinaryImage &Img, va_t Branch, const auto &Info,
                       const auto &Insns, const auto &Resolved,
                       const ExecutableCodeOwnerIndex *Owners,
                       const auto &InsideRoot, const auto &Charge) {
  const auto Lane = Info.IndexValueAtUse;
  const va_t BiasPC = Info.IndexUseAddr;
  if (!Lane.isReg() || Lane.Size != 4 || BiasPC >= Info.TableLoadAddr ||
      Branch > InvalidVA - 4 || Branch - Info.TableLoadAddr != 8 ||
      !signedRelativeDispatch(Info) || !Info.RuntimeSlotIndices.empty() ||
      Resolved.empty())
    return {};
  const auto Update = Insns.find(BiasPC);
  if (Update == Insns.end() ||
      !simpleDispatchUpdate(Update->second.Ops, NdOp::INT_SUB) ||
      Update->second.Ops.back().Seq != Info.IndexUseSeq)
    return {};
  const auto &Sub = Update->second.Ops.front();
  if (Sub.Output != Lane || Sub.Inputs[0] != Lane || !Sub.Inputs[1].Offset)
    return {};
  const auto Bias = Sub.Inputs[1].Offset;
  auto Prev = Resolved.lower_bound(BiasPC);
  if (Prev == Resolved.begin())
    return {};
  const auto &[Source, T] = *--Prev;
  if (!signedRelativeDispatch(T) || !T.IndexDomainAuthenticated ||
      T.IndexValueAtUse.Offset != Lane.Offset || !T.IndexValueAtUse.isReg() ||
      Source - T.TableLoadAddr != 8 || T.MaxEntries <= Bias ||
      T.MaxEntries - Bias < limits::kMinJumpTableEntries ||
      (Info.MaxEntries && Info.MaxEntries < T.MaxEntries - Bias) ||
      Branch - T.TableLoadAddr > limits::kMaxPathEmulationOps * 4 ||
      !Charge(T.MaxEntries, 8))
    return {};
  // A solver may have materialized even a full dense domain. A
  // sparse or permuted vector would change the meaning of slot i.
  if (!T.RuntimeSlotIndices.empty()) {
    if (T.RuntimeSlotIndices.size() != T.MaxEntries)
      return {};
    for (uint32_t I = 0; I < T.MaxEntries; ++I)
      if (T.RuntimeSlotIndices[I] != I)
        return {};
  }
  const auto PrevInsn = Insns.find(Source);
  if (PrevInsn == Insns.end())
    return {};
  const auto &Slots = PrevInsn->second.JumpTableTargets;
  if (Slots.size() != T.MaxEntries)
    return {};
  const va_t First = *std::min_element(Slots.begin() + Bias, Slots.end());
  if (First < Source + 8 || First > BiasPC)
    return {};
  for (size_t I = 0; I < Slots.size(); ++I) {
    const auto Target = Slots[I];
    if (I < Bias ? (Target >= First && Target <= Branch)
                 : (Target < First || Target > BiasPC))
      return {};
  }
  // No entry by fallthrough, another table or a second code root. Exempt
  // only the prior transfer whose *every* slot we just checked.
  const auto Before = Insns.find(First - 4);
  if (Before == Insns.end() || Before->second.Ops.size() != 1 ||
      Before->second.Ops[0].Opcode != NdOp::BRANCH ||
      Before->second.IsInstructionGuard ||
      (Before->second.BranchTarget >= First &&
       Before->second.BranchTarget <= Branch) ||
      !closedDispatchRegion(Img, First - 4, Branch + 4, Insns, Owners,
                            InsideRoot, Charge, Source) ||
      !closedDispatchRegion(Img, T.TableLoadAddr, Source + 4, Insns, Owners,
                            InsideRoot, Charge))
    return {};
  const auto SameIndex = [&](va_t PC) {
    const auto It = Insns.find(PC);
    if (It == Insns.end() || It->second.Ops.empty())
      return false;
    const auto &Load = It->second.Ops[0];
    return Load.Opcode == NdOp::INTRINSIC && Load.NumInputs == 4 &&
           Load.Inputs[0].Offset ==
               unsigned(Intrinsic::A64_LoadRegisterOffset) &&
           Load.Inputs[2].isReg() && Load.Inputs[2].Offset == Lane.Offset;
  };
  if (!SameIndex(T.TableLoadAddr) || !SameIndex(Info.TableLoadAddr))
    return {};
  for (va_t PC = T.TableLoadAddr; PC <= Branch;
       PC = PC == Source ? First : PC + 4) {
    const auto I = Insns.find(PC);
    if (I == Insns.end() || I->second.IsCall || I->second.IsInstructionGuard ||
        I->second.IsOpaqueTerminator ||
        (I->second.IsBranch && PC != Source && PC != Branch))
      return {};
    for (const auto &Op : I->second.Ops) {
      if (Op.Output.isReg() && Op.Output.Offset == Lane.Offset && PC != BiasPC)
        return {};
      if (Op.Opcode == NdOp::INTRINSIC && PC != T.TableLoadAddr &&
          PC != Info.TableLoadAddr &&
          Op.Inputs[0].Offset != unsigned(Intrinsic::Mrs) &&
          Op.Inputs[0].Offset != unsigned(Intrinsic::Msr))
        return {};
    }
  }
  return uint32_t(T.MaxEntries - Bias);
}

} // namespace neverd::guard_detail

#endif // NEVERD_IR_LOW_JUMPTABLE_AARCH64DISPATCHDOMAIN_H
