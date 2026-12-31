//===- X86RegisterShuffle.h - Register-only vector shuffles --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Operand contracts for the two-vector x86 shuffles. Memory operands
/// have already become separate loads at this point.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_X86_X86REGISTERSHUFFLE_H
#define NEVERD_IR_INTRINSICS_X86_X86REGISTERSHUFFLE_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct X86RegisterShuffle {
  bool Immediate;
  unsigned MinBytes = 16;
  unsigned MaxBytes = 64;

  /// The caller has checked the intrinsic ID and the input array bounds.
  /// LowIR and MedIR differ only in how they represent the operands here.
  template <typename Operation, typename IsVector, typename Constant>
  bool matches(const Operation &Op, Arch A, IsVector Vector,
               Constant Bits) const {
    const unsigned Bytes = Op.Output.Size;
    if ((A != Arch::X86 && A != Arch::X64) ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.NumInputs != (Immediate ? 4 : 3) ||
        Op.Inputs[0].Size != sizeof(Intrinsic) ||
        (Bytes != 16 && Bytes != 32 && Bytes != 64) || Bytes < MinBytes ||
        Bytes > MaxBytes || !Vector(Op.Output))
      return false;
    for (unsigned I = 1; I < 3; ++I)
      if (!Vector(Op.Inputs[I]) || Op.Inputs[I].Size != Bytes)
        return false;
    return !Immediate || (Op.Inputs[3].isConst() && Op.Inputs[3].Size == 1 &&
                          Bits(Op.Inputs[3]) <= UINT8_MAX);
  }
};

constexpr std::optional<X86RegisterShuffle> x86RegisterShuffle(Intrinsic Id) {
  switch (Id) {
  case Intrinsic::Unpcklps:
  case Intrinsic::Unpckhps:
  case Intrinsic::Unpcklpd:
  case Intrinsic::Unpckhpd:
  case Intrinsic::Pshufb:
    return X86RegisterShuffle{false};
  case Intrinsic::Palignr:
  case Intrinsic::Shufps:
    return X86RegisterShuffle{true};
  case Intrinsic::Permd:
    return X86RegisterShuffle{false, 32};
  case Intrinsic::Perm2f128:
    return X86RegisterShuffle{true, 32, 32};
  default:
    return std::nullopt;
  }
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_X86_X86REGISTERSHUFFLE_H
