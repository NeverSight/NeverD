//===- MedVerifier.cpp - IR verification pass for MedIR -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lightweight MedIR verifier that checks structural invariants after each
/// pass.  Catches use-before-def, size mismatches, and SSA violations
/// early rather than letting them propagate into incorrect codegen.
///
/// The final pipeline verification is active in every build mode.  Individual
/// intermediate passes use debugVerifyMedFunc() to avoid repeated release-mode
/// scans.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64ExceptionReturn.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WindowsLse.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X86Unsupported.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X86CompactShape.h"
#include "neverd/ir/med/X86/X86FourSourceShape.h"
#include "neverd/ir/med/X86/X86RegistrationCallback.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"
#include "neverd/ir/med/X86/X86RegistrationSEHRegisters.h"

#include "llvm/Support/Debug.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <map>
#include <set>
#include <tuple>

#define DEBUG_TYPE "neverd-med-verify"

namespace neverd {

bool verifyMedFunc(const MedFunc &Func, const char *PassName) {
  bool OK = true;

  auto Err = [&](const char *Msg, int BlockId, va_t Addr) -> bool {
    llvm::dbgs() << "MedVerifier [" << PassName << "]: " << Msg
                 << " (block=" << BlockId << ", addr=0x"
                 << llvm::format_hex_no_prefix(Addr, 8) << ")\n";
    OK = false;
    return false;
  };

  // 1. Check operand size consistency
  for (const auto &Blk : Func.Blocks) {
    for (const auto &Op : Blk.Ops) {
      if (x86_registration::isSEHRegisterIntrinsic(Op) &&
          !x86_registration::hasValidSEHRegisterShape(Op))
        Err("invalid SEH register exchange", Blk.Id, Op.Addr);
      if (!isKnownMemoryAddressSpace(Op.MemoryAddressSpace))
        Err("operation has an unknown memory address space", Blk.Id, Op.Addr);
      else {
        const bool HasExplicitAddressSpace =
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
        if (HasExplicitAddressSpace &&
            !opcodeSupportsMemoryAddressSpace(Op.Opcode))
          Err("memory address space is attached to a non-memory operation",
              Blk.Id, Op.Addr);
        else if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs > 0 &&
                 Op.Inputs[0].isConst()) {
          const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
          if (Id == Intrinsic::SPUCallIndirect &&
              (Op.CallSiteId == 0 || Op.IsTailCall || Op.DoesNotReturn ||
               !spuEffectMedShapeIsValid(Op, Op.Output.TheArch,
                                         *spu::effect(Id))))
            Err("invalid SPU indirect call", Blk.Id, Op.Addr);
          if (Id == Intrinsic::SPUCallWord &&
              !spuEffectMedShapeIsValid(Op, Arch::SPU, *spu::effect(Id)))
            Err("invalid SPU call word", Blk.Id, Op.Addr);
          if (armExclusiveAccess(Id) && !armExclusiveMedShapeIsValid(Op))
            Err("invalid ARM exclusive access", Blk.Id, Op.Addr);
          if (Id == Intrinsic::A64_WindowsLseProbe &&
              !aarch64WindowsLseShapeIsValid(Op.NumInputs - 1, Op.Output.Size,
                                             Op.IntrinsicOutputs.size()))
            Err(kMalformedAArch64WindowsLse, Blk.Id, Op.Addr);
          if (!aarch64ExceptionReturnShapeIsValid(
                  Id, Op.NumInputs, Op.Output.Size, Op.IntrinsicOutputs.size()))
            Err(kAArch64ExceptionReturnMalformed, Blk.Id, Op.Addr);
          if (const char *Reason = x86NonlocalControlTransferReason(Id))
            Err(Reason, Blk.Id, Op.Addr);
          if (isAArch64AddressMemoryIntrinsic(Id) &&
              !aarch64AddressMemoryMedShapeIsValid(Op))
            Err(kAddressMemoryMalformed, Blk.Id, Op.Addr);
          if (isAArch64WritebackMemoryIntrinsic(Id) &&
              !aarch64WritebackMemoryMedShapeIsValid(Op))
            Err(kWritebackMalformed, Blk.Id, Op.Addr);
          if (isAArch64PAuthLoadIntrinsic(Id) &&
              !aarch64PAuthLoadMedShapeIsValid(Op))
            Err(kPAuthLoadMalformed, Blk.Id, Op.Addr);
          if (isAArch64PAuthIntrinsic(Id) && !aarch64PAuthMedShapeIsValid(Op))
            Err(kAArch64PAuthMalformedOperation, Blk.Id, Op.Addr);
          if (aarch64CPAOperation(Id) && !aarch64CPAMedShapeIsValid(Op))
            Err(kAArch64CPAMalformedOperation, Blk.Id, Op.Addr);
          if (aarch64_sve::vectorOperation(Id) &&
              !aarch64VectorMedShapeIsValid(Op))
            Err(aarch64_sve::kMalformedVector, Blk.Id, Op.Addr);
          if (Id == Intrinsic::A64_SvePtrue && !aarch64PtrueMedShapeIsValid(Op))
            Err(aarch64_sve::kMalformedPtrue, Blk.Id, Op.Addr);
          if (isPortableX87Intrinsic(Id) && !portableX87MedShapeIsValid(Op))
            Err("portable x87 helper has an invalid exact ABI shape", Blk.Id,
                Op.Addr);
          if (isX87ContextIntrinsic(Id) &&
              !x87ContextMedShapeIsValid(Op, Arch::Unknown))
            Err("x87 context intrinsic has an invalid state/operand contract",
                Blk.Id, Op.Addr);
          if (isX87ConstantControlIntrinsic(Id) &&
              !x87ConstantControlShapeIsValid(
                  Id, x87ConstantControlMedShape(Op, Arch::Unknown)))
            Err("x87 constant/control intrinsic has an invalid contract",
                Blk.Id, Op.Addr);
          if (isX87GuardedValueIntrinsic(Id) &&
              !x87GuardedValueShapeIsValid(
                  x87GuardedValueMedShape(Op, Arch::Unknown)))
            Err("guarded x87 intrinsic has an invalid value/control contract",
                Blk.Id, Op.Addr);
          if (x87ValueInfo(Id) &&
              !x87ValueShapeIsValid(x87ValueMedShape(Op, Arch::Unknown)))
            Err("x87 scalar intrinsic has an invalid value/status contract",
                Blk.Id, Op.Addr);
          if (Id == Intrinsic::CetRdSsp &&
              !x86ShadowStackReadShapeIsValid(x86ShadowStackReadMedShape(Op)))
            Err("shadow stack read has an invalid full-GPR contract", Blk.Id,
                Op.Addr);
          if (isX86FPStateIntrinsic(Id) &&
              !x86FPStateShapeIsValid(Id, x86FPStateMedShape(Op)))
            Err("x86 FP state intrinsic has an invalid numerical/state "
                "contract",
                Blk.Id, Op.Addr);
          if (Id == Intrinsic::X86FourSourceMemory &&
              !x86FourSourceShapeIsValid(x86FourSourceMedShape(Op)))
            Err(X86FourSourceMalformed, Blk.Id, Op.Addr);
          if (isX86CompactMemory(Id) &&
              !x86CompactShapeIsValid(Id, x86CompactMedShape(Op)))
            Err(X86CompactMalformed, Blk.Id, Op.Addr);
          const bool IsApxAtomic = isX86AtomicIntrinsic(Id);
          if (IsApxAtomic &&
              !intrinsicApxAtomicShapeIsValid(Id, apxAtomicMedShape(Op)))
            Err("APX atomic intrinsic has an invalid operand/output contract",
                Blk.Id, Op.Addr);
          if (Id == Intrinsic::X86HleState &&
              !x86HleShapeIsValid(x86HleMedShape(Op)))
            Err("invalid x86 HLE state contract", Blk.Id, Op.Addr);
          const bool IsVirtualization = isX86VirtualizationIntrinsic(Id);
          if (IsVirtualization &&
              !x86VirtualizationShapeIsValid(Id, x86VirtualizationMedShape(Op)))
            Err("x86 virtualization intrinsic has an invalid operand/output "
                "contract",
                Blk.Id, Op.Addr);
          if (isX86RepStateIntrinsic(Id) &&
              !x86RepShapeIsValid(Id, x86RepMedShape(Op)))
            Err("invalid x86 REP completion contract", Blk.Id, Op.Addr);
          if (Id == Intrinsic::X64CallRCX &&
              !x64CallRCXShapeIsValid(x64CallRCXMedShape(Op)))
            Err(X64CallRCXDiagnostic, Blk.Id, Op.Addr);
          if (isX86BoundedLeafPending(Id) ||
              (isX86BoundedLeafIntrinsic(Id) &&
               !x86BoundedLeafShapeIsValid(Id, x86BoundedLeafMedShape(Op))))
            Err(X86BoundedLeafUnproven, Blk.Id, Op.Addr);
          if (isX86SgxIntrinsic(Id) &&
              !x86SgxShapeIsValid(Id, x86SgxMedShape(Op)))
            Err("x86 SGX intrinsic has an invalid completion contract", Blk.Id,
                Op.Addr);
          if (Id == Intrinsic::Bound && !x86BoundMedShapeIsValid(Op))
            Err(X86BoundMalformed, Blk.Id, Op.Addr);
          const bool IsDescriptorState = isX86DescriptorStateIntrinsic(Id);
          if (IsDescriptorState && !x86DescriptorStateMedShapeIsValid(Op))
            Err("x86 descriptor state intrinsic has an invalid shape", Blk.Id,
                Op.Addr);
          const bool IsAmxState = Id == Intrinsic::X86AMXState;
          if (IsAmxState && !x86AmxShapeIsValid(x86AmxMedShape(Op)))
            Err("invalid AMX architectural bank operation", Blk.Id, Op.Addr);
          const bool IsSystemState = isX86SystemStateIntrinsic(Id);
          if (IsSystemState &&
              !x86SystemStateShapeIsValid(Id, x86SystemStateMedShape(Op)))
            Err("x86 system state intrinsic has an invalid operand/output "
                "contract",
                Blk.Id, Op.Addr);
          const bool IsX86Invalidate = Id == Intrinsic::X86Invalidate;
          if (IsX86Invalidate && !intrinsicX86InvalidateShapeIsValid(
                                     Id, x86InvalidateMedShape(Op)))
            Err("x86 invalidation intrinsic has an invalid operand/output "
                "contract",
                Blk.Id, Op.Addr);
          const bool IsX86MsrAccess = Id == Intrinsic::X86MsrAccess;
          if (IsX86MsrAccess &&
              !intrinsicX86MsrAccessShapeIsValid(Id, x86MsrAccessMedShape(Op)))
            Err("x86 MSR access intrinsic has an invalid operand/output "
                "contract",
                Blk.Id, Op.Addr);
          const bool IsX86DivPrecondition =
              Id == Intrinsic::X86RequireDivPrecondition;
          if (IsX86DivPrecondition && !intrinsicX86DivPreconditionShapeIsValid(
                                          Id, x86DivPreconditionMedShape(Op)))
            Err("x86 divide precondition has an invalid operand/output "
                "contract",
                Blk.Id, Op.Addr);
          if (isPdepPextIntrinsic(Id) &&
              !intrinsicPdepPextShapeIsValid(Id, pdepPextMedShape(Op)))
            Err("PDEP/PEXT intrinsic has an invalid operand/output contract",
                Blk.Id, Op.Addr);
          if (Id == Intrinsic::X86FPClass && !HasExplicitAddressSpace &&
              (Op.NumInputs != 5 || !Op.Inputs[1].isConst() ||
               !Op.Inputs[4].isConst() ||
               (Op.Inputs[1].ConstVal & ~UINT64_C(0x03)) != 0 ||
               !intrinsicX86FPClassShapeIsValid(
                   Op.NumInputs, Op.Output.Size,
                   static_cast<uint8_t>(Op.Inputs[1].ConstVal),
                   Op.Inputs[1].Size, Op.Inputs[2].Size, Op.Inputs[3].Size,
                   Op.Inputs[4].Size)))
            Err("x86 FPClass intrinsic has an invalid operand/output shape",
                Blk.Id, Op.Addr);
          const bool IsDefaultString =
              !HasExplicitAddressSpace && isX86StringIntrinsic(Id);
          if (IsDefaultString && !intrinsicStringShapeIsValid(
                                     Id, Op.NumInputs, Op.Output.Size,
                                     Op.NumInputs > 1 ? Op.Inputs[1].Size : 0))
            Err("x86 string intrinsic has an invalid operand/output shape",
                Blk.Id, Op.Addr);
          const bool IsMemoryIntrinsic =
              intrinsicSupportsMemoryAddressSpace(Id);
          if (HasExplicitAddressSpace && !IsMemoryIntrinsic)
            Err("intrinsic does not support a memory address space", Blk.Id,
                Op.Addr);
          const bool IsDefaultRegisterForm =
              !HasExplicitAddressSpace &&
              intrinsicDefaultRegisterShapeIsValid(
                  Id, Op.NumInputs, Op.Output.Size,
                  Op.NumInputs > 1 ? Op.Inputs[1].Size : 0);
          if (IsMemoryIntrinsic && !IsDefaultString && !IsDefaultRegisterForm &&
              !IsApxAtomic && !IsX86Invalidate && !IsVirtualization &&
              !IsSystemState && !IsAmxState && !IsDescriptorState &&
              !isX86CompactMemory(Id) &&
              !intrinsicMemoryAddressSpaceShapeIsValid(
                  Id, Op.NumInputs, Op.Output.Size,
                  Op.NumInputs > 1 ? Op.Inputs[1].Size : 0,
                  Op.NumInputs > 2 ? Op.Inputs[2].Size : 0,
                  Op.NumInputs > 3 ? Op.Inputs[3].Size : 0))
            Err("memory intrinsic has an invalid operand/output shape", Blk.Id,
                Op.Addr);
        } else if (Op.Opcode == NdOp::INTRINSIC) {
          Err("intrinsic has no constant intrinsic ID", Blk.Id, Op.Addr);
        }
      }
      if (Op.DoesNotReturn && Op.Opcode != NdOp::CALL &&
          Op.Opcode != NdOp::INDIR_CALL && !hasTerminalTrapShape(Op))
        Err("no-return marker requires a call or a terminal trap", Blk.Id,
            Op.Addr);
      if (Op.IsTailCall && Op.Opcode != NdOp::CALL &&
          Op.Opcode != NdOp::INDIR_CALL && Op.Opcode != NdOp::RETURN)
        Err("tail-transfer marker is attached to a non-transfer operation",
            Blk.Id, Op.Addr);
      if (Op.RegistrationRoot != MedOp::RegistrationRootKind::None) {
        if (!hasValidRegistrationRootShape(Op))
          Err("registration runtime root has an invalid carrier", Blk.Id,
              Op.Addr);
        else if ((Op.RegistrationRoot ==
                      MedOp::RegistrationRootKind::RealignedFramePointer ||
                  Op.RegistrationRoot ==
                      MedOp::RegistrationRootKind::DisplacedFramePointer ||
                  Op.RegistrationRoot == MedOp::RegistrationRootKind::
                                             RealignedRestoredStackPointer) &&
                 !registrationRootFrameCoordinate(Func, Op))
          Err("registration root has no checked source coordinate", Blk.Id,
              Op.Addr);
        else if (Op.RegistrationRoot == MedOp::RegistrationRootKind::
                                            RestoredCallbackStackPointer &&
                 !registrationCallbackStackCoordinate(Func, Op))
          Err("registration root has no suspended callback coordinate", Blk.Id,
              Op.Addr);
      } else if (Op.RegistrationStackOffset != 0)
        Err("restored stack offset has no registration runtime root", Blk.Id,
            Op.Addr);
      // SUBBYTES: input must be wider than output
      if (Op.Opcode == NdOp::SUBBYTES) {
        if (Op.NumInputs >= 1 && Op.Inputs[0].Size > 0 && Op.Output.Size > 0 &&
            Op.Inputs[0].Size < Op.Output.Size)
          Err("SUBBYTES input smaller than output", Blk.Id, Op.Addr);
      }
      // INT_ZEXT / INT_SEXT: input must be narrower than output
      if (Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::INT_SEXT) {
        if (Op.NumInputs >= 1 && Op.Inputs[0].Size > 0 && Op.Output.Size > 0 &&
            Op.Inputs[0].Size >= Op.Output.Size)
          Err("ZEXT/SEXT input not narrower than output", Blk.Id, Op.Addr);
      }
      // Binary ops: inputs should match output size (when both are non-zero)
      if (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB ||
          Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR ||
          Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_MULT) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          if (Op.Inputs[I].Size > 0 && Op.Output.Size > 0 &&
              !Op.Inputs[I].isConst() && Op.Inputs[I].Size != Op.Output.Size)
            LLVM_DEBUG(llvm::dbgs()
                       << "MedVerifier [" << PassName
                       << "]: size mismatch in binary op (input " << (int)I
                       << " sz=" << Op.Inputs[I].Size
                       << " vs output sz=" << Op.Output.Size << ")\n");
        }
      }
    }
  }

  // 2. Check block connectivity
  for (const auto &Blk : Func.Blocks) {
    for (int Succ : Blk.Succs) {
      if (Succ < 0 || Succ >= static_cast<int>(Func.Blocks.size()))
        Err("invalid successor block id", Blk.Id,
            Blk.Ops.empty() ? 0 : Blk.Ops.front().Addr);
    }
    for (int Pred : Blk.Preds) {
      if (Pred < 0 || Pred >= static_cast<int>(Func.Blocks.size()))
        Err("invalid predecessor block id", Blk.Id,
            Blk.Ops.empty() ? 0 : Blk.Ops.front().Addr);
    }
  }

  // 3. Check PHI nodes: each PHI should have args for all predecessors
  for (const auto &Blk : Func.Blocks) {
    for (const auto &Phi : Blk.Phis) {
      if (Phi.Output.Size == 0)
        Err("PHI with zero-size output", Blk.Id, 0);
      std::set<int> PhiPreds;
      for (const auto &[PredId, Arg] : Phi.Args)
        PhiPreds.insert(PredId);
      for (int Pred : Blk.Preds) {
        if (!PhiPreds.count(Pred))
          LLVM_DEBUG(llvm::dbgs() << "MedVerifier [" << PassName
                                  << "]: PHI missing arg for pred " << Pred
                                  << " in block " << Blk.Id << "\n");
      }
    }
  }

  // 4. Call clobbers are implicit SSA definitions, not unresolved locals.
  std::set<std::tuple<MedVar::VarKind, int, int>> ExplicitDefs;
  std::map<uint32_t, const MedOp *> CallSites;
  for (const MedBlock &Blk : Func.Blocks) {
    for (const MedOp &Op : Blk.Ops) {
      if (Op.Output.Id >= 0 && Op.Output.Size > 0)
        ExplicitDefs.emplace(Op.Output.Kind, Op.Output.Id, Op.Output.SSAVer);
      // A device-dispatched call still owns the volatile definitions
      // recorded for its physical INDIR_CALL by SSA.
      if (Op.CallSiteId != 0 &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           spuEffectMedShapeIsValid(
               Op, Op.Output.TheArch,
               *spu::effect(Intrinsic::SPUCallIndirect))) &&
          !CallSites.emplace(Op.CallSiteId, &Op).second)
        Err("duplicate call-site identity", Blk.Id, Op.Addr);
    }
    for (const PhiNode &Phi : Blk.Phis)
      ExplicitDefs.emplace(Phi.Output.Kind, Phi.Output.Id, Phi.Output.SSAVer);
  }
  std::set<std::tuple<MedVar::VarKind, int, int>> ClobberDefs;
  for (const MedCallClobber &Record : Func.CallClobbers) {
    const MedVar &Clobber = Record.Value;
    auto Key = std::make_tuple(Clobber.Kind, Clobber.Id, Clobber.SSAVer);
    if (Record.CallSiteId == 0 || !CallSites.count(Record.CallSiteId))
      Err("call clobber has no owning call site", -1, 0);
    else if ((Clobber.Kind != MedVar::Reg &&
              !(Clobber.Kind == MedVar::Flag &&
                getTargetRegInfo(Clobber.TheArch)
                    .isFlag(Clobber.RegOff, Clobber.Size))) ||
             Clobber.Id < 0 || Clobber.Size == 0)
      Err("invalid call-clobber definition", -1, 0);
    else if (Record.PreservedPrefixSize > 0 &&
             (Record.PreservedPrefixSize >= Clobber.Size ||
              Record.PreservedInput.Kind != MedVar::Reg ||
              Record.PreservedInput.Id != Clobber.Id ||
              Record.PreservedInput.SSAVer == Clobber.SSAVer ||
              Record.PreservedInput.RegOff != Clobber.RegOff ||
              Record.PreservedInput.Size != Clobber.Size ||
              Record.PreservedInput.TheArch != Clobber.TheArch))
      Err("invalid partially preserved call clobber", -1, 0);
    else if (ExplicitDefs.count(Key))
      Err("call clobber duplicates explicit definition", -1, 0);
    else if (!ClobberDefs.insert(Key).second)
      Err("duplicate call-clobber definition", -1, 0);
  }

  std::set<uint32_t> CandidateSites;
  for (const MedStructReturnCandidate &Candidate :
       Func.StructReturnCandidates) {
    if (Candidate.CallSiteId == 0 || !CallSites.count(Candidate.CallSiteId))
      Err("struct-return candidate has no owning call site", -1, 0);
    else if (!CandidateSites.insert(Candidate.CallSiteId).second)
      Err("duplicate struct-return candidate", -1, 0);
    if (Candidate.Fields.size() < 2)
      Err("struct-return candidate has fewer than two fields", -1, 0);
    for (const MedVar &Field : Candidate.Fields)
      if (Field.Kind != MedVar::Reg || Field.Id < 0 || Field.Size == 0)
        Err("invalid struct-return candidate field", -1, 0);
  }

  LLVM_DEBUG(if (OK) llvm::dbgs() << "MedVerifier [" << PassName << "]: OK ("
                                  << Func.Blocks.size() << " blocks)\n");
  return OK;
}

} // namespace neverd
