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
      // The arm64 CPU hotplug hook ends in BUG() if shutdown returns.
      // Its panic path ends in local_cpu_stop. Do not fall through into
      // the next entry's KCFI word after either kind of BL.
      .Cases({"cpu_die", "panic_smp_self_stop", "__kvm_nvhe_hyp_panic",
              "__kvm_nvhe_hyp_panic_bad_stack"},
             GlobalText)
      // Linux init/main.c ends rest_init in cpu_startup_entry even in
      // releases predating the explicit __noreturn declaration.
      .Cases({"cpu_startup_entry", "rest_init", "usercopy_abort"}, GlobalText)
      .Default(false);
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LINUXKERNELNORETURN_H
