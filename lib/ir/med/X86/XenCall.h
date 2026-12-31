//===- XenCall.h - x86 Linux Xen operation words ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_XENCALL_H
#define NEVERD_IR_MED_X86_XENCALL_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>

namespace neverd::xen {

inline constexpr unsigned SchedOp = 29;
inline constexpr unsigned Mca = 48;
inline constexpr unsigned Shutdown = 2;
inline constexpr unsigned PinOverride = 7;

// include/xen/interface/xen.h and arch/x86/include/asm/xen/hypercall.h.
// Count machine payload words, not C parameters of an inline wrapper. Only
// the amd64 kernel uses the PV-only wrappers; e.g. update_descriptor has
// two 64-bit values, which cannot be represented by two i386 words.
constexpr unsigned
payloadWords(Arch TheArch, uint64_t Selector,
             std::optional<uint64_t> Command = std::nullopt) {
  switch (Selector) {
  case 7:   // platform_op
  case Mca: // x86 arch_0
    return 1;
  case 12: // memory_op
  case 13: // multicall
  case 15: // set_timer_op
  case 17: // xen_version
  case 21: // vm_assist
  case 32: // event_channel_op
  case 33: // physdev_op
  case 34: // hvm_op
  case 40: // xenpmu_op
    return 2;
  case 18: // console_io
  case 20: // grant_table_op
  case 24: // vcpu_op
  case 41: // dm_op
    return 3;
  case SchedOp:
    // include/xen/interface/sched.h. SCHEDOP_shutdown also has a suspend
    // form with a third word in DX. An unknown command is not a short form.
    return Command && *Command <= PinOverride && *Command != Shutdown ? 2 : 5;
  }
  if (TheArch != Arch::X64)
    return 5;
  switch (Selector) {
  case 0: // set_trap_table
  case 9: // get_debugreg
    return 1;
  case 2:  // set_gdt
  case 8:  // set_debugreg
  case 10: // update_descriptor
  case 25: // set_segment_base
  case 30: // callback_op
    return 2;
  case 14: // update_va_mapping
    return 3;
  case 1:  // mmu_update
  case 26: // mmuext_op
    return 4;
  default:
    return 5;
  }
}

} // namespace neverd::xen

#endif // NEVERD_IR_MED_X86_XENCALL_H
