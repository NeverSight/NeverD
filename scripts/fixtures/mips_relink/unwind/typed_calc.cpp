#include "typed_calc.h"

extern "C" void record_cleanup();
extern "C" void raise_int();

struct Guard {
  ~Guard() { record_cleanup(); }
};

extern "C" __attribute__((noinline, section(".code_calc"))) int calc() {
  try {
    Guard guard;
    raise_int();
  } catch (CATCH_TYPE value) {
    return value + BIAS;
  }
  return 180;
}
