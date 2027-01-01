//===- LowNoReturn.h - LowIR terminating-path proof --------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_LOWNORETURN_H
#define NEVERD_IR_LOW_LOWNORETURN_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {

/// Ends the ordinary path; exceptional successors remain reachable.
inline bool isUnconditionalNoReturn(const LowInstructionBoundary &Insn) {
  return hasLowInstructionControlFlag(Insn.ControlFlags,
                                      LowInstructionControlFlag::NoReturn) &&
         !hasLowInstructionControlFlag(Insn.ControlFlags,
                                       LowInstructionControlFlag::Conditional);
}

/// Whether a handler may resume a function where its graph has no edge to show
/// it. A registration frame without a complete proof has none: display recovery
/// defers the proof and those edges together. A frame with no scope or try
/// block only runs cleanups, which continue unwinding.
inline bool hasUnmodeledRegistrationResumption(
    const std::optional<ExceptionFunction> &Metadata,
    const std::optional<RegistrationStateAnalysis> &States) {
  if (!States || States->Complete || !Metadata || !Metadata->Registration)
    return false;
  return !Metadata->Registration->Scopes.empty() ||
         (Metadata->Cxx && !Metadata->Cxx->TryBlocks.empty());
}

/// Whether a store to \p Space at \p Address (a constant when \p Constant)
/// may write the i386 thread's exception list, fs:[0]: the function links a
/// registration node, whose handler can resume it after a throw where the
/// graph has no edge to show it unless a complete state proof models it.
inline bool mayLinkX86ExceptionRegistration(Arch TheArch,
                                            NdMemoryAddressSpace Space,
                                            bool Constant, uint64_t Address) {
  return TheArch == Arch::X86 && Space == NdMemoryAddressSpace::X86FS &&
         (!Constant || Address == 0);
}

/// A complete graph may end exclusively in loops. On ARM and AArch64 a proven
/// terminator on one path needs complete control-flow coverage: the other
/// edge of a conditional instruction can stop at an unread literal pool or
/// have an unknown table target and thus have no block in the graph.
inline bool hasNoReturnPathEvidence(Arch TheArch, bool SawTerminator,
                                    bool CompleteControlFlow) {
  return CompleteControlFlow ||
         (SawTerminator && TheArch != Arch::ARM && TheArch != Arch::AArch64);
}

/// A far transfer stops local execution but can reach the near caller
/// through a trampoline, as in x86 mixed-mode firmware calls. Neither the
/// transfer nor its destination proves the caller's continuation dead, and
/// neither does a near RET's jump to a word other than its return address,
/// whose target is a computed value.
inline bool terminalMayResumeCaller(Intrinsic Id) {
  return Id == Intrinsic::Retf || Id == Intrinsic::X86ReturnTransfer;
}

bool isArchitecturalNoReturn(const LowOp &Op);
inline bool isArchitecturalNoReturn(const LowOp &Op, Arch) {
  return isArchitecturalNoReturn(Op);
}

/// Follow ordinary and exceptional paths using exact instruction boundaries.
/// Returning or unknown exceptional destinations prevent a no-return proof.
/// A direct tail call ends its path where \p TailCalleeNeverReturns answers
/// that its target never returns; without that answer it returns.
bool lowFunctionNeverReturns(
    const LowFunc &Func, Arch TheArch,
    llvm::function_ref<bool(va_t)> TailCalleeNeverReturns = nullptr);

} // namespace neverd

#endif
