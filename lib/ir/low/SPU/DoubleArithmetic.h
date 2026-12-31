//===- DoubleArithmetic.h - Cell SPU double precision ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Evaluate one doubleword with the original Cell/B.E. input rules and
/// nontrapping FPSCR exceptions. APFloat keeps the caller's floating-point
/// environment independent of the two SPU rounding modes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_SPU_DOUBLEARITHMETIC_H
#define NEVERD_LIB_IR_LOW_SPU_DOUBLEARITHMETIC_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"

#include <array>
#include <cstdint>
#include <optional>

namespace neverd::spu {

struct DoubleResult {
  uint64_t Bits;
  uint32_t Flags;
};

inline std::optional<DoubleResult> evaluateDouble(Intrinsic Id, uint64_t Left,
                                                  uint64_t Right,
                                                  uint64_t Accumulator,
                                                  unsigned Mode) {
  using Float = llvm::APFloat;
  constexpr std::array Modes = {Float::rmNearestTiesToEven, Float::rmTowardZero,
                                Float::rmTowardPositive,
                                Float::rmTowardNegative};
  if (Mode >= Modes.size())
    return std::nullopt;
  uint32_t Flags = 0;
  auto input = [&](uint64_t Bits) {
    Float V(Float::IEEEdouble(), llvm::APInt(64, Bits));
    if (V.isDenormal()) {
      Flags |= 0x100; // DENORM
      return Float::getZero(Float::IEEEdouble(), V.isNegative());
    }
    if (V.isNaN())
      Flags |= V.isSignaling() ? 0x600 : 0x200; // INV and NAN
    return V;
  };
  const auto A = input(Left);
  const auto B = input(Right);
  auto C = input(Accumulator);
  if (Id == Intrinsic::SPUDoubleMultiplySubtract ||
      Id == Intrinsic::SPUDoubleNegativeMultiplySubtract)
    C.changeSign();

  auto calculate =
      [&](Float &X, const Float &Y, const Float &Z,
          Float::roundingMode RM) -> std::optional<Float::opStatus> {
    switch (Id) {
    case Intrinsic::SPUDoubleAdd:
      return X.add(Y, RM);
    case Intrinsic::SPUDoubleSubtract:
      return X.subtract(Y, RM);
    case Intrinsic::SPUDoubleMultiply:
      return X.multiply(Y, RM);
    case Intrinsic::SPUDoubleMultiplyAdd:
    case Intrinsic::SPUDoubleMultiplySubtract:
    case Intrinsic::SPUDoubleNegativeMultiplyAdd:
    case Intrinsic::SPUDoubleNegativeMultiplySubtract:
      return X.fusedMultiplyAdd(Y, Z, RM);
    default:
      return std::nullopt;
    }
  };

  auto V = A;
  const auto Status = calculate(V, B, C, Modes[Mode]);
  if (!Status)
    return std::nullopt;
  if (*Status & Float::opInvalidOp)
    Flags |= 0x400;
  if (V.isNaN())
    return DoubleResult{0x7ff8000000000000ULL, Flags};

  if (*Status & Float::opInexact) {
    Flags |= 0x800;
    bool Tiny = V.isDenormal() || V.isZero();
    bool Overflow = *Status & Float::opOverflow;
    // A rounded endpoint alone cannot distinguish a tiny input which
    // rounded up from a normal one which rounded down. Likewise a
    // directed overflow can deliver the largest finite result. Revisit
    // just these endpoints with a wider exponent and truncate toward
    // zero so that crossing a power of two cannot be hidden by rounding.
    if (V.isSmallestNormalized() || V.isLargest()) {
      auto widen = [](Float X) {
        bool LosesInfo;
        X.convert(Float::IEEEquad(), Float::rmTowardZero, &LosesInfo);
        return X;
      };
      auto Wide = widen(A);
      calculate(Wide, widen(B), widen(C), Float::rmTowardZero);
      const int Exponent = llvm::ilogb(Wide);
      Tiny = Exponent < -1022;
      Overflow = Exponent > 1023;
    }
    // ISA 9.2.2 tests tininess before rounding, with inexactness.
    if (Tiny)
      Flags |= 0x1000;
    if (Overflow)
      Flags |= 0x2000;
  }

  // DFNMA and DFNMS negate the rounded result, including signed zero.
  // A default quiet NaN was handled above and stays positive.
  if (Id == Intrinsic::SPUDoubleNegativeMultiplyAdd ||
      Id == Intrinsic::SPUDoubleNegativeMultiplySubtract)
    V.changeSign();
  return DoubleResult{V.bitcastToAPInt().getZExtValue(), Flags};
}

} // namespace neverd::spu

#endif // NEVERD_LIB_IR_LOW_SPU_DOUBLEARITHMETIC_H
