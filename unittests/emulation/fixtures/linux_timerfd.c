//===- linux_timerfd.c - Independent LP64 timer descriptor syscalls ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long U;
extern U linux_service(U, U, U, U);
struct Spec {
  long period_s, period_ns, delay_s, delay_ns;
};
#if defined(__aarch64__)
enum {
  Create = 85,
  Set = 86,
  Get = 87,
  Dup = 23,
  Close = 57,
  Read = 63,
  ReadV = 65,
  Write = 64,
  Sleep = 101,
  Exit = 93
};
static U set(U fd, U flags, const struct Spec *value, struct Spec *old) {
  register U x0 __asm__("x0") = fd;
  register U x1 __asm__("x1") = flags;
  register U x2 __asm__("x2") = (U)value;
  register U x3 __asm__("x3") = (U)old;
  register U x8 __asm__("x8") = Set;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x1), "r"(x2), "r"(x3), "r"(x8)
                   : "memory");
  return x0;
}
#else
enum {
  Create = 283,
  Set = 286,
  Get = 287,
  Dup = 32,
  Close = 3,
  Read = 0,
  ReadV = 19,
  Write = 1,
  Sleep = 35,
  Exit = 60
};
static U set(U fd, U flags, const struct Spec *value, struct Spec *old) {
  U result;
  register U r10 __asm__("r10") = (U)old;
  __asm__ volatile("syscall"
                   : "=a"(result)
                   : "a"((U)Set), "D"(fd), "S"(flags), "d"(value), "r"(r10)
                   : "rcx", "r11", "memory");
  return result;
}
#endif
static void check(int pass, U status) {
  if (!pass) {
    linux_service(Exit, status, 0, 0);
    __builtin_trap();
  }
}
static U read_count(U fd, U *out) {
  return linux_service(Read, fd, (U)out, sizeof(*out));
}
static U get(U fd, struct Spec *out) {
  return linux_service(Get, fd, (U)out, 0);
}

void process_main(U *stack) {
  const char **args = (const char **)(stack + 1);
  check(stack[0] == 3, 1);
  struct Spec next, old;
  next.period_s = next.period_ns = next.delay_s = next.delay_ns = 0;
  U value = 999;
  check(linux_service(Create, 2, 0, 0) == (U)-22, 2);
  check(linux_service(Create, 1, 1, 0) == (U)-22, 3);
  check(set(99, 8, 0, 0) == (U)-14, 4);
  check(set(99, 8, &next, 0) == (U)-22, 5);
  check(set(99, 0, &next, 0) == (U)-9, 6);
  check(get(99, 0) == (U)-9 && get(1, 0) == (U)-22, 7);
  U fd = linux_service(Create, 1, 0x80800, 0);
  check(fd == 3, 8);
  if (args[1][0] == 'v') {
    const int iter = args[2][0] == '1';
    unsigned a = 0, b = ~0U;
    struct {
      void *base;
      U length;
    } v[] = {{&a, 4}, {&b, 4}};
    const U pause[] = {0, 1000000};
    next.delay_ns = 1;
    check(!set(fd, 0, &next, 0), 60);
    check(!linux_service(Sleep, (U)pause, 0, 0), 61);
    check(linux_service(ReadV, fd, (U)v, 2) == (iter ? 8 : (U)-22), 62);
    if (iter) {
      check(a == 1 && !b && read_count(fd, &value) == (U)-11, 63);
      check(!set(fd, 0, &next, 0), 64);
      check(!linux_service(Sleep, (U)pause, 0, 0), 65);
      a = 0;
      v[1].base = (void *)1;
      check(linux_service(ReadV, fd, (U)v, 2) == 4 && a == 1, 66);
      check(read_count(fd, &value) == (U)-11, 67);
    } else {
      check(a == 0 && b == ~0U, 68);
      v[0].base = &value;
      v[0].length = v[1].length = 8;
      v[1].base = (void *)1;
      check(linux_service(ReadV, fd, (U)v, 2) == 8 && value == 1, 69);
    }
    linux_service(Exit, 0, 0, 0);
    __builtin_trap();
  }
  check(get(fd, &old) == 0 && !old.delay_ns && !old.period_ns, 9);
  check(get(fd, 0) == (U)-14, 10);
  check(read_count(fd, &value) == (U)-11 && value == 999, 11);
  check(linux_service(Read, fd, 0, 7) == (U)-22, 12);
  check(linux_service(Write, fd, (U)&value, 8) == (U)-22, 13);
  next.period_ns = 1000000000;
  check(set(fd, 0, &next, 0) == (U)-22, 14);
  next.period_ns = 5;
  next.delay_s = -1;
  check(set(fd, 0, &next, 0) == (U)-22, 15);
  next.delay_s = 0;
  check(set(fd, 0, &next, &old) == 0 && !old.period_ns, 16);
  check(get(fd, &old) == 0 && old.period_ns == 5 && !old.delay_ns, 17);
  U alias = linux_service(Dup, fd, 0, 0);
  check(alias == 4 && linux_service(Create, 0, 0, 0) == (U)-24, 18);
  if (args[1][0] == 't') {
    next.delay_ns = 7;
    check(set(fd, 0, &next, (struct Spec *)1) == (U)-14, 19);
    check(get(alias, &old) == 0 && old.delay_ns == 7, 20);
    U duration[2] = {0, 24};
    check(linux_service(Sleep, (U)duration, 0, 0) == 0, 21);
    check(get(fd, &old) == 0 && old.delay_ns == 3 && old.period_ns == 5, 22);
    check(read_count(alias, &value) == 8 && value == 4, 23);
    check(read_count(fd, &value) == (U)-11, 24);
    next.delay_s = 99;
    next.delay_ns = 999999998;
    check(set(alias, 1, &next, &old) == 0 && old.delay_ns == 3, 25);
    check(get(alias, &old) == 0 && old.delay_ns == 4, 26);
    check(read_count(fd, &value) == 8 && value == 6, 27);
    next.period_ns = 0;
    check(set(fd, 1, &next, 0) == 0, 28);
    check(read_count(fd, 0) == (U)-14 && read_count(alias, &value) == (U)-11,
          29);
  }
  check(linux_service(Close, fd, 0, 0) == 0, 30);
  fd = linux_service(Create, 7, 0, 0);
  check(fd == 3, 31);
  next.period_ns = next.delay_s = 0;
  next.delay_ns = 1000000;
  check(set(fd, 0, &next, 0) == 0, 32);
  check(read_count(fd, &value) == 8 && value == 1, 33);
  check(get(fd, &old) == 0 && !old.delay_s && !old.delay_ns, 34);
  check(linux_service(Close, alias, 0, 0) == 0, 35);
  linux_service(Exit, 0, 0, 0);
  __builtin_trap();
}
