// ARM32 side-effect intrinsics — included by Intrinsics.cpp.
// Macro: SIDEEFFECT(IntrinsicId)
//
// These intrinsics have observable side effects and must not be
// eliminated as dead even when their result is unused.

// barriers
SIDEEFFECT(Intrinsic::ArmDmb);
SIDEEFFECT(Intrinsic::ArmDsb);
SIDEEFFECT(Intrinsic::ArmIsb);
// traps
SIDEEFFECT(Intrinsic::ArmSvc);
SIDEEFFECT(Intrinsic::ArmHvc);
SIDEEFFECT(Intrinsic::ArmSmc);
SIDEEFFECT(Intrinsic::ArmBkpt);
SIDEEFFECT(Intrinsic::ArmHlt);
SIDEEFFECT(Intrinsic::ArmUdf);
// coprocessor and status register writes
SIDEEFFECT(Intrinsic::ArmMcr);
SIDEEFFECT(Intrinsic::ArmMcrr);
SIDEEFFECT(Intrinsic::ArmMsr);
SIDEEFFECT(Intrinsic::ArmCps);
// exclusive / atomic
#define NEVERD_ARM_EXCLUSIVE(Opcode, Id, ...) SIDEEFFECT(Intrinsic::Id);
#include "neverd/ir/intrinsics/ARM/ARMExclusive.def"
SIDEEFFECT(Intrinsic::ArmClrex);
SIDEEFFECT(Intrinsic::ArmLinuxSyscall);
// An address can name a device, even if the result is unused.
SIDEEFFECT(Intrinsic::Arm7Ldrsh);
// Zero divisors cannot be dropped even when no result is used.
SIDEEFFECT(Intrinsic::ArmGBADiv);
SIDEEFFECT(Intrinsic::ArmGBADivArm);
SIDEEFFECT(Intrinsic::ArmGBASoftReset);
SIDEEFFECT(Intrinsic::ArmGBAHardReset);
SIDEEFFECT(Intrinsic::ArmGBARegisterRamReset);
SIDEEFFECT(Intrinsic::ArmGBAHalt);
SIDEEFFECT(Intrinsic::ArmGBAStop);
SIDEEFFECT(Intrinsic::ArmGBAIntrWait);
SIDEEFFECT(Intrinsic::ArmGBAVBlankIntrWait);
SIDEEFFECT(Intrinsic::ArmGBACustomHalt);
