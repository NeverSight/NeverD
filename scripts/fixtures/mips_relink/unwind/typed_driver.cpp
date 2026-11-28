#include "typed_calc.h"

#include <stdint.h>
#include <unwind.h>

static volatile unsigned frames, cleanups;

extern "C" __attribute__((noinline)) void record_cleanup() { ++cleanups; }

static _Unwind_Reason_Code observe(_Unwind_Context *context, void *) {
  uintptr_t function = reinterpret_cast<uintptr_t>(&calc);
  if (_Unwind_GetRegionStart(context) != (function & ~uintptr_t(1)))
    return _URC_NO_REASON;
  int before = -1;
  uintptr_t ip = _Unwind_GetIPInfo(context, &before);
  if ((function & 1) == expected_calc_isa_bit && !(ip & 1) && before == 0 &&
      ip == _Unwind_GetIP(context))
    ++frames;
  return _URC_END_OF_STACK;
}

extern "C" __attribute__((noinline)) void raise_int() {
  _Unwind_Backtrace(observe, nullptr);
  throw 12;
}

int main() {
  int result;
  try {
    result = calc();
  } catch (int) {
    result = 181;
  }
  if (cleanups != 1)
    return 182;
  if (frames != 1)
    return 183;
  return result;
}
