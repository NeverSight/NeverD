//===- MIPSWordDivision.h - Checked MIPS word division ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Form a signed divisor for source expressions after the zero check.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_MIPS_MIPSWORDDIVISION_H
#define NEVERD_IR_INTRINSICS_MIPS_MIPSWORDDIVISION_H

#include "neverd/ir/NdOps.h"

#include <cstdint>

namespace neverd::mips {
/// The caller has established a nonzero divisor. The one signed pair that
/// overflows in C has the same low quotient and remainder as MIN / +1.
template <class Value, class Constant, class Operation>
Value checkedSignedWordDivisor(Value Dividend, Value Divisor, Constant Word,
                               Operation Emit) {
  const auto Min = Emit(NdOp::INT_EQUAL, 1, Dividend, Word(0x80000000u));
  const auto MinusOne = Emit(NdOp::INT_EQUAL, 1, Divisor, Word(UINT32_MAX));
  const auto Overflow = Emit(NdOp::BOOL_AND, 1, Min, MinusOne);
  return Emit(NdOp::SELECT, 4, Overflow, Word(1), Divisor);
}
} // namespace neverd::mips

#endif // NEVERD_IR_INTRINSICS_MIPS_MIPSWORDDIVISION_H
