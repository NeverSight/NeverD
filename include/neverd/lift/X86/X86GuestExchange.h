//===- X86GuestExchange.h - Native guest register order -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_X86_X86GUESTEXCHANGE_H
#define NEVERD_LIFT_X86_X86GUESTEXCHANGE_H

#include "neverd/lift/X86/X86Regs.h"

namespace neverd {

/// In/out order, independent of any particular hypervisor ABI. In long mode
/// the last two inputs travel together in one R10:R8 operand.
inline constexpr uint64_t X86GuestRegisters[] = {
    x86reg::RAX, x86reg::RBX, x86reg::RCX, x86reg::RDX,
    x86reg::RSI, x86reg::RDI, x86reg::R8,  x86reg::R10};

} // namespace neverd

#endif
