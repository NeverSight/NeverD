//===- Estimates.h - SPU base and step interpolation fields --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Generate the Cell/B.E. reciprocal and reciprocal square-root estimates
/// as continuous piecewise linear curves. The ISA specifies the encoding
/// and approximation bounds but leaves the exact coefficients to hardware.
/// Numerical cross-check: RPCS3/rpcs3, Emu/Cell/SPUThread.cpp, revision
/// 726ef09504caf7c6f39311bfaccc845e7862b69b (fraction and exponent data).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_SPU_ESTIMATES_H
#define NEVERD_LIB_IR_LOW_SPU_ESTIMATES_H

#include <array>
#include <cstdint>

namespace neverd::spu::estimate {

enum class Curve { Reciprocal, EvenExponent, OddExponent };

// A knot is measured in 13-bit base-fraction units. The independent
// variable X is 32 times the normalized significand. The low 19 input
// bits span two intervals in this grid. The flatter part of each curve
// uses one linear segment for both intervals.
constexpr unsigned split(Curve C) {
  return C == Curve::Reciprocal ? 20 : C == Curve::EvenExponent ? 2 : 4;
}

constexpr unsigned knot(Curve C, unsigned I) {
  constexpr uint64_t Scale = 1u << 12;
  constexpr uint64_t One = (1u << 13) * Scale;
  const unsigned X = 32 + I;
  const bool Reciprocal = C == Curve::Reciprocal;
  uint64_t Y;
  if (Reciprocal) {
    Y = One * 64 / X;
  } else {
    // Compute floor(One * sqrt(K / X)) without host floating point.
    const uint64_t Square =
        One * One * (C == Curve::EvenExponent ? 64 : 128) / X;
    uint64_t Low = One, High = 2 * One + 1;
    while (Low + 1 < High) {
      const uint64_t Middle = (Low + High) / 2;
      if (Middle * Middle <= Square)
        Low = Middle;
      else
        High = Middle;
    }
    Y = Low;
  }

  // Join the two exponent parities at sqrt(2) and clamp the lower
  // endpoint to the implicit leading one.
  if (I == 32 && C != Curve::OddExponent)
    return One / Scale;
  if ((I == 32 && C == Curve::OddExponent) ||
      (I == 0 && C == Curve::EvenExponent))
    return Y / Scale - 1;

  // Center the secant error by subtracting Y'' * width^2 / 16.
  // For X^-1 and X^-1/2, Y''/Y is 2/X^2 and 3/(4*X^2) respectively.
  const unsigned Width = I < split(C) ? 1 : 2;
  const unsigned Denominator = (Reciprocal ? 8 : 64) * X * X;
  const unsigned Adjustment = (Reciprocal ? 1 : 3) * Width * Width;
  const auto Corrected = Y * (Denominator - Adjustment) / Denominator;
  // These three Cell/B.E. grid points round one unit above the fitted
  // curve. Correct the shared knot so both adjacent segments still meet.
  const unsigned Raised = Reciprocal ? 15 : C == Curve::EvenExponent ? 10 : 16;
  return (Corrected + Scale / 2) / Scale + (I == Raised);
}

constexpr auto coefficients(Curve C) {
  std::array<uint32_t, 32> Result{};
  for (unsigned I = 0; I < Result.size(); ++I) {
    const unsigned Width = I < split(C) ? 1 : 2;
    const unsigned Start = I - I % Width;
    const unsigned Left = knot(C, Start);
    const unsigned Drop = Left - knot(C, Start + Width);
    const unsigned Step = Drop * 2 / Width;
    // FI measures its position from the start of the pair, including
    // for the segment in the second half.
    const unsigned Base = Left + (Start % 2) * Drop;
    Result[I] = ((Base - (1u << 13)) << 10) | Step;
  }
  return Result;
}

inline constexpr auto Reciprocal = coefficients(Curve::Reciprocal);
inline constexpr auto EvenRoot = coefficients(Curve::EvenExponent);
inline constexpr auto OddRoot = coefficients(Curve::OddExponent);

constexpr uint32_t evaluate(uint32_t Input, bool Root) {
  const unsigned Exponent = (Input >> 23) & 255;
  const unsigned Index = (Input >> 18) & 31;
  if (Root) {
    const auto &CurveData = Exponent & 1 ? OddRoot : EvenRoot;
    const unsigned E = Exponent ? (380 - Exponent) / 2 : 255;
    return (E << 23) | CurveData[Index];
  }
  const unsigned E = !Exponent ? 255 : Exponent < 253 ? 253 - Exponent : 0;
  return (Input & 0x80000000u) | (E << 23) | Reciprocal[Index];
}

} // namespace neverd::spu::estimate

#endif // NEVERD_LIB_IR_LOW_SPU_ESTIMATES_H
