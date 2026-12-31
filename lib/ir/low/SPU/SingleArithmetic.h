//===- SingleArithmetic.h - SPU extended-range single precision -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Evaluate extended-range arithmetic one SPU word at a time. Exponent
/// 255 is finite, exponent zero represents zero, and rounding truncates.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_SPU_SINGLEARITHMETIC_H
#define NEVERD_LIB_IR_LOW_SPU_SINGLEARITHMETIC_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"

#include <cstdint>
#include <optional>

namespace neverd::spu {

struct SingleResult {
  uint32_t Bits;
  uint32_t Flags;
};

inline uint32_t singleInputFlags(uint32_t Bits) {
  const auto Magnitude = Bits & 0x7fffffffu;
  return Magnitude >= 0x7f800000u || (Magnitude && Magnitude < 0x00800000u);
}

// FI consumes the low 19 bits of A as a fraction, and the 13-bit base
// and 10-bit step in B. Evaluate both terms with 32 fractional bits. The
// difference is in (7/8, 2), so normalization needs at most one shift.
inline SingleResult interpolate(uint32_t A, uint32_t B) {
  const uint32_t Flags = singleInputFlags(A) | singleInputFlags(B);
  unsigned Exponent = (B >> 23) & 255;
  if (!Exponent)
    return {0, Flags};
  const uint64_t Base = 8192 + ((B >> 10) & 8191);
  const uint32_t Product = (B & 1023) * (A & 0x7ffff);
  uint64_t Value = (Base << 19) - Product;
  if (Value < (uint64_t{1} << 32)) {
    --Exponent;
    if (!Exponent)
      return {0, Flags | 3};
    Value <<= 1;
  }
  const uint32_t Fraction = (Value >> 9) & 0x7fffff;
  return {(B & 0x80000000u) | (Exponent << 23) | Fraction, Flags};
}

inline std::optional<SingleResult>
evaluateSingle(Intrinsic Id, uint32_t Left, uint32_t Right, uint32_t Addend) {
  if (Id == Intrinsic::SPUSingleInterpolate)
    return interpolate(Left, Right);

  // A binary64 exponent covers the whole product range and the smallest
  // cancellation residual. Truncating to 53 bits and then to 24 bits
  // gives the same result as a single truncation to 24 bits.
  using Float = llvm::APFloat;
  constexpr uint64_t Bias = uint64_t{1023 - 127} << 52;
  constexpr unsigned Shift = 52 - 23;
  constexpr uint32_t Sign = 0x80000000u;
  auto input = [](uint32_t Bits) {
    const uint64_t Magnitude = Bits & ~Sign;
    if (Magnitude < 0x00800000)
      return Float::getZero(Float::IEEEdouble());
    const auto Value =
        (uint64_t(Bits & Sign) << 32) | (Bias + (Magnitude << Shift));
    return Float(Float::IEEEdouble(), llvm::APInt(64, Value));
  };
  auto A = input(Left);
  const auto B = input(Right);
  auto C = input(Addend);
  constexpr auto RM = Float::rmTowardZero;
  Float::opStatus Status;
  switch (Id) {
  case Intrinsic::SPUSingleAdd:
    Status = A.add(B, RM);
    break;
  case Intrinsic::SPUSingleSubtract:
    Status = A.subtract(B, RM);
    break;
  case Intrinsic::SPUSingleMultiply:
    Status = A.multiply(B, RM);
    break;
  case Intrinsic::SPUSingleMultiplyAdd:
  case Intrinsic::SPUSingleMultiplySubtract:
  case Intrinsic::SPUSingleNegativeMultiplySubtract:
    if (Id == Intrinsic::SPUSingleMultiplySubtract)
      C.changeSign();
    if (Id == Intrinsic::SPUSingleNegativeMultiplySubtract)
      A.changeSign();
    Status = A.fusedMultiplyAdd(B, C, RM);
    break;
  default:
    return std::nullopt;
  }

  uint32_t Flags = singleInputFlags(Left) | singleInputFlags(Right) |
                   singleInputFlags(Addend);
  if (A.isZero())
    return SingleResult{0, Flags};
  const auto Magnitude =
      A.bitcastToAPInt().getZExtValue() & 0x7fffffffffffffffULL;
  if (Magnitude < Bias + (uint64_t{1} << 52))
    return SingleResult{0, Flags | 3}; // UNF and DIFF
  const uint32_t ResultSign = A.isNegative() ? Sign : 0;
  constexpr auto Max = Bias + (uint64_t{0x7fffffff} << Shift);
  // OVF tests the exact result before truncation. If the truncated
  // binary64 value is Smax, use its inexact bit to resolve the boundary.
  if (Magnitude > Max || (Magnitude == Max && (Status & Float::opInexact)))
    return SingleResult{ResultSign | 0x7fffffffu, Flags | 5}; // OVF and DIFF
  const uint32_t Bits = ResultSign | uint32_t((Magnitude - Bias) >> Shift);
  return SingleResult{Bits, Flags | singleInputFlags(Bits)};
}

} // namespace neverd::spu

#endif // NEVERD_LIB_IR_LOW_SPU_SINGLEARITHMETIC_H
