//===- X86SignMask.h - Masks that change a scalar's sign --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// SSE has no instruction for the sign of a floating scalar: `andps` with
/// every bit but the sign takes a magnitude, `xorps` with the sign alone
/// changes a sign, and `orps` with it makes a value negative.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_X86_X86SIGNMASK_H
#define NEVERD_IR_X86_X86SIGNMASK_H

#include "neverd/ir/NdOps.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>

namespace neverd {

/// What a mask does to the scalar in the low lane of a vector register.
struct X86SignMask {
  /// The scalar's width.
  uint8_t Bytes = 0;
  /// The sign bit is cleared first.
  bool Magnitude = false;
  /// The sign bit is flipped, after it was cleared where Magnitude says so.
  bool Negated = false;
};

/// The scalar whose sign \p Opcode changes with a mask whose 32-bit words
/// \p Word gives, or nullopt.  The mask alone tells its width: a double's
/// leaves the low word as it is.
inline std::optional<X86SignMask>
x86SignMask(NdOp Opcode,
            llvm::function_ref<std::optional<uint32_t>(unsigned)> Word) {
  constexpr uint32_t Sign = UINT32_C(1) << 31;
  const bool Clears = Opcode == NdOp::INT_AND;
  if (!Clears && Opcode != NdOp::INT_OR && Opcode != NdOp::INT_XOR)
    return std::nullopt;
  const uint32_t Changes = Clears ? ~Sign : Sign;
  const uint32_t Keeps = Clears ? ~uint32_t{0} : 0;
  const std::optional<uint32_t> Low = Word(0);
  if (!Low || (*Low != Changes && (*Low != Keeps || Word(1) != Changes)))
    return std::nullopt;
  return X86SignMask{
      static_cast<uint8_t>(*Low == Changes ? sizeof(float) : sizeof(double)),
      Opcode != NdOp::INT_XOR, !Clears};
}

} // namespace neverd

#endif // NEVERD_IR_X86_X86SIGNMASK_H
