//===- linux_system.c - LP64 sysinfo, getcpu and task masks --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum {
  Sysinfo = 99,
  GetCPU = 309,
  SetAffinity = 203,
  Affinity = 204,
  Yield = 24,
  Exit = 60
};
enum { GetLimit = 97, PrLimit = 302, MaxPriority = 146, MinPriority = 147 };
#else
enum {
  Sysinfo = 179,
  GetCPU = 168,
  SetAffinity = 122,
  Affinity = 123,
  Yield = 124,
  Exit = 93
};
enum { GetLimit = 163, PrLimit = 261, MaxPriority = 125, MinPriority = 126 };
#endif

// The LP64 Bionic aliases take the same two words as the raw calls.
static long kernel_query(U Route, U Nr, U A, U B, U C, U D) {
#ifdef __ANDROID__
  extern int *__errno(void);
  extern int getrlimit(int, void *);
  extern int getrlimit64(int, void *);
  extern int prlimit(int, int, const void *, void *);
  extern int prlimit64(int, int, const void *, void *);
  extern int sched_get_priority_min(int);
  extern int sched_get_priority_max(int);
  if (Route >= 2) {
    *__errno() = 74;
    int R;
    if (Nr == GetLimit)
      R = Route == 2 ? getrlimit(A, (void *)B) : getrlimit64(A, (void *)B);
    else if (Nr == PrLimit)
      R = Route == 2 ? prlimit(A, B, (void *)C, (void *)D)
                     : prlimit64(A, B, (void *)C, (void *)D);
    else
      R = Nr == MaxPriority ? sched_get_priority_max(A)
                            : sched_get_priority_min(A);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Nr, A, B, C, D, 0, 0);
}

static int limits(U Route) {
  U Buf[4] = {0xcafe, 0, 0, 0xbeef};
  const U Ptr = (U)(Buf + 1);
  if (kernel_query(Route, GetLimit, 0x1234567800000003UL, Ptr, 1, 1) ||
      Buf[1] != 524288 || Buf[2] != 524288)
    return 11;
  if (kernel_query(Route, GetLimit, 7, Ptr, 0, 0) || Buf[1] != 19 ||
      Buf[2] != 19)
    return 12;
  if (kernel_query(Route, PrLimit, 0, 3, 0, Ptr) || Buf[1] != 524288 ||
      Buf[2] != 524288 || kernel_query(Route, PrLimit, 0, 7, 0, 0))
    return 13;
  if (kernel_query(Route, GetLimit, 16, 0, 0, 0) != -22 ||
      kernel_query(Route, GetLimit, ~0UL, Ptr, 0, 0) != -22 ||
      kernel_query(Route, GetLimit, 3, 0, 0, 0) != -14 ||
      kernel_query(Route, GetLimit, 7, 1, 0, 0) != -14 ||
      kernel_query(Route, PrLimit, 3000, 16, 0, 1) != -3)
    return 14;
  return Buf[0] != 0xcafe || Buf[1] != 524288 || Buf[2] != 524288 ||
         Buf[3] != 0xbeef;
}

static int priorities(U Route, U Mode) {
  for (U I = 0; I <= 8; ++I) {
    if (I == 7 && Mode == 'p')
      continue;
    const int RT = I == 1 || I == 2;
    const int Invalid = I == 4 || I == 8 || (I == 7 && Mode == 'o');
    const U Policy = I | 0xa5a5a5a500000000UL;
    if (kernel_query(Route, MinPriority, Policy, 0, 0, 0) != (Invalid ? -22
                                                              : RT    ? 1
                                                                      : 0) ||
        kernel_query(Route, MaxPriority, Policy, 0, 0, 0) != (Invalid ? -22
                                                              : RT    ? 99
                                                                      : 0))
      return 21 + I;
  }
  return kernel_query(Route, MaxPriority, ~0UL, 0, 0, 0) != -22 ||
         kernel_query(Route, MinPriority, 0x40000001, 0, 0, 0) != -22;
}

// Independent LP64 words, including bytes after procs and mem_unit.
static const U Expected[] = {
    0x100000013UL, 0xffff, 0x100000080UL, ~0UL,  0x100123, 0x23456, 321,
    0x521,         0x1234, 0x122,         65530, 0x13579,  0x2345,  4096};
static int check_info(const volatile U *Data) {
  for (unsigned I = 0; I < 14; ++I)
    if (Data[I] != Expected[I])
      return 1;
  return Data[-1] != 0xcafe || Data[14] != 0x12345678;
}

static long set_mask(U Route, U Task, U Bytes, const void *Mask) {
#ifdef __ANDROID__
  if (Route == 2) {
    extern int *__errno(void);
    extern int sched_setaffinity(int, U, const void *);
    *__errno() = 74;
    int Status = sched_setaffinity(Task, Bytes, Mask);
    if (Status == -1)
      return -*__errno();
    return Status == 0 && *__errno() == 74 ? 0 : -4096;
  }
#endif
  return checkedCall(Route, SetAffinity, Task, Bytes, (U)Mask, 0, 0, 0);
}

static int check_mask(U Task, U Low, U High) {
  U Mask[3] = {~0UL, ~0UL, 17};
  return call6(Affinity, Task, sizeof(Mask), (U)Mask, 0, 0, 0) != 16 ||
         Mask[0] != Low || Mask[1] != High || Mask[2] != 17;
}

static int check_cpu(unsigned CPU, unsigned Node) {
  unsigned ID = ~0U, Where = ~0U;
#ifdef __ANDROID__
  extern int sched_getcpu(void);
  if ((unsigned)sched_getcpu() != CPU)
    return 1;
#endif
  return call6(GetCPU, (U)&ID, (U)&Where, 1, 0, 0, 0) || ID != CPU ||
         Where != Node;
}

static U change_affinity(U Route) {
  U Mask[2] = {0x184, 0x81};
  if (check_mask(0, 2, 0x40) || check_cpu(70, 5))
    return 1;
  // Copy one byte only. CPU 2 is outside the cpuset, CPU 7 is accepted.
  if (set_mask(Route, 0, 0x1234567800000001UL, Mask) ||
      check_mask(1000, 0x80, 0) || check_cpu(7, 2))
    return 2;
  Mask[0] = 0x104;
  if (set_mask(Route, 0x12345678000003e8UL, 9, Mask) ||
      check_mask(0, 0x100, 0x81) || check_cpu(8, 3))
    return 3;
  // A request extending beyond the kernel buffer cannot trigger a read
  // of its whole tail. A permitted current CPU stays put on expansion.
  Mask[0] = ~0UL;
  Mask[1] = ~0UL;
  if (set_mask(Route, 0, 0xffffffff, Mask) || check_mask(0, 0x182, 0xc1) ||
      check_cpu(8, 3))
    return 4;
  Mask[0] = 0;
  Mask[1] = 0x80;
  if (set_mask(Route, 1000, 16, Mask) || check_mask(0, 0, 0x80) ||
      check_cpu(71, 6))
    return 5;
  // A user copy precedes task lookup. A zero length bypasses the copy.
  Mask[0] = 4;
  Mask[1] = ~0xffUL;
  if (set_mask(Route, 0, 0, (void *)1) != -22 ||
      set_mask(Route, 0, 16, Mask) != -22 ||
      set_mask(Route, 0, 1, (void *)1) != -14 ||
      set_mask(Route, 3000, 1, (void *)1) != -14 ||
      set_mask(Route, ~0UL, 1, (void *)1) != -14 ||
      set_mask(Route, 3000, 0, (void *)1) != -3 ||
      set_mask(Route, ~0UL, 1, Mask) != -3 || check_mask(0, 0, 0x80) ||
      check_cpu(71, 6))
    return 6;
  Mask[0] = 2;
  Mask[1] = 0x40;
  return set_mask(Route, 0, 16, Mask) || check_mask(0, 2, 0x40) ||
                 check_cpu(1, 0)
             ? 7
             : 0;
}

U system_queries(U Bionic, U Mode) {
  U Buf[16];
  for (unsigned I = 0; I < 16; ++I)
    Buf[I] = ~0UL;
  Buf[0] = 0xcafe;
  Buf[15] = 0x12345678;
  U Ptr = (U)(Buf + 1);
#define query(N, A, B, C) checkedCall(Bionic, N, A, B, C, 0, 0, 0)
  if (Mode == 'a')
    return change_affinity(Bionic);
  if (Mode == 'b' || Mode == 'i')
    return set_mask(Bionic, Mode == 'i' ? 2000 : 0, 1, Buf);

  if (Mode == 'y')
    return query(Yield, ~0UL, 1, Ptr);
  if (Mode == 'l')
    return limits(Bionic);
  if (Mode == 'p' || Mode == 'o' || Mode == 'e')
    return priorities(Bionic, Mode);
  if (Mode == 'u')
    return kernel_query(Bionic, GetLimit, 0, Ptr, 0, 0);
  if (Mode == 'w')
    return kernel_query(Bionic, PrLimit, 0, 3, Ptr, 0);
  if (Mode == 's')
    return query(Sysinfo, Ptr, 0, 0);
  if (Mode == 'c')
    return query(GetCPU, Ptr, 0, 0);
  if (Mode == 'n')
    return query(GetCPU, 0, 0, 1);
  if (Mode == 'f')
    return query(Affinity, 2000, 32, Ptr);
  if (Mode == 'm')
    return query(Affinity, 0, 32, Ptr);
  if (query(Sysinfo, Ptr, 0, 0) || check_info(Buf + 1) ||
      query(Sysinfo, 1, 0, 0) != -14)
    return 1;
  if (query(GetCPU, Ptr, Ptr + 4, 1) || Buf[1] != 0x500000046UL ||
      query(GetCPU, 0, 0, ~0UL))
    return 2;
  if (query(GetCPU, Ptr, Ptr, 0) || Buf[1] != 0x500000005UL)
    return 3;
  if (query(GetCPU, Ptr, 1, 0) != -14 || Buf[1] != 0x500000046UL)
    return 4;
  if (query(GetCPU, 1, Ptr, 0) != -14 || Buf[1] != 0x500000005UL)
    return 5;
  Buf[3] = 0x777;
  if (query(Affinity, 0, 32, Ptr) != 16 || Buf[0] != 0xcafe ||
      Buf[1] != 0x8000000080000183UL || Buf[2] != 0x41 || Buf[3] != 0x777)
    return 6;
  if (query(Affinity, 0x12345678000003e8UL, 0x1234567800000010UL, Ptr) != 16 ||
      query(Affinity, 0, 16, 1) != -14 || query(Affinity, 3000, 8, 1) != -22 ||
      query(Affinity, 0, 17, Ptr) != -22 ||
      query(Affinity, 0, 0x20000000, Ptr) != -22 ||
      query(Affinity, 3000, 16, 1) != -3 ||
      query(Affinity, ~0UL, 32, Ptr) != -3)
    return 7;
  return 0;
#undef query
}

#ifdef __ANDROID__
extern int *__errno(void);
extern int sysinfo(void *);
extern int sched_getcpu(void);
extern int sched_getaffinity(int, U, void *);
extern int sched_yield(void);
extern int pthread_create(U *, const void *, void *(*)(void *), void *);
extern int pthread_join(U, void **);
extern long sysconf(int);
extern long get_phys_pages(void);
extern long get_avphys_pages(void);
extern int get_nprocs(void);
extern int get_nprocs_conf(void);

static void *affinity_child(void *Arg) {
  U Mask = 0x100;
  if (check_cpu(7, 2) || check_mask(1001, 0x80, 0) || check_mask(1000, 2, 0))
    return (void *)1;
  if (set_mask((U)Arg, 0, 2, &Mask) || check_cpu(8, 3) ||
      check_mask(0, 0x100, 0) || check_mask(1000, 2, 0))
    return (void *)2;
  Mask = 0x80;
  if (set_mask((U)Arg, 1000, 1, &Mask) || check_cpu(8, 3))
    return (void *)3;
  return (void *)42;
}

U affinity_workers(U Route) {
  U Thread, Mask = 0x80;
  void *Result;
  if (set_mask(Route, 0, 1, &Mask) || check_cpu(7, 2) ||
      pthread_create(&Thread, 0, affinity_child, (void *)Route))
    return 1;
  Mask = 2;
  if (set_mask(Route, 0, 1, &Mask) || check_cpu(1, 0) ||
      check_mask(1001, 0x80, 0))
    return 2;
  if (pthread_join(Thread, &Result) || (U)Result != 42)
    return 3;
  U Buf[3] = {0, ~0UL, ~0UL};
  if (check_cpu(7, 2) || check_mask(0, 0x80, 0) ||
      set_mask(Route, 1001, 1, &Mask) != -3 ||
      sched_getaffinity(1001, sizeof(Buf), Buf) != -1 || *__errno() != 3)
    return 4;
  if (sched_getaffinity(0, sizeof(Buf), Buf) || Buf[0] != 0x80 || Buf[1] ||
      Buf[2])
    return 5;
  return 0;
}

// Run with a quantum larger than the whole test. A service that returns
// zero but leaves the caller running cannot complete this handshake.
static volatile unsigned Stage;

static int yield_once(U Route) {
  if (Route == 2)
    return sched_yield();
  return checkedCall(Route, Yield, 0, 0, 0, 0, 0, 0);
}

static void *yield_worker(void *Route) {
  if (Stage != 1)
    return (void *)1;
  Stage = 2;
  *__errno() = 74;
  if (yield_once((U)Route) || Stage != 3 || *__errno() != 74)
    return (void *)2;
  return (void *)42;
}

U yield_workers(U Route) {
  U Thread;
  void *Result;
  Stage = 0;
  if (pthread_create(&Thread, 0, yield_worker, (void *)Route) || Stage)
    return 1;
  Stage = 1;
  *__errno() = 74;
  if (yield_once(Route) || Stage != 2 || *__errno() != 74)
    return 2;
  Stage = 3;
  if (pthread_join(Thread, &Result) || (U)Result != 42)
    return 3;
  // With no other runnable thread, the caller must resume immediately.
  return yield_once(Route);
}

U bionic_system(U Page) {
  U Buf[16];
  for (unsigned I = 0; I < 16; ++I)
    Buf[I] = ~0UL;
  Buf[0] = 0xcafe;
  Buf[15] = 0x12345678;
  *__errno() = 74;
  if (sysinfo(Buf + 1) || check_info(Buf + 1) || sched_getcpu() != 70)
    return 1;
  Buf[3] = Buf[4] = Buf[5] = ~0UL;
  if (sched_getaffinity(0, 32, Buf + 1) || Buf[1] != 0x8000000080000183UL ||
      Buf[2] != 0x41 || Buf[3] || Buf[4] || Buf[5] != ~0UL)
    return 2;
  if (sysconf(0x60) != 72 || sysconf(0x61) != 19 || get_nprocs_conf() != 72 ||
      get_nprocs() != 19)
    return 3;
  if ((U)get_phys_pages() != (0x100123UL * 4096) / Page ||
      (U)get_avphys_pages() != ((0x23456UL + 0x521) * 4096) / Page ||
      sysconf(0x62) != get_phys_pages() || sysconf(0x63) != get_avphys_pages())
    return 4;
  if (sysconf(6) != 123 || *__errno() != 74)
    return 5;
  if (sched_getaffinity(0, 8, Buf + 1) != -1 || *__errno() != 22 ||
      sysinfo((void *)1) != -1 || *__errno() != 14)
    return 6;
  return 0;
}

U bionic_system_query(U Name) { return sysconf((int)Name); }
#else
void process_main(U *Stack) {
  U Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  call6(Exit, system_queries(0, Mode), 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
