//===- LowIR.cpp - Low-level IR structural validation --------------------===//

#include "neverd/ir/low/LowIR.h"

#include "LowInstructionSlice.h"

#include "neverd/ir/X86/X87Constant.h"
#include "neverd/ir/X86/X87GuardedValue.h"
#include "neverd/ir/X86/X87Value.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ExceptionReturn.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X86Bound.h"
#include "neverd/ir/intrinsics/X86/X86DescriptorState.h"
#include "neverd/ir/intrinsics/X86/X86Unsupported.h"
#include "neverd/ir/low/AArch64WritebackMemory.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/SourceCallOccurrence.h"
#include "neverd/ir/low/X86/X86CompactShape.h"
#include "neverd/ir/low/X86/X86FourSourceShape.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Errc.h"

#include <algorithm>
#include <iterator>
#include <limits>

namespace neverd {
std::optional<SourceCallOccurrenceKey>
sourceCallOccurrenceKey(const LowOp &Operation) {
  if ((Operation.Opcode != NdOp::CALL &&
       Operation.Opcode != NdOp::INDIR_CALL) ||
      Operation.Seq < 0 || Operation.NumInputs != 1 ||
      (Operation.Inputs[0].Size != 4 && Operation.Inputs[0].Size != 8) ||
      (Operation.Opcode == NdOp::CALL && !Operation.Inputs[0].isConst()))
    return std::nullopt;
  return SourceCallOccurrenceKey{
      Operation.Addr, Operation.Seq, Operation.Opcode,
      Operation.Inputs[0].isConst()
          ? std::optional<va_t>(Operation.Inputs[0].Offset)
          : std::nullopt};
}

namespace {

llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, "%s",
                                 Message.str().c_str());
}

bool isKnownMode(InstructionMode Mode) { return isSingleInstructionMode(Mode); }

bool isKnownTargetMode(LowInstructionTargetMode Mode) {
  switch (Mode) {
  case LowInstructionTargetMode::Preserve:
  case LowInstructionTargetMode::ARM:
  case LowInstructionTargetMode::Thumb:
  case LowInstructionTargetMode::FromTargetBit0:
  case LowInstructionTargetMode::MIPSClassic:
  case LowInstructionTargetMode::MicroMIPS:
  case LowInstructionTargetMode::MIPS16:
  case LowInstructionTargetMode::FromMIPS16TargetBit0:
    return true;
  }
  return false;
}

llvm::Error validateMemoryAddressSpace(const LowOp &Op) {
  if (Op.NumInputs > std::size(Op.Inputs))
    return invalid(kLowOperationInputOverflow);
  if (!isKnownMemoryAddressSpace(Op.MemoryAddressSpace))
    return invalid("LowOp has an unknown memory address space");
  const bool HasExplicitAddressSpace =
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
  if (HasExplicitAddressSpace && !opcodeSupportsMemoryAddressSpace(Op.Opcode))
    return invalid("LowOp attaches a memory address space to a non-memory "
                   "opcode");
  if (Op.Opcode != NdOp::INTRINSIC)
    return llvm::Error::success();
  if (Op.NumInputs == 0 || !Op.Inputs[0].isConst())
    return invalid("intrinsic has no constant intrinsic ID");
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  if (!aarch64ExceptionReturnShapeIsValid(Id, Op.NumInputs, Op.Output.Size))
    return invalid(kAArch64ExceptionReturnMalformed);
  if (const char *Reason = x86NonlocalControlTransferReason(Id))
    return invalid(Reason);
  // The lifter publishes PACM as a pending instruction prefix. CFG resolves
  // its executed successor before MedIR, where this marker is not admissible.
  if (Id == Intrinsic::A64_PACMPending) {
    if (Op.NumInputs != 1 || Op.Inputs[0].Size != 2 || Op.Output.Size ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return invalid(kAArch64PAuthMalformedOperation);
    return llvm::Error::success();
  }
  if (isAArch64AddressMemoryIntrinsic(Id) &&
      !lowAArch64AddressMemoryShapeIsValid(Op))
    return invalid(kAddressMemoryMalformed);
  if (isAArch64WritebackMemoryIntrinsic(Id) &&
      !lowAArch64WritebackMemoryShapeIsValid(Op))
    return invalid(kWritebackMalformed);
  if (isAArch64PAuthLoadIntrinsic(Id) && !lowAArch64PAuthLoadShapeIsValid(Op))
    return invalid(kPAuthLoadMalformed);
  if (isAArch64PAuthIntrinsic(Id) && !lowAArch64PAuthShapeIsValid(Op))
    return invalid(kAArch64PAuthMalformedOperation);
  if (aarch64CPAOperation(Id) && !lowAArch64CPAShapeIsValid(Op))
    return invalid(kAArch64CPAMalformedOperation);
  if (aarch64_sve::vectorOperation(Id) && !lowAArch64VectorShapeIsValid(Op))
    return invalid(aarch64_sve::kMalformedVector);
  if (Id == Intrinsic::A64_SvePtrue && !lowAArch64PtrueShapeIsValid(Op))
    return invalid(aarch64_sve::kMalformedPtrue);
  if (isX87ConstantControlIntrinsic(Id) &&
      !x87ConstantControlShapeIsValid(
          Id, x87ConstantControlLowShape(Op, Arch::X64)))
    return invalid("x87 constant/control intrinsic has an invalid shape");
  if (isX87GuardedValueIntrinsic(Id) &&
      !x87GuardedValueShapeIsValid(x87GuardedValueLowShape(Op, Arch::Unknown)))
    return invalid(
        "guarded x87 intrinsic has an invalid value/control contract");
  if (x87ValueInfo(Id) &&
      !x87ValueShapeIsValid(x87ValueLowShape(Op, Arch::Unknown)))
    return invalid("x87 scalar intrinsic has an invalid value/status contract");
  if (Id == Intrinsic::X86FourSourceMemory) {
    if (!x86FourSourceShapeIsValid(x86FourSourceLowShape(Op)))
      return invalid(X86FourSourceMalformed);
    return llvm::Error::success();
  }
  if (isX86CompactMemory(Id)) {
    if (!x86CompactShapeIsValid(Id, x86CompactLowShape(Op)))
      return invalid(X86CompactMalformed);
    return llvm::Error::success();
  }
  if (isX86AtomicIntrinsic(Id)) {
    if (!intrinsicApxAtomicShapeIsValid(Id,
                                        apxAtomicLowShape(Op, Arch::Unknown)))
      return invalid(
          "APX atomic intrinsic has an invalid operand/output contract");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::X86HleState) {
    if (!x86HleShapeIsValid(x86HleLowShape(Op)))
      return invalid("invalid x86 HLE state contract");
    return llvm::Error::success();
  }
  if (isX86VirtualizationIntrinsic(Id)) {
    if (!x86VirtualizationShapeIsValid(
            Id, x86VirtualizationLowShape(Op, Arch::Unknown)))
      return invalid("x86 virtualization intrinsic has an invalid "
                     "operand/output contract");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::Bound) {
    if (Op.NumInputs != 5 || Op.Inputs[0].Size != 2 ||
        !Op.Inputs[3].isConst() || !Op.Inputs[4].isConst() ||
        isAddressProvenance(Op.Inputs[3].Provenance) ||
        isAddressProvenance(Op.Inputs[4].Provenance) ||
        !x86BoundShapeIsValid(Arch::Unknown, Op.NumInputs - 1, Op.Output.Size,
                              {Op.Inputs[1].Size, Op.Inputs[2].Size,
                               Op.Inputs[3].Size, Op.Inputs[4].Size},
                              Op.Inputs[3].Offset, Op.Inputs[4].Offset,
                              Op.MemoryAddressSpace, Op.MemoryOrdering))
      return invalid(X86BoundMalformed);
    for (unsigned I = 1; I != 3; ++I)
      if (!Op.Inputs[I].isReg() && !Op.Inputs[I].isTemp() &&
          !Op.Inputs[I].isConst())
        return invalid(X86BoundMalformed);
    return llvm::Error::success();
  }
  if (isX86DescriptorStateIntrinsic(Id)) {
    if (Op.Inputs[0].Size != 2 ||
        Op.Inputs[0].Offset != static_cast<uint64_t>(Id) ||
        !x86DescriptorStateShapeIsValid(
            Id, Arch::Unknown, Op.NumInputs, Op.Output.Size,
            Op.NumInputs > 1 ? Op.Inputs[1].Size : 0, Op.MemoryAddressSpace,
            Op.MemoryOrdering))
      return invalid("x86 descriptor state intrinsic has an invalid shape");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::X86AMXState && !x86AmxShapeIsValid(x86AmxLowShape(Op)))
    return invalid("AMX architectural bank operation has an invalid shape");
  if (isX86BoundedLeafIntrinsic(Id) || isX86BoundedLeafPending(Id)) {
    if (!x86BoundedLeafShapeIsValid(Id, x86BoundedLeafLowShape(Op)))
      return invalid(X86BoundedLeafUnproven);
    return llvm::Error::success();
  }
  if (isX86SgxIntrinsic(Id)) {
    if (!x86SgxShapeIsValid(Id, x86SgxLowShape(Op)))
      return invalid("x86 SGX intrinsic has an invalid completion contract");
    return llvm::Error::success();
  }
  if (isX86SystemStateIntrinsic(Id)) {
    if (!x86SystemStateShapeIsValid(Id,
                                    x86SystemStateLowShape(Op, Arch::Unknown)))
      return invalid("x86 system state intrinsic has an invalid "
                     "operand/output contract");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::X86Invalidate) {
    if (!intrinsicX86InvalidateShapeIsValid(
            Id, x86InvalidateLowShape(Op, Arch::Unknown)))
      return invalid(
          "x86 invalidation intrinsic has an invalid operand/output contract");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::X86MsrAccess) {
    if (!intrinsicX86MsrAccessShapeIsValid(
            Id, x86MsrAccessLowShape(Op, Arch::Unknown)))
      return invalid(
          "x86 MSR access intrinsic has an invalid operand/output contract");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::X86RequireDivPrecondition) {
    if (!intrinsicX86DivPreconditionShapeIsValid(
            Id, x86DivPreconditionLowShape(Op, Arch::Unknown)))
      return invalid(
          "x86 divide precondition has an invalid operand/output contract");
    return llvm::Error::success();
  }
  if (isPdepPextIntrinsic(Id)) {
    if (!intrinsicPdepPextShapeIsValid(Id, pdepPextLowShape(Op)))
      return invalid(
          "PDEP/PEXT intrinsic has an invalid operand/output contract");
    return llvm::Error::success();
  }
  if (Id == Intrinsic::X86FPClass) {
    if (HasExplicitAddressSpace)
      return invalid("intrinsic does not support a memory address space");
    if (Op.NumInputs != 5 || !Op.Inputs[1].isConst() ||
        !Op.Inputs[4].isConst() ||
        (Op.Inputs[1].Offset & ~UINT64_C(0x03)) != 0 ||
        !intrinsicX86FPClassShapeIsValid(
            Op.NumInputs, Op.Output.Size,
            static_cast<uint8_t>(Op.Inputs[1].Offset), Op.Inputs[1].Size,
            Op.Inputs[2].Size, Op.Inputs[3].Size, Op.Inputs[4].Size))
      return invalid(
          "x86 FPClass intrinsic has an invalid operand/output shape");
    return llvm::Error::success();
  }
  if (isX86VP4DPIntrinsic(Id)) {
    if (!intrinsicX86VP4DPShapeIsValid(Id, Op.NumInputs, Op.Output.Size,
                                       Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
                                       Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
                                       Op.NumInputs > 3 ? Op.Inputs[3].Size : 0,
                                       Op.NumInputs > 4 ? Op.Inputs[4].Size : 0,
                                       Op.NumInputs > 5 ? Op.Inputs[5].Size
                                                        : 0) ||
        !Op.Inputs[3].isConst() ||
        (!Op.Inputs[4].isReg() && !Op.Inputs[4].isConst()) ||
        !Op.Inputs[5].isConst() || Op.Inputs[3].Offset > 28 ||
        (Op.Inputs[3].Offset & 3) != 0 || Op.Inputs[5].Offset > 1)
      return invalid("x86 VP4DP intrinsic has an invalid operand/output shape");
    return llvm::Error::success();
  }
  if (isX86RepStateIntrinsic(Id)) {
    if (!x86RepShapeIsValid(Id, x86RepLowShape(Op)))
      return invalid("x86 REP intrinsic has an invalid operand/output shape");
    return llvm::Error::success();
  }
  if (!HasExplicitAddressSpace && isX86StringIntrinsic(Id)) {
    if (!intrinsicStringShapeIsValid(Id, Op.NumInputs, Op.Output.Size,
                                     Op.NumInputs > 1 ? Op.Inputs[1].Size : 0))
      return invalid("x86 string intrinsic has an invalid operand/output "
                     "shape");
    return llvm::Error::success();
  }
  if (!intrinsicSupportsMemoryAddressSpace(Id)) {
    if (HasExplicitAddressSpace)
      return invalid("intrinsic does not support a memory address space");
    return llvm::Error::success();
  }
  if (!HasExplicitAddressSpace && intrinsicDefaultRegisterShapeIsValid(
                                      Id, Op.NumInputs, Op.Output.Size,
                                      Op.NumInputs > 1 ? Op.Inputs[1].Size : 0))
    return llvm::Error::success();
  if (!intrinsicMemoryAddressSpaceShapeIsValid(
          Id, Op.NumInputs, Op.Output.Size,
          Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
          Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
          Op.NumInputs > 3 ? Op.Inputs[3].Size : 0))
    return invalid("memory intrinsic has an invalid operand/output shape");
  return llvm::Error::success();
}

struct DerivedControl {
  bool IsBranch = false;
  bool IsConditional = false;
  bool IsCall = false;
  bool IsReturn = false;
  bool IsIndirect = false;
  std::optional<uint64_t> BranchTarget;
  std::optional<uint64_t> CallTarget;
};

DerivedControl deriveControl(const LowBlock &Block,
                             const LowInstructionBoundary &Boundary) {
  DerivedControl Result;
  const uint64_t End = Boundary.FirstOp + Boundary.OpCount;
  for (uint64_t I = Boundary.FirstOp; I < End; ++I) {
    const LowOp &Op = Block.Ops[static_cast<size_t>(I)];
    switch (Op.Opcode) {
    case NdOp::BRANCH:
      Result.IsBranch = true;
      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst())
        Result.BranchTarget = Op.Inputs[0].Offset;
      break;
    case NdOp::COND_BR:
      Result.IsBranch = true;
      Result.IsConditional = true;
      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst())
        Result.BranchTarget = Op.Inputs[0].Offset;
      break;
    case NdOp::INDIR_BR:
      Result.IsBranch = true;
      Result.IsIndirect = true;
      break;
    case NdOp::CALL:
      Result.IsCall = true;
      if (Op.NumInputs >= 1 && Op.Inputs[0].isConst())
        Result.CallTarget = Op.Inputs[0].Offset;
      break;
    case NdOp::INDIR_CALL:
      Result.IsCall = true;
      Result.IsIndirect = true;
      break;
    case NdOp::RETURN:
      Result.IsReturn = true;
      break;
    default:
      break;
    }
  }
  return Result;
}

LowInstructionControl deriveControlClass(const DerivedControl &Control) {
  if (Control.IsCall && Control.IsReturn)
    return LowInstructionControl::TailCall;
  if (Control.IsBranch && Control.IsConditional && Control.IsReturn)
    return LowInstructionControl::ConditionalReturn;
  if (Control.IsBranch && Control.IsConditional && Control.IsCall)
    return LowInstructionControl::ConditionalCall;
  if (Control.IsBranch)
    return LowInstructionControl::Branch;
  if (Control.IsCall)
    return LowInstructionControl::Call;
  if (Control.IsReturn)
    return LowInstructionControl::Return;
  return LowInstructionControl::None;
}

llvm::Error validateControl(const LowBlock &Block,
                            const LowInstructionBoundary &Boundary) {
  constexpr uint16_t KnownFlags =
      static_cast<uint16_t>(LowInstructionControlFlag::Branch) |
      static_cast<uint16_t>(LowInstructionControlFlag::Conditional) |
      static_cast<uint16_t>(LowInstructionControlFlag::Call) |
      static_cast<uint16_t>(LowInstructionControlFlag::Return) |
      static_cast<uint16_t>(LowInstructionControlFlag::Indirect) |
      static_cast<uint16_t>(LowInstructionControlFlag::NoReturn) |
      static_cast<uint16_t>(LowInstructionControlFlag::Terminator) |
      static_cast<uint16_t>(LowInstructionControlFlag::Resumable) |
      static_cast<uint16_t>(LowInstructionControlFlag::InstructionGuard);
  const uint16_t Flags = static_cast<uint16_t>(Boundary.ControlFlags);
  if ((Flags & ~KnownFlags) != 0)
    return invalid("instruction boundary has unknown control flags");

  const auto Has = [&](LowInstructionControlFlag Flag) {
    return hasLowInstructionControlFlag(Boundary.ControlFlags, Flag);
  };
  const bool IsBranch = Has(LowInstructionControlFlag::Branch);
  const bool IsConditional = Has(LowInstructionControlFlag::Conditional);
  const bool IsCall = Has(LowInstructionControlFlag::Call);
  const bool IsReturn = Has(LowInstructionControlFlag::Return);
  const bool IsIndirect = Has(LowInstructionControlFlag::Indirect);
  const bool IsNoReturn = Has(LowInstructionControlFlag::NoReturn);
  const bool IsTerminator = Has(LowInstructionControlFlag::Terminator);
  const bool IsResumable = Has(LowInstructionControlFlag::Resumable);
  const bool IsInstructionGuard =
      Has(LowInstructionControlFlag::InstructionGuard);

  const auto Ops =
      llvm::ArrayRef(Block.Ops).slice(Boundary.FirstOp, Boundary.OpCount);
  const bool HasCanonicalGuard = detail::hasInstructionGuard(
      Ops, Boundary.Address + Boundary.Size, Boundary.DelaySlot.has_value());
  if (IsInstructionGuard != HasCanonicalGuard)
    return invalid(IsInstructionGuard
                       ? "instruction-local guard metadata is not backed by a "
                         "canonical same-instruction guard"
                       : "canonical same-instruction guard is missing its "
                         "instruction-local metadata");

  // PowerPC uses the default decode mode. Its same-instruction guard
  // skips a call, return or transfer through CTR.
  const bool DefaultTransfer =
      Boundary.Mode == InstructionMode::Default &&
      (Boundary.Control == LowInstructionControl::ConditionalReturn ||
       Boundary.Control == LowInstructionControl::ConditionalCall ||
       (Boundary.Control == LowInstructionControl::Branch && IsIndirect));
  const bool SupportsGuard = Boundary.Mode == InstructionMode::ARM ||
                             Boundary.Mode == InstructionMode::Thumb ||
                             Boundary.DelaySlot || DefaultTransfer ||
                             detail::isLinuxAlternativeGuard(Ops);
  if (IsInstructionGuard && (!IsBranch || !IsConditional || !SupportsGuard))
    return invalid("instruction-local guard requires conditional control "
                   "with a supported predicated effect");

  switch (Boundary.Control) {
  case LowInstructionControl::None:
    if (Flags != 0)
      return invalid("non-control instruction has control flags");
    if (Boundary.Immediate)
      return invalid("non-control instruction has a control immediate");
    break;
  case LowInstructionControl::Branch:
    if (!IsBranch || IsCall || IsReturn || IsNoReturn || IsTerminator ||
        IsResumable)
      return invalid("branch instruction has inconsistent control flags");
    if (!IsIndirect && !Boundary.Immediate)
      return invalid("direct branch is missing its target immediate");
    break;
  case LowInstructionControl::Call:
    if (IsBranch || IsConditional || !IsCall || IsReturn || IsTerminator ||
        IsResumable)
      return invalid("call instruction has inconsistent control flags");
    if (!IsIndirect && !Boundary.Immediate)
      return invalid("direct call is missing its target immediate");
    break;
  case LowInstructionControl::Return:
    if (IsBranch || IsConditional || IsCall || !IsReturn || IsIndirect ||
        IsNoReturn || IsTerminator || IsResumable)
      return invalid("return instruction has inconsistent control flags");
    break;
  case LowInstructionControl::TailCall:
    if (IsBranch || IsConditional || !IsCall || !IsReturn || IsNoReturn ||
        IsTerminator || IsResumable)
      return invalid("tail-call instruction has inconsistent control flags");
    if (!IsIndirect && !Boundary.Immediate)
      return invalid("direct tail call is missing its target immediate");
    break;
  case LowInstructionControl::ConditionalReturn:
    if (!IsBranch || !IsConditional || IsCall || !IsReturn || IsIndirect ||
        IsNoReturn || IsTerminator || IsResumable)
      return invalid(
          "conditional return instruction has inconsistent control flags");
    break;
  case LowInstructionControl::ConditionalCall:
    if (!IsBranch || !IsConditional || !IsCall || IsReturn || IsTerminator ||
        IsResumable)
      return invalid(
          "conditional call instruction has inconsistent control flags");
    if (!IsIndirect && !Boundary.Immediate)
      return invalid("conditional call is missing its target immediate");
    break;
  case LowInstructionControl::Terminator:
    if (IsBranch || IsConditional || IsCall || IsReturn || IsIndirect ||
        !IsTerminator || (IsNoReturn && IsResumable))
      return invalid("opaque terminator has inconsistent control flags");
    if (IsNoReturn &&
        (Ops.size() != 1 || Ops.front().Opcode != NdOp::INTRINSIC ||
         Ops.front().NumInputs != 2 || !Ops.front().Inputs[0].isConst() ||
         Ops.front().Inputs[0].Offset != unsigned(Intrinsic::Brk) ||
         !Ops.front().Inputs[1].isConst() ||
         Ops.front().Inputs[1].Offset > UINT16_MAX ||
         Ops.front().Output.Size != 0))
      return invalid("no-return terminator requires an AArch64 BRK");
    break;
  default:
    return invalid("instruction boundary has an unknown control class");
  }

  if (Boundary.Immediate && *Boundary.Immediate == InvalidVA)
    return invalid("instruction boundary immediate uses the invalid address");

  if (!isKnownTargetMode(Boundary.TargetMode))
    return invalid("instruction boundary has an unknown target mode");
  const bool IsARMMode = Boundary.Mode == InstructionMode::ARM ||
                         Boundary.Mode == InstructionMode::Thumb;
  const bool IsMIPSMode = Boundary.Mode == InstructionMode::MIPSClassic ||
                          isMIPSCompressedMode(Boundary.Mode);
  switch (Boundary.TargetMode) {
  case LowInstructionTargetMode::Preserve:
    break;
  case LowInstructionTargetMode::ARM:
  case LowInstructionTargetMode::Thumb:
    if (!IsARMMode || IsIndirect || (!IsBranch && !IsCall) || IsReturn)
      return invalid(
          "fixed target mode requires a direct ARM control transfer");
    break;
  case LowInstructionTargetMode::FromTargetBit0:
    if ((!IsARMMode && !IsMIPSMode) ||
        Boundary.Mode == InstructionMode::MIPS16 || (!IsIndirect && !IsReturn))
      return invalid(
          "target-bit mode exchange requires an ARM or MIPS register transfer");
    break;
  case LowInstructionTargetMode::FromMIPS16TargetBit0:
    if ((Boundary.Mode != InstructionMode::MIPSClassic &&
         Boundary.Mode != InstructionMode::MIPS16) ||
        (!IsIndirect && !IsReturn))
      return invalid(
          "MIPS16 target-bit exchange requires a matching register transfer");
    break;
  case LowInstructionTargetMode::MIPSClassic:
  case LowInstructionTargetMode::MicroMIPS:
  case LowInstructionTargetMode::MIPS16:
    if (!IsMIPSMode || IsIndirect || (!IsBranch && !IsCall) || IsReturn)
      return invalid("fixed MIPS target mode requires a direct MIPS transfer");
    if ((Boundary.Mode == InstructionMode::MIPS16 &&
         Boundary.TargetMode == LowInstructionTargetMode::MicroMIPS) ||
        (Boundary.Mode == InstructionMode::MicroMIPS &&
         Boundary.TargetMode == LowInstructionTargetMode::MIPS16))
      return invalid(
          "fixed MIPS target exchanges incompatible compressed ISAs");
    break;
  }

  // Opaque traps deliberately carry no BRANCH/CALL/RETURN LowOp.  Their
  // terminator classification comes from the decoder, so this is the sole
  // explicit exception to slice-derived control validation.
  if (Boundary.Control == LowInstructionControl::Terminator)
    return llvm::Error::success();

  const DerivedControl Derived = deriveControl(Block, Boundary);
  if (deriveControlClass(Derived) != Boundary.Control)
    return invalid("instruction boundary control class disagrees with LowOps");
  if (Derived.IsBranch != IsBranch || Derived.IsConditional != IsConditional ||
      Derived.IsCall != IsCall || Derived.IsReturn != IsReturn ||
      Derived.IsIndirect != IsIndirect)
    return invalid("instruction boundary control flags disagree with LowOps");

  std::optional<uint64_t> DerivedTarget;
  const bool RequiresDirectTarget =
      (Derived.IsCall && !Derived.IsIndirect) ||
      (Derived.IsBranch && !Derived.IsIndirect && !Derived.IsReturn);
  if (Derived.IsCall && !Derived.IsIndirect)
    DerivedTarget = Derived.CallTarget;
  else if (Derived.IsBranch && !Derived.IsIndirect && !Derived.IsReturn)
    DerivedTarget = Derived.BranchTarget;
  if (RequiresDirectTarget && !DerivedTarget)
    return invalid("instruction LowOps are missing a direct target");
  if (DerivedTarget && Boundary.Immediate != DerivedTarget)
    return invalid("instruction boundary direct target disagrees with LowOps");
  return llvm::Error::success();
}

} // namespace

llvm::Error validateLowInstructionBoundaries(
    const LowBlock &Block, LowInstructionBoundaryRequirement Requirement) {
  if (Block.InstructionBoundaries.empty()) {
    if (Requirement == LowInstructionBoundaryRequirement::Optional)
      return llvm::Error::success();
    return invalid("instruction boundary metadata is missing");
  }

  if (Block.StartAddr == InvalidVA || Block.EndAddr <= Block.StartAddr)
    return invalid("instruction boundaries have an invalid block range");

  uint64_t ExpectedFirstOp = 0;
  va_t ExpectedAddress = Block.StartAddr;
  const uint64_t NumOps = static_cast<uint64_t>(Block.Ops.size());
  std::optional<InstructionMode> BlockMode;
  for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
    if (Boundary.Address != ExpectedAddress)
      return invalid("instruction boundaries are not address-contiguous at 0x" +
                     llvm::utohexstr(Boundary.Address));
    if (Boundary.Address == InvalidVA || Boundary.Size == 0)
      return invalid("instruction boundary has an invalid address or size");
    if (Boundary.Size > std::numeric_limits<va_t>::max() - Boundary.Address)
      return invalid("instruction boundary address range overflows");
    const va_t End = Boundary.Address + Boundary.Size;
    if (End > Block.EndAddr)
      return invalid("instruction boundary extends beyond its block");
    if (!isKnownMode(Boundary.Mode))
      return invalid("instruction boundary has an unknown instruction mode");
    if (BlockMode && Boundary.Mode != *BlockMode)
      return invalid("instruction boundaries mix instruction modes within a "
                     "block");
    BlockMode = Boundary.Mode;

    if (Boundary.FirstOp != ExpectedFirstOp)
      return invalid("instruction boundary has a non-canonical op slice");
    if (Boundary.OpCount > NumOps - ExpectedFirstOp)
      return invalid("instruction boundary op slice is out of range");
    const uint64_t OpEnd = ExpectedFirstOp + Boundary.OpCount;
    const auto Ops = checkedInstructionOperations(Block, Boundary);
    if (!Ops)
      return invalid("instruction boundary covers an op from another address");
    for (const LowOp &Op : *Ops) {
      if (llvm::Error Error = validateMemoryAddressSpace(Op))
        return Error;
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst() &&
          isAArch64WritebackAuxiliaryLoad(
              static_cast<Intrinsic>(Op.Inputs[0].Offset))) {
        const auto Following = Ops->drop_front(&Op - Ops->data() + 1);
        if (!lowAArch64WritebackOutputs(Op, Following))
          return invalid(kWritebackMalformed);
      }
    }

    if (llvm::Error Error = validateControl(Block, Boundary))
      return Error;
    ExpectedFirstOp = OpEnd;
    ExpectedAddress = End;
  }

  if (ExpectedFirstOp != NumOps)
    return invalid("instruction boundaries do not cover every LowOp");
  if (ExpectedAddress != Block.EndAddr)
    return invalid("instruction boundaries do not cover the complete block");
  return llvm::Error::success();
}

llvm::Error validateLowInstructionBoundaries(
    const LowFunc &Function, LowInstructionBoundaryRequirement Requirement) {
  uint64_t PreviousEnd = 0;
  bool First = true;
  for (const auto &Range : Function.FunctionTemporaries) {
    if (!Range.Bytes || Range.Offset > UINT64_MAX - (Range.Bytes - 1) ||
        (!First && Range.Offset <= PreviousEnd))
      return invalid("function temporary ranges are empty, overlapping, "
                     "unsorted or wrapping");
    PreviousEnd = Range.Offset + Range.Bytes - 1;
    First = false;
  }
  const bool AnyMetadata = std::any_of(
      Function.Blocks.begin(), Function.Blocks.end(),
      [](const LowBlock &Block) { return Block.hasInstructionBoundaries(); });
  if (!AnyMetadata) {
    if (Requirement == LowInstructionBoundaryRequirement::Optional)
      return llvm::Error::success();
    return invalid("instruction boundary metadata is missing");
  }

  for (const LowBlock &Block : Function.Blocks) {
    if (llvm::Error Error = validateLowInstructionBoundaries(
            Block, LowInstructionBoundaryRequirement::Required))
      return invalid("block " + llvm::Twine(Block.Id) + ": " +
                     llvm::toString(std::move(Error)));
  }
  return llvm::Error::success();
}

} // namespace neverd
