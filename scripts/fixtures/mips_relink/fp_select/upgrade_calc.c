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
  return values[index].number;
#endif
}
