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
#define TEST_CALC_ISA __attribute__((mips16))
constexpr unsigned expected_calc_isa_bit = 1;
#elif defined(TEST_MICROMIPS_CALC)
#define TEST_CALC_ISA __attribute__((micromips))
constexpr unsigned expected_calc_isa_bit = 1;
#else
#define TEST_CALC_ISA
constexpr unsigned expected_calc_isa_bit = 0;
#endif

extern "C" TEST_CALC_ISA int calc();
#ifdef TEST_CLASS_CATCH
struct ExceptionValue {
  int value;
};

extern "C" bool is_caught_subobject(const ExceptionValue &value);
#endif
#ifdef TEST_NESTED_RETHROW
extern "C" TEST_CALC_ISA void raise_int();
#else
extern "C" void raise_int();
#endif

#endif // NEVERD_SCRIPTS_FIXTURES_MIPS_RELINK_UNWIND_TYPED_CALC_H
