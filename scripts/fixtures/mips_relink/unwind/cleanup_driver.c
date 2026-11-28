#include <stdint.h>
#include <unwind.h>

extern void halt(int) __attribute__((noreturn));
extern void calc(unsigned);
unsigned driver(void);
static volatile unsigned count, seen_calc;
static volatile unsigned values[2];
static struct _Unwind_Exception exception, search;
static int token;

void record(unsigned *value) {
  if (count == 2)
    halt(181);
  values[count++] = *value;
}

static _Unwind_Reason_Code stop(int version, _Unwind_Action actions,
                                _Unwind_Exception_Class cls,
                                struct _Unwind_Exception *object,
                                struct _Unwind_Context *ctx, void *arg) {
  if (version != 1 || !(actions & _UA_FORCE_UNWIND) ||
      !(actions & _UA_CLEANUP_PHASE) || cls != exception.exception_class ||
      object != &exception || arg != &token)
    halt(182);
  uintptr_t start = _Unwind_GetRegionStart(ctx);
  int before = -1;
  uintptr_t ip = _Unwind_GetIP(ctx);
  if ((start & 1) || (ip & 1) || _Unwind_GetIPInfo(ctx, &before) != ip || before != 0)
    halt(180);
  if (start == ((uintptr_t)calc & ~(uintptr_t)1)) {
    // _Unwind_Resume visits the landing-pad frame again after cleanup.
    if (values[0] != 5 || (seen_calc ? count != 2 : count != 1))
      halt(183);
    ++seen_calc;
  }
  if (start == ((uintptr_t)driver & ~(uintptr_t)1)) {
    if (seen_calc != 2 || count != 2 || values[0] != 5)
      halt(184);
    halt(values[0] + values[1]);
  }
  if (actions & _UA_END_OF_STACK)
    halt(185);
  return _URC_NO_REASON;
}

__attribute__((noinline)) static void start_unwind(void) {
  search.exception_class = 0x4e444d4950534501ULL;
  if (_Unwind_RaiseException(&search) != _URC_END_OF_STACK || count != 0)
    halt(186);
  exception.exception_class = search.exception_class;
  _Unwind_ForcedUnwind(&exception, stop, &token);
  halt(187);
}

__attribute__((noinline)) void inner(void) {
  unsigned value __attribute__((cleanup(record))) = 5;
  start_unwind();
}

__attribute__((noinline)) unsigned driver(void) {
  calc(7);
  return 188;
}
