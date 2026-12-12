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
inline bool isLinuxKernelNoReturnName(llvm::StringRef Name) {
  return llvm::StringSwitch<bool>(Name)
      .Cases({"do_exit", "do_group_exit", "make_task_dead", "kthread_exit"},
             true)
      .Cases({"vpanic", "arm64_serror_panic", "panic_bad_stack"}, true)
      .Cases({"cpu_startup_entry", "usercopy_abort"}, true)
      .Default(false);
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LINUXKERNELNORETURN_H
