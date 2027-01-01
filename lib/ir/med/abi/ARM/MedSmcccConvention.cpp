//===- MedSmcccConvention.cpp - SMC Calling Convention --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// Arm's SMC Calling Convention (DEN0028) passes an SMC or HVC #0 its function
// identifier in w0/r0 and its arguments in x1-x7/r1-r7, and returns its
// results in x0-x3/r0-r3.  On ARM the procedure call standard preserves
// r4-r7, so a function's own values of them are no arguments it can name;
// a call is taken to read r0-r3, as PSCI's and most others' do.
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedSyscallConvention.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"

namespace neverd {

namespace {
constexpr uint64_t AArch64Arguments[] = {a64reg::X0, a64reg::X1, a64reg::X2,
                                         a64reg::X3, a64reg::X4, a64reg::X5,
                                         a64reg::X6, a64reg::X7};
constexpr uint64_t ARMArguments[] = {armreg::R0, armreg::R1, armreg::R2,
                                     armreg::R3};
} // namespace

llvm::ArrayRef<uint64_t> smcccArgumentRegisters(Arch TheArch, Intrinsic Lifted,
                                                uint64_t Immediate) {
  if (Immediate != 0)
    return {};
  if (TheArch == Arch::AArch64 &&
      (Lifted == Intrinsic::Smc || Lifted == Intrinsic::Hvc))
    return AArch64Arguments;
  if (TheArch == Arch::ARM &&
      (Lifted == Intrinsic::ArmSmc || Lifted == Intrinsic::ArmHvc))
    return ARMArguments;
  return {};
}

unsigned aarch64Smccc32BitInputCount(uint32_t FunctionId) {
  // DEN0028 architecture services and the uint32_t operands of DEN0057A.
  // SMCCC 1.3 uses bit 16 as an SVE hint independently of the service.
  switch (FunctionId & ~0x10000u) {
  case 0x80000000: // SMCCC_VERSION
  case 0x80008000: // SMCCC_ARCH_WORKAROUND_1
  case 0x80003fff: // SMCCC_ARCH_WORKAROUND_3
  case 0x81000010: // ARM_SMCCC_CPU_WORKAROUND_4193714 (Linux arm-smccc.h)
  case 0x8600ff01: // ARM_SMCCC_VENDOR_HYP_CALL_UID_FUNC_ID
  case 0xc5000021: // PV_TIME_ST
    return 1;
  case 0x80000001: // SMCCC_ARCH_FEATURES
  case 0x80000002: // SMCCC_ARCH_SOC_ID
  case 0x80007fff: // SMCCC_ARCH_WORKAROUND_2
  case 0xc5000020: // PV_TIME_FEATURES
    return 2;
  default:
    return 0;
  }
}

bool smcccInputCountIsValid(Arch TheArch, unsigned Count) {
  return (TheArch == Arch::AArch64 && Count &&
          Count <= std::size(AArch64Arguments)) ||
         (TheArch == Arch::ARM && Count == std::size(ARMArguments));
}

std::string smcccInlineAsmConstraints(Arch TheArch, unsigned Count) {
  std::string Constraints = TheArch == Arch::AArch64
                                ? "={x0},={x1},={x2},={x3}"
                                : "={r0},={r1},={r2},={r3}";
  for (unsigned Index = 0; Index < Count; ++Index) {
    if (Index < kSmcccResultCount) {
      Constraints += ',';
      Constraints += static_cast<char>('0' + Index);
    } else {
      Constraints += ",{x";
      Constraints += static_cast<char>('0' + Index);
      Constraints += '}';
    }
  }
  Constraints += ",~{memory}";
  return Constraints;
}

} // namespace neverd
