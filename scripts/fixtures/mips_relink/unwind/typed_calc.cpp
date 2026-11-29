#include "typed_calc.h"

extern "C" void record_cleanup();

struct Guard {
  ~Guard() { record_cleanup(); }
};

extern "C" __attribute__((noinline, section(".code_calc"))) int calc() {
  try {
    Guard guard;
    raise_int();
  } catch (CATCH_TYPE value) {
    return value + BIAS;
#ifdef TEST_CLASS_CATCH
  } catch (const ExceptionValue &value) {
    return is_caught_subobject(value) ? value.value : 186;
#endif
  }
  return 180;
}
