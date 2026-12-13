//===- LinuxKernelNoReturn.h - Linux kernel termination ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIBC_LINUXKERNELNORETURN_H
#define NEVERD_LIBC_LINUXKERNELNORETURN_H

#include "llvm/ADT/StringSwitch.h"

namespace neverd::libc {

/// Exact definitions in a recognized kernel only. These are not libc names
/// and do not imply a zero-argument prototype or a calling convention.
inline bool isLinuxKernelNoReturnName(llvm::StringRef Name,
                                      bool GlobalText = true) {
  return llvm::StringSwitch<bool>(Name)
      .Cases({"skb_panic", "skb_under_panic", "skb_over_panic"}, true)
      .Cases({"__panic_unhandled", "local_cpu_stop", "nmi_panic_self_stop"},
             true)
      .Cases({"__hyp_call_panic", "__kvm_nvhe___kvm_host_psci_cpu_entry"}, true)
      .Cases({"__kvm_nvhe___host_enter", "rust_helper_BUG",
              "kunit_try_catch_throw"},
             GlobalText)
      .Cases({"do_exit", "do_group_exit", "make_task_dead", "kthread_exit"},
             GlobalText)
      .Cases({"vpanic", "arm64_serror_panic", "panic_bad_stack"}, GlobalText)
      .Cases({"cpu_startup_entry", "usercopy_abort"}, GlobalText)
      .Default(false);
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LINUXKERNELNORETURN_H
