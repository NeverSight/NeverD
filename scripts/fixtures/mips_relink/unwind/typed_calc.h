//===- typed_calc.h - MIPS exception fixture entry ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Declares the function whose exception handler is relinked.

#ifndef NEVERD_SCRIPTS_FIXTURES_MIPS_RELINK_UNWIND_TYPED_CALC_H
#define NEVERD_SCRIPTS_FIXTURES_MIPS_RELINK_UNWIND_TYPED_CALC_H

#if defined(TEST_MIPS16_CALC)
extern "C" __attribute__((mips16)) int calc();
constexpr unsigned expected_calc_isa_bit = 1;
#elif defined(TEST_MICROMIPS_CALC)
extern "C" __attribute__((micromips)) int calc();
constexpr unsigned expected_calc_isa_bit = 1;
#else
extern "C" int calc();
constexpr unsigned expected_calc_isa_bit = 0;
#endif

#endif // NEVERD_SCRIPTS_FIXTURES_MIPS_RELINK_UNWIND_TYPED_CALC_H
