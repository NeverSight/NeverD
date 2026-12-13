//===- LinuxXstate.h - Linked x86 xstate contracts -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_X86_LINUXXSTATE_H
#define NEVERD_IR_X86_LINUXXSTATE_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <iterator>

namespace neverd::x86_linux {

struct StateOp {
  Intrinsic Id;
  Intrinsic IA32;
  Intrinsic AMD64;
  const char *Mnemonic;
  bool Mask;
  bool Trap;
  bool Replaces;

  constexpr Intrinsic base(Arch A) const {
    return A == Arch::X64 ? AMD64 : IA32;
  }
};

inline constexpr StateOp StateOps[] = {
#define NEVERD_LINUX_XSTATE(Id, IA32, AMD64, Mnemonic, Mask, Trap, Replaces)   \
  {Intrinsic::Id, Intrinsic::IA32, Intrinsic::AMD64, Mnemonic, Mask,           \
   Trap,          Replaces},
#include "neverd/ir/X86/LinuxXstate.def"
};

inline const StateOp *stateOp(Intrinsic Id) {
  // The same .def declares this contiguous run of intrinsic ids.
  const unsigned Index = unsigned(Id) - unsigned(StateOps[0].Id);
  return Index < std::size(StateOps) ? &StateOps[Index] : nullptr;
}

} // namespace neverd::x86_linux

#endif // NEVERD_IR_X86_LINUXXSTATE_H
