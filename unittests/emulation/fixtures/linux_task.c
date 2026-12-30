//===- linux_task.c - LP64 task accounting and scheduling queries -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum {
  Read = 0,
  Close = 3,
  OpenAt = 257,
  Parent = 110,
  ResUID = 118,
  ResGID = 120,
  Groups = 115,
  PGID = 121,
  SID = 124,
  Prctl = 157,
  SetRobust = 273,
  GetRobust = 274,
  Usage = 98,
  Times = 100,
  GetParam = 143,
  Scheduler = 145,
  RRInterval = 148,
  GetAttr = 315,
  SetPriority = 141,
  Exit = 60
};
#else
enum {
  Read = 63,
  Close = 57,
  OpenAt = 56,
  Parent = 173,
  ResUID = 148,
  ResGID = 150,
  Groups = 158,
  PGID = 155,
  SID = 156,
  Prctl = 167,
  SetRobust = 99,
  GetRobust = 100,
  Usage = 165,
  Times = 153,
  GetParam = 121,
  Scheduler = 120,
  RRInterval = 127,
  GetAttr = 275,
  SetPriority = 140,
  Exit = 93
};
#endif

// Android API 28 provides five named wrappers. The other calls use
// syscall() or the raw trap. Verify that success preserves bionic errno.
static long query(U Route, U N, U A, U B, U C, U D) {
#ifdef __ANDROID__
  extern int *__errno(void);
  extern int getrusage(int, void *);
  extern long times(void *);
  extern int sched_getparam(int, void *);
  extern int sched_getscheduler(int);
  extern int sched_rr_get_interval(int, void *);
  if (Route == 2 && N != GetAttr && N != SetPriority) {
    *__errno() = 73;
    long R;
    if (N == Usage)
      R = getrusage(A, (void *)B);
    else if (N == Times)
      R = times((void *)A);
    else if (N == GetParam)
      R = sched_getparam(A, (void *)B);
    else if (N == RRInterval)
      R = sched_rr_get_interval(A, (void *)B);
    else
      R = sched_getscheduler(A);
    if (R == -1)
      return -*__errno();
    return *__errno() == 73 ? R : -4096;
  }
#endif
  return checkedCall(Route, N, A, B, C, D, 0, 0);
}

static int accounting(U Route) {
  // struct rusage consists of two timevals and fourteen long counters.
  static const U Expected[18] = {2, 19999, 3, 0, 8192, 0, 0, 0, 0x100000011UL,
                                 3, 0,     4, 5, 0,    0, 0, 6, 7};
  volatile U Buffer[20];
  for (U I = 0; I < 20; ++I)
    Buffer[I] = ~0UL;
  volatile U *B = Buffer + 1;
  if (query(Route, Usage, 0x123400000000UL, (U)B, 0, 0))
    return 1;
  for (U I = 0; I < 18; ++I)
    if (B[I] != Expected[I])
      return 2 + I;
  if (query(Route, Usage, 1, (U)B, 0, 0) || B[0] != 1 || B[1] != 234567 ||
      B[2] || B[3] || B[4] != 8192 || B[17] != 1)
    return 21;
  if (query(Route, Usage, 0x12ffffffffUL, (U)B, 0, 0) || B[0] || B[1] != 9999 ||
      B[2] || B[3] != 10000 || B[4] != 64)
    return 22;
  if (query(Route, Usage, -2, 1, 0, 0) != -22 ||
      query(Route, Usage, 2, 0, 0, 0) != -22 ||
      query(Route, Usage, 0, 0, 0, 0) != -14 ||
      query(Route, Usage, 1, 1, 0, 0) != -14)
    return 23;
  if (query(Route, Times, 0, 0, 0, 0) != 0x100000003L ||
      query(Route, Times, (U)B, 0, 0, 0) != 0x100000003L ||
      query(Route, Times, 1, 0, 0, 0) != -14)
    return 24;
  if (B[0] != 201 || B[1] != 300 || B[2] || B[3] != 1 || B[4] != 64 ||
      Buffer[0] != ~0UL || Buffer[19] != ~0UL)
    return 25;
  return 0;
}

static int scheduling(U Route) {
  volatile U Buffer[9];
  volatile U *B = Buffer + 1;
  Buffer[0] = Buffer[8] = B[0] = ~0UL;
  if (query(Route, Scheduler, 0, 0, 0, 0) ||
      query(Route, Scheduler, 0x1122000007d0UL, 0, 0, 0) != 0x40000002 ||
      query(Route, Scheduler, 2001, 0, 0, 0) != 0x40000006)
    return 31;
  if (query(Route, GetParam, 2000, (U)B, 0, 0) ||
      B[0] != 0xffffffff00000057UL ||
      query(Route, GetParam, 1000, (U)B, 0, 0) || B[0] != 0xffffffff00000000UL)
    return 32;
  if (query(Route, Scheduler, -1, 0, 0, 0) != -22 ||
      query(Route, Scheduler, 3000, 0, 0, 0) != -3 ||
      query(Route, GetParam, 3000, 0, 0, 0) != -22 ||
      query(Route, GetParam, 3000, 1, 0, 0) != -3 ||
      query(Route, GetParam, 1000, 1, 0, 0) != -14 ||
      query(Route, GetAttr, 3000, (U)B, 47, 0) != -22 ||
      query(Route, GetAttr, 0, (U)B, 56, 1) != -22 ||
      query(Route, GetAttr, 0, 0, 56, 0) != -22 ||
      query(Route, GetAttr, 0, 1, 56, 0) != -14 ||
      query(Route, GetAttr, 0, (U)B, 65537, 0) != -22)
    return 33;
  // Include every short, possibly non-word-aligned prefix, and a larger
  // caller structure. The kernel must leave the unknown tail untouched.
  for (U Size = 48; Size <= 60; ++Size) {
    B[6] = ~0UL;
    if (query(Route, GetAttr, 0, (U)B, 0x100000000UL | Size, 0x100000000UL))
      return 34;
    U Count = Size < 56 ? Size : 56;
    U Tail = Count == 56 ? 0 : ~0UL << ((Count - 48) * 8);
    if (B[0] != Count || B[1] || B[2] != 0xfffffffdUL || B[3] != 4000000 ||
        B[4] || B[5] || B[6] != (0x30000000080UL | Tail) || Buffer[0] != ~0UL ||
        Buffer[8] != ~0UL)
      return 35;
  }
  if (query(Route, GetAttr, 2000, (U)B, 56, 0) || B[0] != 0x200000038UL ||
      B[1] != 1 || B[2] != 0x5700000000UL || B[3] || B[4] || B[5] ||
      B[6] != 0x40000000080UL)
    return 36;
  if (query(Route, GetAttr, 2001, (U)B, 56, 0) || B[0] != 0x600000038UL ||
      B[1] != 7 || B[2] || B[3] != 1000 || B[4] != 3000 || B[5] != 4000 ||
      B[6] != 0x40000000000UL)
    return 37;
  if (query(Route, SetPriority, 0, 0, 4, 0) ||
      query(Route, GetAttr, 1000, (U)B, 56, 0) || B[2] != 4)
    return 38;
  return 0;
}

U task_queries(U Route, U Mode) {
  volatile U B[18];
  if (Mode == 'r')
    return accounting(Route);
  if (Mode == 'i') {
    B[0] = B[1] = B[2] = ~0UL;
    return query(Route, RRInterval, 0, (U)B, 0, 0) || B[0] || B[1] ||
           query(Route, RRInterval, 0x1122000007d0UL, (U)B, 0, 0) ||
           B[0] != 1 || B[1] != 234567890 || B[2] != ~0UL ||
           query(Route, RRInterval, -1, 0, 0, 0) != -22 ||
           query(Route, RRInterval, 3000, 0, 0, 0) != -3 ||
           query(Route, RRInterval, 0, 0, 0, 0) != -14;
  }
  if (Mode == 'z')
    return query(Route, RRInterval, 0, (U)B, 0, 0);
  if (Mode == 's')
    return scheduling(Route);
  if (Mode == 't')
    return query(Route, Times, 0, 0, 0, 0) != 0x100000003L;
  if (Mode == 'c')
    return query(Route, Times, (U)B, 0, 0, 0);
  if (Mode == 'j')
    return query(Route, Usage, 1, (U)B, 0, 0);
  if (Mode == 'a')
    return query(Route, Scheduler, 0, 0, 0, 0);
  if (Mode == 'g')
    return query(Route, GetAttr, 0, (U)B, 56, 0);
  if (Mode == 'b')
    return query(Route, GetAttr, 0, (U)B, 4097, 0) != -22;
  if (Mode == 'n')
    return query(Route, GetParam, 0, 0, 0, 0) != -22 ||
           query(Route, Scheduler, -1, 0, 0, 0) != -22 ||
           query(Route, GetAttr, 0, (U)B, 47, 0) != -22 ||
           query(Route, Usage, -2, (U)B, 0, 0) != -22;
  return 99;
}

#ifdef __ANDROID__
extern int pthread_create(U *, const void *, void *(*)(void *), void *);
extern int pthread_join(U, void **);

static void *observe_child(void *Argument) {
  U Route = (U)Argument;
  volatile U B[18];
  if (query(Route, Scheduler, 0, 0, 0, 0) != 1 ||
      query(Route, Scheduler, 1000, 0, 0, 0) ||
      query(Route, GetParam, 0, (U)B, 0, 0) || (unsigned)B[0] != 17)
    return (void *)1;
  if (query(Route, Usage, 1, (U)B, 0, 0) || B[0] || B[1] != 111222 ||
      query(Route, Usage, 0, (U)B, 0, 0) || B[0] != 2 || B[1] != 19999)
    return (void *)2;
  return (void *)42;
}

static void *observe_nice(void *Argument) {
  U Route = (U)Argument;
  volatile U B[7];
  // A normal thread starts with its creator's current nice value. An update
  // to the child must not be visible in the creator's sched_attr.
  if (query(Route, GetAttr, 0, (U)B, 56, 0) || B[2] != 4 ||
      query(Route, SetPriority, 0, 0, 7, 0) ||
      query(Route, GetAttr, 1002, (U)B, 56, 0) || B[2] != 7 ||
      query(Route, GetAttr, 1000, (U)B, 56, 0) || B[2] != 4)
    return (void *)1;
  return (void *)43;
}

U task_threads(U Route) {
  U Thread;
  void *Result;
  // An observation for 1001 cannot publish that thread early.
  if (query(Route, Scheduler, 1001, 0, 0, 0) != -3)
    return 41;
  if (pthread_create(&Thread, 0, observe_child, (void *)Route) ||
      pthread_join(Thread, &Result) || (U)Result != 42)
    return 42;
  if (query(Route, Scheduler, 1001, 0, 0, 0) != -3 ||
      query(Route, Scheduler, 0, 0, 0, 0))
    return 43;
  if (query(Route, SetPriority, 0, 0, 4, 0) ||
      pthread_create(&Thread, 0, observe_nice, (void *)Route) ||
      pthread_join(Thread, &Result) || (U)Result != 43)
    return 44;
  volatile U B[7];
  if (query(Route, GetAttr, 1002, (U)B, 56, 0) != -3 ||
      query(Route, GetAttr, 0, (U)B, 56, 0) || B[2] != 4)
    return 45;
  return 0;
}
#endif

// Check the same task through syscall registers, libc errno and procfs.
static long identity(U Route, U N, U A, U B, U C) {
#ifdef __ANDROID__
  if (Route == 2 && (N == Parent || N == Prctl || N == ResUID || N == ResGID ||
                     N == Groups || N == PGID || N == SID)) {
    extern int getgroups(int, unsigned *);
    extern int getpgid(int);
    extern int getsid(int);
    extern int getresuid(unsigned *, unsigned *, unsigned *);
    extern int getresgid(unsigned *, unsigned *, unsigned *);
    extern int getppid(void);
    extern int prctl(int, ...);
    extern int *__errno(void);
    *__errno() = 73;
    long R;
    if (N == Groups)
      R = getgroups((int)A, (unsigned *)B);
    else if (N == PGID)
      R = getpgid((int)A);
    else if (N == SID)
      R = getsid((int)A);
    else if (N == ResUID)
      R = getresuid((unsigned *)A, (unsigned *)B, (unsigned *)C);
    else if (N == ResGID)
      R = getresgid((unsigned *)A, (unsigned *)B, (unsigned *)C);
    else
      R = N == Parent ? getppid() : prctl(A, B, C, 0UL, 0UL);
    if (R == -1)
      return -*__errno();
    return *__errno() == 73 ? R : -4096;
  }
#endif
  return checkedCall(Route, N, A, B, C, 0, 0, 0);
}

U task_ids(U Route) {
  volatile unsigned Out[7];
  for (unsigned Group = 0; Group != 2; ++Group) {
    U N = Group ? ResGID : ResUID;
    for (unsigned Fault = 0; Fault != 4; ++Fault) {
      for (unsigned I = 0; I != 7; ++I)
        Out[I] = 0xa5a5a5a5;
      long R =
          identity(Route, N, Fault == 0 ? 0 : (U)&Out[1],
                   Fault == 1 ? 0 : (U)&Out[3], Fault == 2 ? 0 : (U)&Out[5]);
      if (R != (Fault == 3 ? 0 : -14))
        return 1 + Fault + Group * 10;
      for (unsigned I = 0; I != 7; ++I) {
        unsigned Written = (I & 1) && I / 2 < Fault;
        if (Out[I] != (Written ? 1000 : 0xa5a5a5a5))
          return 5 + Fault + Group * 10;
      }
    }
    Out[3] = 0;
    if (identity(Route, N, (U)&Out[3], (U)&Out[3], (U)&Out[3]) ||
        Out[3] != 1000 || Out[4] != 0xa5a5a5a5)
      return 9 + Group * 10;
  }
  return 0;
}

U task_groups(U Route) {
  volatile unsigned G[5];
  for (unsigned I = 0; I != 5; ++I)
    G[I] = 0xa5a5a5a5;
  if (identity(Route, Groups, 0, 1, 0) != 3 ||
      identity(Route, Groups, -1, 1, 0) != -22 ||
      identity(Route, Groups, 2, (U)&G[1], 0) != -22 ||
      identity(Route, Groups, 3, 0, 0) != -14 || G[1] != 0xa5a5a5a5)
    return 31;
  if (identity(Route, Groups, 0xabcd00000004UL, (U)&G[1], 0) != 3 ||
      G[0] != 0xa5a5a5a5 || G[1] != 7 || G[2] != 70001 || G[3] != 70001 ||
      G[4] != 0xa5a5a5a5)
    return 32;
  if (identity(Route, PGID, 0, 0, 0) != 42 ||
      identity(Route, PGID, 0xabcd000003e8UL, 0, 0) != 42 ||
      identity(Route, SID, 0, 0, 0) != 23 ||
      identity(Route, SID, 1000, 0, 0) != 23 ||
      identity(Route, SID, -1, 0, 0) != -3 ||
      identity(Route, PGID, 3000, 0, 0) != -3)
    return 33;
#ifdef __ANDROID__
  if (Route == 2) {
    extern int getpgrp(void);
    extern int *__errno(void);
    *__errno() = 71;
    return getpgrp() != 42 || *__errno() != 71;
  }
#endif
#if defined(__x86_64__)
  if (checkedCall(Route, 111, -1, 0, 0, 0, 0, 0) != 42)
    return 34;
#endif
  return 0;
}

static int same_name(U Route, const char *Text) {
  volatile unsigned char Out[17];
  for (U I = 0; I != 17; ++I)
    Out[I] = 0xa5;
  if (identity(Route, Prctl, 0x123400000010UL, (U)Out, 0) || Out[16] != 0xa5)
    return 0;
  for (U I = 0; I != 16; ++I) {
    if (Out[I] != *Text)
      return 0;
    if (*Text)
      ++Text;
  }
  return 1;
}

static int comm(U Route, const char *Path, const char *Text) {
  volatile char Out[24];
  long FD = identity(Route, OpenAt, -100, (U)Path, 0);
  if (FD < 0)
    return 0;
  long N = identity(Route, Read, FD, (U)Out, sizeof(Out));
  if (identity(Route, Close, FD, 0, 0) || N <= 0 || N > 16)
    return 0;
  for (long I = 0; I < N; ++I)
    if (!Text[I] || Out[I] != Text[I])
      return 0;
  return !Text[N];
}

#ifdef __ANDROID__
static U LeaderHead;
static void *identity_child(void *Argument) {
  U Route = (U)Argument;
  volatile U Head = ~0UL, Size = 0;
  if (identity(Route, Parent, 0, 0, 0) != 12 ||
      !same_name(Route, "main-thread") ||
      identity(Route, GetRobust, 0, (U)&Head, (U)&Size) || Head || Size != 24)
    return (void *)1;
  if (identity(Route, GetRobust, 1000, (U)&Head, (U)&Size) ||
      Head != LeaderHead || Size != 24)
    return (void *)2;
  if (identity(Route, Prctl, 15, (U) "worker", 0) ||
      !same_name(Route, "worker") ||
      !comm(Route, "/proc/thread-self/comm", "worker\n") ||
      !comm(Route, "/proc/self/comm", "main-thread\n"))
    return (void *)3;
  return 0;
}
#endif

U task_identity(U Route) {
  volatile U List[3], Head = ~0UL, Size = 0;
  List[0] = (U)List;
  List[1] = List[2] = 0;
  if (identity(Route, Parent, 0, 0, 0) != 12 || !same_name(Route, "fixture") ||
      !comm(Route, "/proc/self/comm", "fixture\n"))
    return 51;
  if (identity(Route, Prctl, 15, (U) "123456789abcdefg", 0) ||
      identity(Route, Prctl, 15, 1, 0) != -14 ||
      !same_name(Route, "123456789abcdef") ||
      identity(Route, Prctl, 16, 1, 0) != -14)
    return 52;
  if (identity(Route, Prctl, 15, (U) "main-thread", 0) ||
      identity(Route, GetRobust, 0, (U)&Head, (U)&Size) || Head || Size != 24)
    return 53;
  Size = 0;
  if (identity(Route, SetRobust, (U)List, 24, 0) ||
      identity(Route, SetRobust, 0, 23, 0) != -22 ||
      identity(Route, GetRobust, 0, 1, (U)&Size) != -14 || Size != 24 ||
      identity(Route, GetRobust, 0, (U)&Head, 1) != -14 || Head)
    return 54;
  if (identity(Route, GetRobust, 0x1122000003e8UL, (U)&Head, (U)&Size) ||
      Head != (U)List || Size != 24 ||
      identity(Route, GetRobust, -1, 1, 1) != -3)
    return 55;
#ifdef __ANDROID__
  U Thread;
  void *Result = 0;
  LeaderHead = (U)List;
  if (pthread_create(&Thread, 0, identity_child, (void *)Route) ||
      pthread_join(Thread, &Result) || Result)
    return 56 + (U)Result;
  if (identity(Route, GetRobust, 1001, (U)&Head, (U)&Size) != -3)
    return 60;
#endif
  if (!same_name(Route, "main-thread") ||
      !comm(Route, "/proc/self/task/1000/comm", "main-thread\n") ||
      identity(Route, SetRobust, 0, 24, 0) ||
      identity(Route, GetRobust, 0, (U)&Head, (U)&Size) || Head || Size != 24)
    return 61;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  U Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  U Result = Mode == 'm'   ? task_identity(0)
             : Mode == 'u' ? task_ids(0)
             : Mode == 'p' ? task_groups(0)
                           : task_queries(0, Mode);
  call6(Exit, Result, 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
