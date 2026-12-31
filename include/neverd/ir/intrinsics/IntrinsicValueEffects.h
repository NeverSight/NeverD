//===- IntrinsicValueEffects.h - Intrinsic value effects --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Explicit intrinsic value effects.

#ifndef NEVERD_IR_INTRINSICS_INTRINSICVALUEEFFECTS_H
#define NEVERD_IR_INTRINSICS_INTRINSICVALUEEFFECTS_H

#include "neverd/ir/intrinsics/ARM/ARMExclusive.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/M68K/IntegerTrap.h"

#include <optional>

namespace neverd {

/// Whether Id only checks a condition and faults where it fails: alignment,
/// a division's divisor and quotient, BOUND's range and INTO's overflow.
/// It writes no register
/// and no memory.
constexpr bool onlyChecksForAFault(Intrinsic Id) {
  return m68k::hasTrapPredicate(Id) || Id == Intrinsic::RequireAligned ||
         Id == Intrinsic::X86RequireDivPrecondition || Id == Intrinsic::Bound ||
         Id == Intrinsic::Into;
}

/// Positive contracts for intrinsic operations whose complete effects are
/// explicit input/output values. This is stronger than isSideeffectIntrinsic:
/// a removable read-only memory operation still observes its address operand.
/// Unknown IDs and unlisted operations retain conservative effect handling.
/// Callers must also validate scalar operand kinds, the ID encoding, and the
/// absence of memory ordering/address-space annotations.
constexpr bool intrinsicHasOnlyValueEffects(Intrinsic Id, uint8_t NumInputs,
                                            uint16_t OutputSize,
                                            uint16_t FirstInputSize,
                                            uint16_t SecondInputSize = 0) {
  if (isPdepPextIntrinsic(Id)) {
    return intrinsicPdepPextShapeIsValid(Id, {.NumInputs = NumInputs,
                                              .IntrinsicIdIsConst = true,
                                              .IntrinsicIdSize = 2,
                                              .OutputIsWritableScalar = true,
                                              .OutputSize = OutputSize,
                                              .SourceIsScalar = true,
                                              .SourceSize = FirstInputSize,
                                              .MaskIsScalar = true,
                                              .MaskSize = SecondInputSize});
  }
  switch (Id) {
  case Intrinsic::X86LinuxWarnCompare:
    return NumInputs == 4 && OutputSize == 1 &&
           FirstInputSize == SecondInputSize &&
           (FirstInputSize == 1 || FirstInputSize == 2 || FirstInputSize == 4 ||
            FirstInputSize == 8);
  case Intrinsic::X87Fxam:
    // ST0 and the previous status word are explicit values. The x87 CFG owner
    // resolves physical tags; no operand is published or treated as memory.
    return NumInputs == 3 && OutputSize == 2 && FirstInputSize == 10 &&
           SecondInputSize == 2;
  case Intrinsic::ArmRbit:
    return NumInputs == 2 && OutputSize == 4 && FirstInputSize == 4;
  case Intrinsic::A64_Rbit:
    // Vector RBIT is lifted as independent one-byte scalar operations.
    return NumInputs == 2 && FirstInputSize == OutputSize &&
           (OutputSize == 1 || OutputSize == 4 || OutputSize == 8);
  default:
    return false;
  }
}

/// Intrinsics that read architectural state no register or memory analysis
/// models, such as a system register, and write no memory and no register
/// but their explicit output.  Reading that state is not a pure value effect,
/// so these stay out of intrinsicHasOnlyValueEffects.
constexpr bool intrinsicWritesOnlyItsOutput(Intrinsic Id) {
  switch (Id) {
#define NEVERD_RISCV_MACHINE_READ(Id, ...) case Intrinsic::Id:
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
#define NEVERD_RISCV_HPM(Id, ...) case Intrinsic::Id:
#define NEVERD_RISCV_COUNTER(Id, ...) case Intrinsic::Id:
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
  case Intrinsic::X86LinuxJumpLabel:
  case Intrinsic::A64_LinuxAlternativeApplied:
  case Intrinsic::SPUExternalEvent:
  case Intrinsic::Mrs:
  case Intrinsic::ArmMrs:
  case Intrinsic::ArmMrc:
  case Intrinsic::ArmMrrc:
  case Intrinsic::ArmThreadPointer:
  case Intrinsic::A64_GetFPSR:
  case Intrinsic::A64_GetFPCR:
  case Intrinsic::GoCurrentGoroutine:
  case Intrinsic::GoClosureContext:
    return true;
  default:
    return false;
  }
}

/// Intrinsics whose read changes nothing, so dead code elimination may drop
/// an unused one: the reads of the goroutine and the closure context Go's
/// internal ABI keeps in registers (GoCurrentGoroutine.h).  Reading a system
/// register can have an effect of its own (a FIFO's), so no such read is one.
constexpr bool intrinsicReadIsDiscardable(Intrinsic Id) {
  return Id == Intrinsic::GoCurrentGoroutine ||
         Id == Intrinsic::GoClosureContext;
}

/// An unused nontrapping EFLAGS image may disappear, and so may an unused read
/// that changes nothing (intrinsicReadIsDiscardable). Live reads retain their
/// occurrence: this grants no value-only, CSE or motion permission. The lifter
/// represents PUSHF stack adjustment and memory writes as separate operations.
constexpr bool intrinsicHasDiscardableStateRead(Intrinsic Id, uint8_t NumInputs,
                                                uint16_t OutputSize) {
  if (intrinsicReadIsDiscardable(Id))
    return NumInputs == 1 && OutputSize == 8;
  return Id == Intrinsic::Pushf && NumInputs == 1 &&
         (OutputSize == 2 || OutputSize == 4 || OutputSize == 8);
}

/// Intrinsics run for the system register they read into their destination
/// (`mrs x0, cntvct_el0`, `mrc p15, #0, r0, c13, c0, #3`, `mov rax, cr3`).
/// A function that returns that value returns a value, though the
/// instruction has side effects or no C name of its own.
constexpr bool intrinsicReadsSystemRegister(Intrinsic Id) {
  switch (Id) {
  case Intrinsic::RISCVSwapMachineCounter:
  case Intrinsic::RISCVSetMachineCounter:
  case Intrinsic::RISCVClearMachineCounter:
  case Intrinsic::RISCVSwapMISA:
  case Intrinsic::RISCVSetMISA:
  case Intrinsic::RISCVClearMISA:
#define NEVERD_RISCV_MACHINE_READ(Name, ...) case Intrinsic::Name:
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.def"
#define NEVERD_RISCV_HPM(Name, ...) case Intrinsic::Name:
#define NEVERD_RISCV_COUNTER(Name, ...) case Intrinsic::Name:
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
  case Intrinsic::Mrs:
  case Intrinsic::ArmMrs:
  case Intrinsic::ArmMrc:
  case Intrinsic::ArmMrrc:
  case Intrinsic::ArmThreadPointer:
  case Intrinsic::ReadCr0:
  case Intrinsic::ReadCr2:
  case Intrinsic::ReadCr3:
  case Intrinsic::ReadCr4:
  case Intrinsic::ReadCr8:
  case Intrinsic::ReadDr:
    return true;
  default:
    return false;
  }
}

/// Intrinsics that run a system call with its register contract and write
/// its result: what a function that returns it returns, an ntdll stub's
/// NTSTATUS among them.
constexpr bool intrinsicReturnsSystemCallResult(Intrinsic Id) {
  switch (Id) {
  case Intrinsic::A64LinuxSyscall:
  case Intrinsic::ArmLinuxSyscall:
  case Intrinsic::X64Syscall:
  case Intrinsic::X64WindowsSyscall:
    return true;
  default:
    return false;
  }
}

/// SMC and HVC, whose outputs the lift binds under the SMC Calling
/// Convention (SMC or HVC #0) are the call's results. Unlike the residual
/// status, a secondary result must be moved into the integer return register.
constexpr bool intrinsicReturnsSmcccResults(Intrinsic Id) {
  switch (Id) {
  case Intrinsic::Smc:
  case Intrinsic::Hvc:
  case Intrinsic::ArmSmc:
  case Intrinsic::ArmHvc:
    return true;
  default:
    return false;
  }
}

/// Operand roles of an intrinsic whose complete effects are its explicit
/// output and one access to the memory at an explicit address operand.  Input
/// indices count the constant intrinsic ID as input 0; AccessSize names the
/// constant access width.  A zero StoredValue marks a read; otherwise it is
/// the value the access writes or combines with the old memory value.
/// ReturnsMemoryValue is set when the output is the old memory value rather
/// than a status.  The exclusive monitor and the memory ordering these
/// operations carry are neither register nor memory values.
struct IntrinsicMemoryAccessRoles {
  uint8_t NumInputs = 0;
  uint8_t Address = 0;
  uint8_t StoredValue = 0;
  uint8_t AccessSize = 0;
  bool ReturnsMemoryValue = false;
};

/// Roles of exclusive accesses, patchable Linux loads and atomic
/// read-modify-writes in the shapes the lifters emit. Unknown IDs and
/// unlisted operations retain conservative effect handling.
constexpr std::optional<IntrinsicMemoryAccessRoles>
intrinsicMemoryAccessRoles(Intrinsic Id) {
  // [id, address, width] -> loaded value.
  constexpr IntrinsicMemoryAccessRoles ExclusiveLoad{.NumInputs = 3,
                                                     .Address = 1,
                                                     .AccessSize = 2,
                                                     .ReturnsMemoryValue =
                                                         true};
  // [id, value, address, width] -> status. The store may fail.
  constexpr IntrinsicMemoryAccessRoles ExclusiveStore{
      .NumInputs = 4, .Address = 2, .StoredValue = 1, .AccessSize = 3};
  if (const auto Access = armExclusiveAccess(Id))
    return Access->Store ? ExclusiveStore : ExclusiveLoad;
  switch (Id) {
  case Intrinsic::A64_LinuxAlternativeLoad:
    return IntrinsicMemoryAccessRoles{.NumInputs = 5,
                                      .Address = 1,
                                      .AccessSize = 2,
                                      .ReturnsMemoryValue = true};
  case Intrinsic::A64_Ldxr:
  case Intrinsic::A64_Ldaxr:
  case Intrinsic::A64_Ldxp:
  case Intrinsic::A64_Ldaxp:
    return ExclusiveLoad;
  case Intrinsic::A64_Stxr:
  case Intrinsic::A64_Stlxr:
  case Intrinsic::A64_Stxp:
  case Intrinsic::A64_Stlxp:
    return ExclusiveStore;
  case Intrinsic::M68KTestAndSet:
    // [id, mask, address, width] -> old byte.
    return IntrinsicMemoryAccessRoles{.NumInputs = 4,
                                      .Address = 2,
                                      .StoredValue = 1,
                                      .AccessSize = 3,
                                      .ReturnsMemoryValue = true};
  case Intrinsic::A64_AtomicAnd:
  case Intrinsic::A64_AtomicOr:
  case Intrinsic::A64_AtomicXor:
  case Intrinsic::A64_AtomicSmax:
  case Intrinsic::A64_AtomicSmin:
  case Intrinsic::A64_AtomicUmax:
  case Intrinsic::A64_AtomicUmin:
    // [id, operand, address, width, ordering] -> old value.
    return IntrinsicMemoryAccessRoles{.NumInputs = 5,
                                      .Address = 2,
                                      .StoredValue = 1,
                                      .AccessSize = 3,
                                      .ReturnsMemoryValue = true};
  default:
    return std::nullopt;
  }
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_INTRINSICVALUEEFFECTS_H
