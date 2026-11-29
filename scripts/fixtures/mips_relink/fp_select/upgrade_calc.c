#include "upgrade.h"

__attribute__((noinline, section(".text.calc"))) double
calc(float a, float b, const volatile FPWord *values) {
#ifdef NEW_CALLEE
  double first = values[0].number;
  double second = values[1].number;
  return !(a < b) ? first : second;
#else
  union {
    float number;
    unsigned bits;
  } control = {.number = a};
  // This r21 implementation selects a memory address with integer operations.
  volatile unsigned index = 1u - (control.bits >> 31);
#ifdef USE_CLASSIC_FP_LOAD
  // The indirect call interworks with the classic reader on the r21 linker.
  double (*volatile load)(const volatile FPWord *) = read_fp;
  return load(&values[index]);
#else
  return values[index].number;
#endif
#endif
}
