#pragma once

#if defined(TEST_MIPS16_CALC)
extern "C" __attribute__((mips16)) int calc();
constexpr unsigned expected_calc_isa_bit = 1;
#else
extern "C" int calc();
constexpr unsigned expected_calc_isa_bit = 0;
#endif
