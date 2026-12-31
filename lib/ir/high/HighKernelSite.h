//===- HighKernelSite.h - Single-occurrence kernel expressions --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHKERNELSITE_H
#define NEVERD_IR_HIGH_HIGHKERNELSITE_H

#include "neverd/ir/intrinsics/Intrinsics.h"

namespace neverd {

// A linker record describes one physical site. Copying the tail into
// exclusive arms would give a WARN_ONCE two state bits, or register two
// alternatives or exception entries. Folding distinct sites is also wrong.
constexpr bool isLinkedKernelSite(Intrinsic Id) {
  switch (Id) {
  case Intrinsic::X86LinuxWarn:
  case Intrinsic::X86LinuxJumpLabel:
  case Intrinsic::A64_LinuxAlternativeApplied:
  case Intrinsic::A64_LinuxFaultLoad:
  case Intrinsic::A64_LinuxFaultStore:
  case Intrinsic::A64_LinuxKVMAT:
  case Intrinsic::A64_LinuxCFIBreak:
    return true;
  default:
    return false;
  }
}

} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHKERNELSITE_H
