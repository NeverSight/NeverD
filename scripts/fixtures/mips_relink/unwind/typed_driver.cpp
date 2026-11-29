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

#ifdef TEST_NESTED_RETHROW
static bool rethrow;
static volatile unsigned catches, relay_cleanups;

#ifdef TEST_CLASS_CATCH
struct Prefix {
  uintptr_t marker;
};

struct Derived : Prefix, ExceptionValue {
  ~Derived() { ++destroyed; }
  static volatile unsigned destroyed;
};

volatile unsigned Derived::destroyed;
static bool test_class;
static unsigned class_catches;
static const ExceptionValue *expected_subobject;

extern "C" bool is_caught_subobject(const ExceptionValue &value) {
  return &value == expected_subobject;
}
#endif

struct RelayGuard {
  ~RelayGuard() { ++relay_cleanups; }
};

[[noreturn]] static __attribute__((noinline)) void throw_int() {
  _Unwind_Backtrace(observe, nullptr);
  throw 12;
}

extern "C" TEST_CALC_ISA __attribute__((noinline)) void raise_int() {
#ifdef TEST_CLASS_CATCH
  if (test_class) {
    RelayGuard guard;
    try {
      _Unwind_Backtrace(observe, nullptr);
      throw Derived{{0x12345678}, {93}};
    } catch (const Derived &whole) {
      const auto *base = static_cast<const ExceptionValue *>(&whole);
      const auto offset = reinterpret_cast<uintptr_t>(base) -
                          reinterpret_cast<uintptr_t>(&whole);
      if (offset == sizeof(uintptr_t) && whole.marker == 0x12345678) {
        expected_subobject = base;
        ++class_catches;
      }
      throw;
    }
  }
#endif
  if (!rethrow)
    throw_int();
  RelayGuard guard;
  try {
    throw_int();
  } catch (int &value) {
    if (value == 12)
      ++catches;
    throw;
  }
}
#else
extern "C" __attribute__((noinline)) void raise_int() {
  _Unwind_Backtrace(observe, nullptr);
  throw 12;
}
#endif

static int checked_catch() {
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

int main() {
  int direct = checked_catch();
#ifdef TEST_NESTED_RETHROW
  if (catches || relay_cleanups ||
      (reinterpret_cast<uintptr_t>(&raise_int) & 1) != expected_calc_isa_bit)
    return 184;
  rethrow = true;
  cleanups = 0;
  frames = 0;
  int nested = checked_catch();
  if (nested != direct || catches != 1 || relay_cleanups != 1)
    return 185;
#ifdef TEST_CLASS_CATCH
  test_class = true;
  cleanups = 0;
  frames = 0;
  relay_cleanups = 0;
  if (checked_catch() != 93 || class_catches != 1 || relay_cleanups != 1 ||
      Derived::destroyed != 1)
    return 187;
#endif
#endif
  return direct;
}
