//===- linux_syscall.h - Raw LP64 syscall test callers ---------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TEST_LINUX_SYSCALL_H
#define NEVERD_TEST_LINUX_SYSCALL_H
typedef unsigned long U;
static long call6(U number, U a, U b, U c, U d, U e, U f) {
#if defined(__x86_64__)
  register U arg3 __asm__("r10") = d;
  register U arg4 __asm__("r8") = e;
  register U arg5 __asm__("r9") = f;
  long result;
  __asm__ volatile("syscall"
                   : "=a"(result)
                   : "a"(number), "D"(a), "S"(b), "d"(c), "r"(arg3), "r"(arg4),
                     "r"(arg5)
                   : "rcx", "r11", "memory", "cc");
  return result;
#else
  register U x0 __asm__("x0") = a;
  register U x1 __asm__("x1") = b;
  register U x2 __asm__("x2") = c;
  register U x3 __asm__("x3") = d;
  register U x4 __asm__("x4") = e;
  register U x5 __asm__("x5") = f;
  register U x8 __asm__("x8") = number;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                   : "memory", "cc");
  return (long)x0;
#endif
}

// The same probe checks the raw result and the Bionic errno conversion.
static inline long checkedCall(U Bionic, U Nr, U A, U B, U C, U D, U E, U F) {
#ifdef __ANDROID__
  extern long syscall(long, ...);
  extern int *__errno(void);
  if (Bionic) {
    *__errno() = 74;
    long Result = syscall(Nr, A, B, C, D, E, F);
    if (Result == -1)
      return -*__errno();
    if (*__errno() != 74)
      return -4096;
    return Result;
  }
#endif
  return call6(Nr, A, B, C, D, E, F);
}
#endif
