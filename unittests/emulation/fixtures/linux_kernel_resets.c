//===- linux_kernel_resets.c - Reset consumer observations -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_resets\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Device;
struct Reset;
extern struct Reset *__devm_reset_control_get(struct Device *, const char *,
                                              int, _Bool, _Bool, _Bool);
extern int reset_control_assert(struct Reset *);
extern int reset_control_deassert(struct Reset *);
extern int reset_control_status(struct Reset *);
extern int reset_control_reset(struct Reset *);
extern int reset_control_rearm(struct Reset *);
extern int reset_control_acquire(struct Reset *);
extern void reset_control_release(struct Reset *);
extern void reset_control_put(struct Reset *);

Word guest_resets(struct Device *Dev) {
  struct Reset *R = __devm_reset_control_get(Dev, "bus", 0, 1, 1, 0);
  if ((Word)R >= (Word)-4095)
    return (Word)R == (Word)-517 ? 43 : 1;
  if (!R)
    return reset_control_reset(R) == 0 ? 44 : 2;
  if (reset_control_deassert(R) || reset_control_deassert(R) ||
      reset_control_status(R) || reset_control_assert(R) ||
      reset_control_assert(R))
    return 3;
  int Error = reset_control_reset(R);
  if (Error)
    return Error == -5 ? 45 : 4;
  if (reset_control_reset(R) || reset_control_rearm(R) ||
      reset_control_rearm(R))
    return 5;
  return 42;
}

// Separate entry point exercises the Linux 6.13+ getter signature.
extern struct Reset *__reset_control_get(struct Device *, const char *, int,
                                         unsigned);

Word guest_reset_exclusive(struct Device *Dev) {
  struct Reset *R = __reset_control_get(Dev, 0, 7, 2);
  if (!R || (Word)R >= (Word)-4095)
    return 1;
  int Error = reset_control_acquire(R);
  if (!Error) {
    if (reset_control_deassert(R) || reset_control_assert(R))
      return 2;
    reset_control_release(R);
    if (reset_control_reset(R) != -1)
      return 3;
  }
  reset_control_put(R);
  return !Error ? 42 : Error == -16 ? 46 : 4;
}

Word guest_reset_pulse(struct Reset *R) {
  return reset_control_reset(R) ? 1 : 42;
}

struct Line;
extern struct Line *gpiod_get_optional(struct Device *, const char *, int);
extern void gpiod_put(struct Line *);

Word guest_reset_unwind(struct Device *Dev) {
  struct Line *L = gpiod_get_optional(Dev, "reset", 3);
  if ((Word)L >= (Word)-4095)
    return 1;
  struct Reset *R = __reset_control_get(Dev, "phy", 0, 6);
  if ((Word)R >= (Word)-4095) {
    gpiod_put(L);
    return (Word)R == (Word)-517 ? 42 : 2;
  }
  return 3;
}
