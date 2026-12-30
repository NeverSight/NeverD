//===- linux_futex.h - Raw LP64 futex test callers ------------*- C -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TEST_LINUX_FUTEX_H
#define NEVERD_TEST_LINUX_FUTEX_H
#include "linux_syscall.h"
#if defined(__x86_64__)
enum { NR_FUTEX = 202, NR_EXIT = 60 };
#else
enum { NR_FUTEX = 98, NR_EXIT = 93 };
#endif
enum {
  WAIT = 128,
  WAKE = 129,
  REQUEUE = 131,
  CMP_REQUEUE = 132,
  WAKE_OP = 133,
  WAIT_BITS = 137,
  WAKE_BITS = 138,
  WALL = 256,
  PRIVATE32 = 130,
  WAITV = 449,
  WAKE2 = 454,
  WAIT2 = 455,
  REQUEUE2 = 456
};
struct waitv {
  U value, address;
  unsigned flags, reserved;
};
#endif
