//===- AArch64MemoryTag.h - Exact memory-tag operations --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Memory-tag operations without a matching LLVM intrinsic. Preserve each
/// instruction intact: the multi-granule block size is CPU dependent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64MEMORYTAG_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64MEMORYTAG_H

#include "neverd/ir/intrinsics/Intrinsics.h"

namespace neverd::aarch64_mte {

inline constexpr char BadAccess[] = "malformed AArch64 memory-tag access";

// IRG with a proven dead address operand. Preserve tag generation even if
// the result is discarded: the instruction advances architectural state.
inline constexpr char RandomTagAsm[] = "irg $0, $0";
inline constexpr char RandomTagConstraints[] = "=r";

struct Operation {
  Intrinsic Id;
  const char *MachineAsm;

  constexpr bool loadsTags() const { return Id == Intrinsic::Ldgm; }
  constexpr const char *constraints() const {
    return loadsTags() ? "=r,r,~{memory}" : "r,r,~{memory}";
  }
};

inline constexpr Operation Operations[] = {
    {Intrinsic::Stzg, "stzg $0, [$1]"},   {Intrinsic::St2g, "st2g $0, [$1]"},
    {Intrinsic::Stz2g, "stz2g $0, [$1]"}, {Intrinsic::Stgm, "stgm $0, [$1]"},
    {Intrinsic::Stzgm, "stzgm $0, [$1]"}, {Intrinsic::Ldgm, "ldgm $0, [$1]"},
};

constexpr const Operation *operation(Intrinsic Id) {
  for (const auto &Op : Operations)
    if (Id == Op.Id)
      return &Op;
  return nullptr;
}

} // namespace neverd::aarch64_mte

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64MEMORYTAG_H
