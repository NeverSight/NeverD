/* Independently authored LP64 Bionic callers, no libc or Android headers. */
typedef unsigned long U;
extern int *__errno(void);
extern long syscall(long, ...);
extern int pthread_once(int *, void (*)(void));
extern int snprintf(char *, U, const char *, ...);
extern int vsnprintf(char *, U, const char *, __builtin_va_list);

static int once;
static U counter;
static U *volatile alias = &counter;
static void initialize(void) { ++*alias; }

static U raw_pid(void) {
#if defined(__x86_64__)
  U pid;
  __asm__ volatile("syscall" : "=a"(pid) : "a"(39UL) : "rcx", "r11", "memory");
  return pid;
#else
  register U nr __asm__("x8") = 172;
  register U pid __asm__("x0");
  __asm__ volatile("svc #0" : "=r"(pid) : "r"(nr) : "memory");
  return pid;
#endif
}

static int format(char *out, const char *fmt, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, fmt);
  int n = vsnprintf(out, 96, fmt, ap);
  __builtin_va_end(ap);
  return n;
}

U abi_fixed(U *out) {
  // Both the GP and FP banks overflow. The final arguments share the stack.
  const char *fmt = "%.1f/%+.2f/%#.0f/%08.2f/%.*lf/%.1f/%.1f/%.1f/"
                    "%u%u%u%u%u%u%u/%.1f/%u/%.1f";
#define VALUES                                                                 \
  1.25, -0.0, 2.5, -1.5, 0, 3.5, 5.5, 6.25, 7.25, 1U, 2U, 3U, 4U, 5U, 6U, 7U,  \
      8.25, 42U, 9.75
  out[0] = snprintf((char *)(out + 8), 96, fmt, VALUES);
  out[1] = format((char *)(out + 20), fmt, VALUES);
#undef VALUES
  out[2] = format((char *)(out + 32), "%+08F/%F/%f/%f", __builtin_inf(),
                  __builtin_nan(""), -__builtin_inf(), 0.125);
  out[3] = snprintf((char *)(out + 44), 5, "%.1000000f", 1.5);
  return 0;
}

U abi_probe(U *out, U a, U b, U c, U d, U e, U f, U g, U h) {
  out[0] = a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
  U tls;
#if defined(__x86_64__)
  __asm__ volatile("movq %%fs:0, %0" : "=r"(tls));
  const long nr = 9;
#else
  __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tls));
  const long nr = 222;
#endif
  if (tls + 16 != (U)__errno() || !*(U *)(tls + 40))
    return 1;
  out[1] = raw_pid();
  if (syscall(nr, 0UL, 4096UL, 1UL, 2UL, ~0UL, 0x123UL) != -1 ||
      *__errno() != 22)
    return 2;
  if (pthread_once(&once, initialize) || pthread_once(&once, initialize))
    return 3;
  out[2] = counter;

  const char *fmt = "%u/%u/%u/%u/%u/%u/%u/%u/%.1f";
  int n = snprintf((char *)(out + 8), 96, fmt, 1, 2, 3, 4, 5, 6, 7, 8, 9.5);
  if (n <= 0 ||
      format((char *)(out + 20), fmt, 1, 2, 3, 4, 5, 6, 7, 8, 9.5) != n)
    return 4;
  return 0;
}
