//===- I386SegmentPair.h - Native unlocked segmented CMPXCHG8B -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Carry one unprefixed pair comparison through LLVM. Neither a locked
/// atomic nor two independent word accesses have its memory semantics.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_I386SEGMENTPAIR_H
#define NEVERD_BACKEND_LLVM_X86_I386SEGMENTPAIR_H

#include "neverd/ir/NdOps.h"

#include <string>

namespace neverd {

struct I386SegmentPair {
  NdMemoryAddressSpace Space;

  static constexpr const char *Marker = "# neverd.i386.cmpxchg8b\n";
  // EDX:EAX is tied to the expected pair and receives the observed pair.
  // The address and both desired words are live inputs to the instruction.
  static constexpr const char *Constraints =
      "=A,r,{bx},{cx},0,~{memory},~{flags}";

  const char *segment() const {
    return Space == NdMemoryAddressSpace::X86FS ? "fs" : "gs";
  }

  std::string assembly() const {
    return std::string(Marker) + "cmpxchg8b %" + segment() + ":($1)";
  }
};

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_X86_I386SEGMENTPAIR_H
