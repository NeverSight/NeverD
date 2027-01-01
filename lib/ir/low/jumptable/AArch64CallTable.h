//===- AArch64CallTable.h - Private dispatch inputs ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// An inlined switch can lose its range comparison when every call to a
/// local routine passes a bounded selector. Reuse the caller proof, never
/// the number of readable offsets, before admitting the ordinary case edges.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_JUMPTABLE_AARCH64CALLTABLE_H
#define NEVERD_IR_LOW_JUMPTABLE_AARCH64CALLTABLE_H

#include "../AArch64/UnsignedGuard.h"
#include "AArch64DispatchDomain.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"

#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::guard_detail {

inline std::optional<uint32_t> privateCallPrefix(
    const BinaryImage &Img, va_t Entry, va_t Branch, const auto &Info,
    const auto &Insns, const ExecutableCodeOwnerIndex *Owners,
    const auto &InsideRoot, const auto &CallerRoot, aarch64::CallerLift Lift,
    const auto &Charge, const auto &Targets) {
  // The selector is copied at entry, not merely read from an argument
  // register somewhere in the body. Neither a later write nor an entry
  // past the copy may bypass this definition.
  if (!Img.AArch64LinuxKernel || Info.IndexUseAddr != Entry ||
      Info.IndexUseSeq != 1 || !Info.IndexValueAtUse.isReg() ||
      Info.IndexValueAtUse.Size != 4 || !signedRelativeDispatch(Info) ||
      Info.TargetBase <= Entry || Info.TargetBase >= Info.TableLoadAddr ||
      Info.TableLoadAddr - Info.TargetBase != 4 ||
      Info.TableLoadAddr >= Branch || Branch - Info.TableLoadAddr < 8 ||
      Branch > InvalidVA - 4 ||
      Branch - Entry > limits::kMaxPathEmulationOps * 4 ||
      !Info.RuntimeSlotIndices.empty())
    return {};
  auto First = Insns.find(Entry);
  if (First == Insns.end() || First->second.Ops.size() != 2 ||
      First->second.IsInstructionGuard)
    return {};
  const auto &Copy = First->second.Ops.front();
  const auto &Extend = First->second.Ops.back();
  if (Copy.Opcode != NdOp::COPY || Copy.Output != Info.IndexValueAtUse ||
      Extend.Opcode != NdOp::INT_ZEXT || Extend.Inputs[0] != Copy.Output ||
      !Extend.Output.isReg() || Extend.Output.Size != 8 ||
      Extend.Output.Offset != Copy.Output.Offset)
    return {};
  const NdVar Argument = Copy.Inputs[0];
  if (!Argument.isReg() || Argument.Size != 4 || Argument.Offset > a64reg::X7)
    return {};

  const auto &K = *Img.AArch64LinuxKernel;
  if (!closedDispatchRegion(Img, Entry, Branch + 4, Insns, Owners, InsideRoot,
                            Charge))
    return {};
  NdVar Anchor;
  for (va_t PC = Entry + 4; PC <= Branch; PC += 4) {
    const auto It = Insns.find(PC);
    if (It == Insns.end() || It->second.IsInstructionGuard ||
        (PC != Branch && It->second.IsBranch) || It->second.IsCall ||
        It->second.IsOpaqueTerminator)
      return {};
    const auto &Ops = It->second.Ops;
    if (!Charge(Ops.size(), 4) || Ops.empty())
      return {};
    if (PC < Info.TableLoadAddr)
      for (const auto &Op : Ops)
        if (Op.Output.isReg() && Op.Output.Offset == Copy.Output.Offset)
          return {};
    // Only ADR self; LDRSW; ADD into the same register uses an internal
    // code address as a non-escaping base for the table offsets.
    if (PC == Info.TargetBase) {
      const auto &Adr = Ops.front();
      if (Ops.size() != 1 || Adr.Opcode != NdOp::COPY ||
          !Adr.Inputs[0].isConst() || Adr.Inputs[0].Offset != PC ||
          !Adr.Output.isReg() || Adr.Output.Size != 8)
        return {};
      Anchor = Adr.Output;
    } else if (PC == Info.TableLoadAddr) {
      const auto &Mem = Ops.front();
      if (Mem.Opcode != NdOp::INTRINSIC || Mem.NumInputs != 4 ||
          Mem.Inputs[2] != Extend.Output)
        return {};
    } else if (PC == Info.TableLoadAddr + 4) {
      const auto &Add = Ops.back();
      if (Add.Opcode != NdOp::INT_ADD || Add.Output != Anchor ||
          Add.Inputs[0] != Anchor)
        return {};
    }
  }

  // Prepay both the private-entry and caller-slice scans, plus all possible
  // owner lookups. Caller bodies are charged separately before lifting.
  if (!Charge(Img.Symbols.size(), 1 + limits::kMaxScalarBranchFiniteValues) ||
      !Charge(Img.Relocations.size(), 2) || !Charge(K.Alternatives.size(), 2) ||
      !Charge(K.ReplacementTransfers.size(), 2) ||
      !Charge(K.JumpLabels.size(), 2) ||
      !Charge(limits::kMaxScalarBranchEvidenceWork))
    return {};
  for (const auto &Segment : Img.Segments)
    if (!Charge(Segment.Data.size() / 4, 2))
      return {};
  size_t Work = limits::kMaxScalarBranchEvidenceWork;
  auto Bound = aarch64::kernelTablePrefix(Img, Entry, {Info.TargetBase, Branch},
                                          Argument, Lift, CallerRoot, Work);
  if (!Bound || (Info.MaxEntries && Info.MaxEntries < *Bound) ||
      !Charge(*Bound, 16))
    return {};
  const auto Slots = Targets(*Bound);
  if (Slots.size() != *Bound ||
      llvm::any_of(Slots, [&](va_t T) { return T <= Branch; }))
    return {};
  return Bound;
}

} // namespace neverd::guard_detail

#endif // NEVERD_IR_LOW_JUMPTABLE_AARCH64CALLTABLE_H
