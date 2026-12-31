//===- AArch64LinuxFormat.h - Kernel format calls -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_AARCH64_AARCH64LINUXFORMAT_H
#define NEVERD_IR_MED_AARCH64_AARCH64LINUXFORMAT_H

#include "neverd/loader/AArch64LinuxKernel.h"

namespace neverd {

/// Number of fixed arguments through the format, or zero for other ABIs.
/// Only a direct, unchanged callee supplies this contract. The variadic
/// planner and storage recovery must agree on which operand is text.
constexpr unsigned aarch64LinuxFormatPrefix(AArch64LinuxRoutineABI ABI) {
  using Kind = AArch64LinuxRoutineABI;
  switch (ABI) {
  case Kind::Printk:
  case Kind::Panic:
    return 1;
  case Kind::BinderDebug:
  case Kind::DeviceLog:
    return 2;
  case Kind::WarnSlowpathFormat:
    return 3;
  case Kind::WarnSlowpathFormatTaint:
    return 4;
  default:
    return 0;
  }
}

} // namespace neverd

#endif // NEVERD_IR_MED_AARCH64_AARCH64LINUXFORMAT_H
