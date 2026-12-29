//===- ReadUnknownArgument.h - Unknown word a callee reads ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Mark an argument its callee reads and for which recovery has no value.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_READUNKNOWNARGUMENT_H
#define NEVERD_IR_MED_READUNKNOWNARGUMENT_H

#include "neverd/ir/med/MedIR.h"

namespace neverd {

/// A call passes a variadic routine the arguments it sets.  The routine reads
/// no others, so a word the call leaves unset takes zero.  Where the call's
/// literal format converts such a word, the routine does read it, and zero
/// would be a value nothing established: its operand carries this mark, which
/// every emitter prints as an unknown value.
struct ReadUnknownArgument {
  static MedVar make(uint16_t Size, Arch TheArch) {
    MedVar V = MedVar::makeUnspecified(Size, TheArch);
    V.SSAVer = Version;
    return V;
  }

  static bool is(const MedVar &V) {
    return V.Kind == MedVar::Unspecified && V.SSAVer == Version;
  }

private:
  /// Unbound unspecified values keep version zero, and those with a stack
  /// coordinate (Win64CallStackInput) count up from it.
  static constexpr int Version = -1;
};

} // namespace neverd

#endif // NEVERD_IR_MED_READUNKNOWNARGUMENT_H
