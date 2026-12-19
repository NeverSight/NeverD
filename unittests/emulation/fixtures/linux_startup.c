//===- linux_startup.c - Original C library startup calls ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The kernel calls a C library makes before main, the standard input pipe
/// and the processor identity, issued as raw system calls.
///
//===----------------------------------------------------------------------===//
typedef unsigned long U64;
typedef unsigned int U32;
#if defined(__aarch64__)
static const U64 UserLimit = 0x0001000000000000UL;
enum {
  Read = 63,
  Write = 64,
  Fstat = 80,
  Ioctl = 29,
  Seek = 62,
  SetTidAddress = 96,
  SetRobustList = 99,
  ResourceLimit = 261,
  GetRandom = 278,
  Rseq = 293,
  Mmap = 222,
  Munmap = 215,
  Protect = 226,
  OpenAt = 56,
  PRead = 67,
  Ptrace = 117,
  Kill = 129,
  GetPid = 172,
  Futex = 98,
  Uname = 160,
  FaccessAt = 48,
  Getcwd = 17,
  NewFstatAt = 79,
  ReadlinkAt = 78,
  ClockGetTime = 113,
  ClockNanosleep = 115,
  GetIntervalTimer = 102,
  SetIntervalTimer = 103,
  Exit = 93,
  ModeOffset = 16,
  StatusSize = 128
};
#else
static const U64 UserLimit = 0x0000800000000000UL;
enum {
  Read = 0,
  Write = 1,
  Fstat = 5,
  Ioctl = 16,
  Seek = 8,
  SetTidAddress = 218,
  SetRobustList = 273,
  ResourceLimit = 302,
  GetRandom = 318,
  Rseq = 334,
  Mmap = 9,
  Munmap = 11,
  Protect = 10,
  OpenAt = 257,
  PRead = 17,
  Ptrace = 101,
  Kill = 62,
  GetPid = 39,
  Futex = 202,
  Uname = 63,
  FaccessAt = 269,
  Getcwd = 79,
  NewFstatAt = 262,
  ReadlinkAt = 267,
  ClockGetTime = 228,
  ClockNanosleep = 230,
  GetIntervalTimer = 36,
  SetIntervalTimer = 38,
  Alarm = 37,
  Exit = 60,
  ModeOffset = 24,
  StatusSize = 144
};
#endif
enum {
  NoEntry = 2,
  NoDevice = 19,
  AccessDenied = 13,
  NoMemory = 12,
  ValueOverflow = 75,
  PermissionDenied = 1,
  BadDescriptor = 9,
  BadAddress = 14,
  InvalidArgument = 22,
  NoSuchProcess = 3,
  NotImplemented = 38,
  NotTerminal = 25,
  IllegalSeek = 29,
  StackLimit = 3,
  FileLimit = 7,
  HardwareCapabilities = 16,
  TraceMe = 0,
  Attach = 16,
  UserSignal = 10,
  KillSignal = 9,
  FutexWait = 0,
  FutexWake = 1,
  FutexWaitBitset = 9,
  FutexWakeBitset = 10,
  FutexPrivate = 128,
  FutexClockRealtime = 256,
  TryAgain = 11,
  // st_ino and st_size in both architectures' struct stat, and the size of
  // /fixture/map in mode R.
  InodeOffset = 8,
  SizeOffset = 48,
  RelativeMapBytes = 4096,
  OperationNotSupported = 95,
  TimerAbsoluteTime = 1,
  // The monotonic time the test declares, in seconds.
  BootSeconds = 100
};

static U64 raw(U64 Number, U64 A, U64 B, U64 C, U64 D) {
#if defined(__aarch64__)
  register U64 N __asm__("x8") = Number;
  register U64 X0 __asm__("x0") = A;
  register U64 X1 __asm__("x1") = B;
  register U64 X2 __asm__("x2") = C;
  register U64 X3 __asm__("x3") = D;
  __asm__ volatile("svc #0"
                   : "+r"(X0)
                   : "r"(N), "r"(X1), "r"(X2), "r"(X3)
                   : "memory", "cc");
  return X0;
#else
  register U64 R10 __asm__("r10") = D;
  U64 Result;
  __asm__ volatile("syscall"
                   : "=a"(Result)
                   : "a"(Number), "D"(A), "S"(B), "d"(C), "r"(R10)
                   : "memory", "cc", "rcx", "r11");
  return Result;
#endif
}

static U64 raw6(U64 Number, U64 A, U64 B, U64 C, U64 D, U64 E, U64 F) {
#if defined(__aarch64__)
  register U64 N __asm__("x8") = Number;
  register U64 X0 __asm__("x0") = A;
  register U64 X1 __asm__("x1") = B;
  register U64 X2 __asm__("x2") = C;
  register U64 X3 __asm__("x3") = D;
  register U64 X4 __asm__("x4") = E;
  register U64 X5 __asm__("x5") = F;
  __asm__ volatile("svc #0"
                   : "+r"(X0)
                   : "r"(N), "r"(X1), "r"(X2), "r"(X3), "r"(X4), "r"(X5)
                   : "memory", "cc");
  return X0;
#else
  register U64 R10 __asm__("r10") = D;
  register U64 R8 __asm__("r8") = E;
  register U64 R9 __asm__("r9") = F;
  U64 Result;
  __asm__ volatile("syscall"
                   : "=a"(Result)
                   : "a"(Number), "D"(A), "S"(B), "d"(C), "r"(R10), "r"(R8),
                     "r"(R9)
                   : "memory", "cc", "rcx", "r11");
  return Result;
#endif
}

static void finish(U64 Status) {
  raw(Exit, Status, 0, 0, 0);
  __builtin_trap();
}
#define CHECK(A, B)                                                            \
  do {                                                                         \
    if ((U64)(A) != (U64)(B))                                                  \
      finish(__LINE__ % 200 + 1);                                              \
  } while (0)

static U32 TidWord;
static U64 RobustHead[3];
static U64 Limits[2];
static unsigned char Random[64];
static unsigned char Input[64];
static unsigned char Status[StatusSize];
static unsigned char Terminal[64];
static U32 FutexWord = 5;
static unsigned char Uts[6 * 65];
static char WorkingDirectory[64];
// struct itimerval: interval then value, each seconds and microseconds.
static U64 Timer[4], OldTimer[4];
static U64 Sleep[2], Now[2];
static U64 BadTimeout[2] = {0, 1000000000};

// The value of an auxiliary vector entry, past argv and envp.
static U64 auxiliary(U64 *Stack, U64 Tag) {
  U64 *P = Stack + 1 + Stack[0] + 1;
  while (*P)
    ++P;
  for (++P; P[0]; P += 2)
    if (P[0] == Tag)
      return P[1];
  return ~0UL;
}

static void startup(U64 *Stack) {
  CHECK(raw(SetTidAddress, (U64)&TidWord, 0, 0, 0), 1000);
  CHECK(raw(SetRobustList, (U64)RobustHead, 23, 0, 0), -InvalidArgument);
  RobustHead[0] = (U64)RobustHead;
  CHECK(raw(SetRobustList, (U64)RobustHead, 24, 0, 0), 0);
  CHECK(raw(Rseq, (U64)RobustHead, 32, 0, 0x53053053), -NotImplemented);

  CHECK(raw(ResourceLimit, 0, StackLimit, 0, (U64)Limits), 0);
  CHECK(Limits[0], 1024 * 1024);
  CHECK(Limits[1], 1024 * 1024);
  CHECK(raw(ResourceLimit, 1000, FileLimit, 0, (U64)Limits), 0);
  CHECK(Limits[0], 64);
  CHECK(Limits[1], 64);
  CHECK(raw(ResourceLimit, 0, StackLimit, 0, 0), 0);
  CHECK(raw(ResourceLimit, 0, 16, 0, (U64)Limits), -InvalidArgument);
  CHECK(raw(ResourceLimit, 4242, StackLimit, 0, (U64)Limits), -NoSuchProcess);
  CHECK(raw(ResourceLimit, 0, StackLimit, 0, UserLimit), -BadAddress);

  CHECK(raw(GetRandom, (U64)Random, 8, 8, 0), -InvalidArgument);
  CHECK(raw(GetRandom, (U64)Random, 8, 6, 0), -InvalidArgument);
  CHECK(raw(GetRandom, (U64)Random, 0, 0, 0), 0);
  CHECK(raw(GetRandom, UserLimit, 1, 0, 0), -BadAddress);
  CHECK(raw(GetRandom, (U64)Random, 40, 1, 0), 40);
  CHECK(raw(GetRandom, (U64)Random + 40, 24, 4, 0), 24);

  CHECK(raw(Read, 0, (U64)Input, 0, 0), 0);
  CHECK(raw(Read, 0, UserLimit, 1, 0), -BadAddress);
  CHECK(raw(Read, 0, (U64)Input, 3, 0), 3);
  CHECK(raw(Read, 0, (U64)Input + 3, sizeof(Input) - 3, 0), 5);
  CHECK(raw(Read, 0, (U64)Input + 8, 8, 0), 0);
  CHECK(raw(Seek, 0, 0, 1, 0), -IllegalSeek);
  CHECK(raw(Seek, 1, 0, 1, 0), -IllegalSeek);
  for (U64 FD = 0; FD < 3; ++FD) {
    CHECK(raw(Fstat, FD, (U64)Status, 0, 0), 0);
    CHECK(*(U32 *)(Status + ModeOffset), 010600);
  }
  CHECK(raw(Ioctl, 0, 0x5401, (U64)Terminal, 0), -NotTerminal);
  CHECK(raw(Ioctl, 1, 0x5413, (U64)Terminal, 0), -NotTerminal);
  CHECK(raw(Ioctl, 2, 0x540f, (U64)Terminal, 0), -NotTerminal);

  U64 Capabilities = auxiliary(Stack, HardwareCapabilities);
#if defined(__aarch64__)
  CHECK(Capabilities, 0);
  CHECK(raw(Write, 1, (U64)Random, sizeof(Random), 0), sizeof(Random));
  CHECK(raw(Write, 1, (U64)Input, 8, 0), 8);
#else
  U32 A = 0, B, C, D;
  __asm__ volatile("cpuid" : "+a"(A), "=b"(B), "=c"(C), "=d"(D));
  U32 Vendor[3] = {B, D, C};
  A = 1;
  __asm__ volatile("cpuid" : "+a"(A), "=b"(B), "=c"(C), "=d"(D));
  CHECK(Capabilities, D);
  CHECK(raw(Write, 1, (U64)Random, sizeof(Random), 0), sizeof(Random));
  CHECK(raw(Write, 1, (U64)Input, 8, 0), 8);
  CHECK(raw(Write, 1, (U64)Vendor, sizeof(Vendor), 0), sizeof(Vendor));
#endif
  finish(0);
}

// A private mapping of /fixture/map, one page and 100 bytes long: file
// bytes, zeros to the end of the last page, and a page past the end.
static const char MapPath[] = "/fixture/map";
static unsigned char Bytes[8];

static void mappings(char Mode) {
  const U64 Page = 4096, CurrentDirectory = (U64)-100;
  const U64 FD = raw(OpenAt, CurrentDirectory, (U64)MapPath, 0, 0);
  CHECK(FD, 3);
  // pread64 reads at its offset and leaves the cursor alone.
  CHECK(raw(PRead, FD, (U64)Bytes, 4, Page), 4);
  CHECK(Bytes[0], 0x5a);
  CHECK(raw(PRead, FD, (U64)Bytes, 4, ~0UL), -InvalidArgument);
  CHECK(raw(Seek, FD, 0, 1, 0), 0);
  CHECK(raw(PRead, 0, (U64)Bytes, 1, 0), -IllegalSeek);
  const U64 Base = raw6(Mmap, 0, 3 * Page, 1, 2, FD, 0);
  CHECK(Base % Page, 0);
  const unsigned char *P = (const unsigned char *)Base;
  CHECK(P[0], 0xa5);
  CHECK(P[Page], 0x5a);
  CHECK(P[Page + 99], 0x5a);
  CHECK(P[Page + 100], 0);
  CHECK(P[2 * Page - 1], 0);
  if (Mode == 'b')
    CHECK(P[2 * Page], 0); // Past the end of the file: Linux raises SIGBUS.
  // MAP_FIXED replaces the second page with the file's first page, privately.
  const U64 Fixed = raw6(Mmap, Base + Page, Page, 3, 0x12, FD, 0);
  CHECK(Fixed, Base + Page);
  CHECK(P[Page], 0xa5);
  ((unsigned char *)Fixed)[0] = 0x11;
  CHECK(raw(PRead, FD, (U64)Bytes, 1, 0), 1);
  CHECK(Bytes[0], 0xa5);
  // Protection changes keep the page past the end inaccessible.
  CHECK(raw(Protect, Base + 2 * Page, Page, 1, 0), 0);
  // Pipes have no mmap operation, and a write end is not readable first.
  CHECK(raw6(Mmap, 0, Page, 1, 2, 0, 0), -NoDevice);
  CHECK(raw6(Mmap, 0, Page, 1, 2, 1, 0), -AccessDenied);
  CHECK(raw6(Mmap, 0, Page, 1, 2, 99, 0), -BadDescriptor);
  CHECK(raw6(Mmap, 0, Page, 1, 2, FD, 1), -InvalidArgument);
  CHECK(raw6(Mmap, Page, Page, 1, 0x12, FD, 0), -PermissionDenied);
  // A fixed range past the user limit is refused before its alignment, and
  // a last page past the largest file offset after placement.
  CHECK(raw6(Mmap, 0x1000000000001UL, Page, 1, 0x12, FD, 0), -NoMemory);
  CHECK(raw6(Mmap, 0, 2 * Page, 1, 2, FD, 0x7ffffffffffff000UL),
        -ValueOverflow);
  CHECK(raw(Munmap, Base, 3 * Page, 0, 0), 0);
  finish(0);
}

void process_main(U64 *Stack) {
  if (Stack[0] != 2)
    finish(201);
  char Mode = ((const char **)(Stack + 1))[1][0];
  if (Mode == 's')
    startup(Stack);
  if (Mode == 'm' || Mode == 'b')
    mappings(Mode);
  if (Mode == 'i')
    raw(Read, 0, (U64)Input, 1, 0);
  if (Mode == 'f')
    raw(Fstat, 2, (U64)Status, 0, 0);
  if (Mode == 'w')
    raw(ResourceLimit, 0, StackLimit, (U64)Limits, 0);
  if (Mode == 'r')
    raw(Rseq, (U64)RobustHead, 32, 0, 0x53053053);
  if (Mode == 't')
    raw(Ioctl, 0, 0x541b, (U64)Terminal, 0);
  if (Mode == 'T' || Mode == 'K' || Mode == 'X') {
    // PTRACE_TRACEME makes the parent the tracer once, as for a program no
    // debugger started.
    CHECK(raw(Ptrace, TraceMe, 0, 0, 0), 0);
    CHECK(raw(Ptrace, TraceMe, 0, 0, 0), -PermissionDenied);
    if (Mode == 'T')
      raw(Ptrace, Attach, 1, 0, 0);
    else
      raw(Kill, raw(GetPid, 0, 0, 0, 0), Mode == 'K' ? UserSignal : KillSignal,
          0, 0);
  }
  if (Mode == 'F') {
    // The only task finds no waiter to wake. A private key needs no memory;
    // a shared one needs its page.
    const U64 Word = (U64)&FutexWord, Unmapped = 0x1000;
    CHECK(raw6(Futex, Word, FutexWake | FutexPrivate, 1, 0, 0, 0), 0);
    CHECK(raw6(Futex, Word, FutexWake, 1, 0, 0, 0), 0);
    CHECK(raw6(Futex, Unmapped, FutexWake | FutexPrivate, 1, 0, 0, 0), 0);
    CHECK(raw6(Futex, Unmapped, FutexWake, 1, 0, 0, 0), -BadAddress);
    CHECK(raw6(Futex, Word + 1, FutexWake | FutexPrivate, 1, 0, 0, 0),
          -InvalidArgument);
    CHECK(raw6(Futex, UserLimit, FutexWake | FutexPrivate, 1, 0, 0, 0),
          -BadAddress);
    CHECK(raw6(Futex, Word, FutexWakeBitset | FutexPrivate, 1, 0, 0, 0),
          -InvalidArgument);
    // A wait checks its timeout first, then the word.
    CHECK(raw6(Futex, Word, FutexWait | FutexPrivate, 4, 0, 0, 0), -TryAgain);
    CHECK(raw6(Futex, Unmapped, FutexWait | FutexPrivate, 5, 0, 0, 0),
          -BadAddress);
    CHECK(raw6(Futex, Word, FutexWaitBitset | FutexPrivate, 5, 0, 0, 0),
          -InvalidArgument);
    CHECK(raw6(Futex, Word, FutexWait | FutexPrivate, 4, (U64)BadTimeout, 0, 0),
          -InvalidArgument);
    CHECK(raw6(Futex, Word, FutexWait | FutexPrivate, 5, Unmapped, 0, 0),
          -BadAddress);
    CHECK(raw6(Futex, Word, FutexWait | FutexPrivate | FutexClockRealtime, 5, 0,
               0, 0),
          -NotImplemented);
    CHECK(raw6(Futex, Word, 99, 5, 0, 0, 0), -NotImplemented);
    // The word holds the value: nothing can wake the wait.
    raw6(Futex, Word, FutexWait | FutexPrivate, 5, 0, 0, 0);
  }
  if (Mode == 'R') {
    // Relative names start at the working directory, as at a directory FD:
    // open walks dot and parent components; access joins plain names.
    const U64 Here = (U64)-100;
    CHECK(raw(OpenAt, Here, (U64) "map", 0, 0), 3);
    CHECK(raw(PRead, 3, (U64)Bytes, 1, 0), 1);
    CHECK(Bytes[0], 0xa5);
    CHECK(raw(OpenAt, Here, (U64) "./map", 0, 0), 4);
    CHECK(raw(OpenAt, Here, (U64) "../fixture/map", 0, 0), 5);
    CHECK(raw(OpenAt, Here, (U64) "missing", 0, 0), -NoEntry);
    CHECK(raw(FaccessAt, Here, (U64) "map", 0, 0), 0);
    CHECK(raw(FaccessAt, Here, (U64) "missing", 0, 0), -NoEntry);
    // So do the status and link reads glibc's stat and readlink make, which
    // join a plain name to it like access.
    CHECK(raw(NewFstatAt, Here, (U64) "map", (U64)Status, 0), 0);
    CHECK(*(U64 *)(Status + SizeOffset), RelativeMapBytes);
    const U64 Inode = *(U64 *)(Status + InodeOffset);
    CHECK(raw(NewFstatAt, Here, (U64)MapPath, (U64)Status, 0), 0);
    CHECK(*(U64 *)(Status + InodeOffset), Inode);
    CHECK(raw(NewFstatAt, Here, (U64) "missing", (U64)Status, 0), -NoEntry);
    CHECK(raw(ReadlinkAt, Here, (U64) "map", (U64)WorkingDirectory,
              sizeof WorkingDirectory),
          -InvalidArgument);
    CHECK(raw(ReadlinkAt, Here, (U64) "missing", (U64)WorkingDirectory,
              sizeof WorkingDirectory),
          -NoEntry);
    CHECK(raw(Getcwd, (U64)WorkingDirectory, sizeof WorkingDirectory, 0, 0),
          sizeof "/fixture");
    finish(0);
  }
  if (Mode == 'I') {
    // clock_nanosleep picks its clock and the clock's sleep before it reads
    // the request: there is no clock 10, and monotonic raw cannot sleep.
    CHECK(raw(ClockNanosleep, 10, 0, 0, 0), -InvalidArgument);
    CHECK(raw(ClockNanosleep, 4, 0, 0, 0), -OperationNotSupported);
    CHECK(raw(ClockNanosleep, 1, 0, 0x1000, 0), -BadAddress);
    Sleep[0] = 0;
    Sleep[1] = 1000000000;
    CHECK(raw(ClockNanosleep, 1, 0, (U64)Sleep, 0), -InvalidArgument);
    // ITIMER_REAL starts disarmed, and there is no timer 3.
    CHECK(raw(GetIntervalTimer, 3, (U64)Timer, 0, 0), -InvalidArgument);
    CHECK(raw(GetIntervalTimer, 0, (U64)Timer, 0, 0), 0);
    CHECK(Timer[0] | Timer[1] | Timer[2] | Timer[3], 0);
    // Armed for 2.5 s every 1 s, it runs down by a relative realtime sleep of
    // 1.25 s, which advances monotonic time as much.
    Timer[0] = 1;
    Timer[1] = 0;
    Timer[2] = 2;
    Timer[3] = 500000;
    CHECK(raw(SetIntervalTimer, 0, (U64)Timer, (U64)OldTimer, 0), 0);
    CHECK(OldTimer[0] | OldTimer[1] | OldTimer[2] | OldTimer[3], 0);
    Sleep[0] = 1;
    Sleep[1] = 250000000;
    CHECK(raw(ClockNanosleep, 0, 0, (U64)Sleep, 0), 0);
    CHECK(raw(ClockGetTime, 1, (U64)Now, 0, 0), 0);
    CHECK(Now[0], BootSeconds + 1);
    CHECK(Now[1], 250000000);
    CHECK(raw(GetIntervalTimer, 0, (U64)Timer, 0, 0), 0);
    CHECK(Timer[0], 1);
    CHECK(Timer[1], 0);
    CHECK(Timer[2], 1);
    CHECK(Timer[3], 250000);
    // A timeval past a second is EINVAL, and so is timer 3 with a valid one;
    // neither changes the timer. A null value disarms it, clears its
    // interval and reports what was left.
    Timer[3] = 1000000;
    CHECK(raw(SetIntervalTimer, 0, (U64)Timer, 0, 0), -InvalidArgument);
    Timer[3] = 0;
    CHECK(raw(SetIntervalTimer, 3, (U64)Timer, 0, 0), -InvalidArgument);
    CHECK(raw(SetIntervalTimer, 0, 0, (U64)OldTimer, 0), 0);
    CHECK(OldTimer[0], 1);
    CHECK(OldTimer[2], 1);
    CHECK(OldTimer[3], 250000);
    CHECK(raw(GetIntervalTimer, 0, (U64)Timer, 0, 0), 0);
    CHECK(Timer[0] | Timer[1] | Timer[2] | Timer[3], 0);
#if !defined(__aarch64__)
    // alarm returns the seconds left, rounding a part second of half a second
    // or more up.
    CHECK(raw(Alarm, 5, 0, 0, 0), 0);
    Sleep[0] = 0;
    Sleep[1] = 400000000;
    CHECK(raw(ClockNanosleep, 1, 0, (U64)Sleep, 0), 0);
    CHECK(raw(Alarm, 3, 0, 0, 0), 5);
    CHECK(raw(Alarm, 0, 0, 0, 0), 3);
#endif
    finish(0);
  }
  if (Mode == 'A') {
    // A sleep that reaches an armed ITIMER_REAL stops before time passes it.
    Timer[2] = 1;
    CHECK(raw(SetIntervalTimer, 0, (U64)Timer, 0, 0), 0);
    Sleep[0] = 2;
    raw(ClockNanosleep, 1, 0, (U64)Sleep, 0);
  }
  if (Mode == 'V')
    raw(GetIntervalTimer, 1, (U64)Timer, 0, 0);
  if (Mode == 'N') {
    Sleep[0] = 1;
    raw(ClockNanosleep, 0, TimerAbsoluteTime, (U64)Sleep, 0);
  }
  if (Mode == 'U') {
    // The whole utsname is copied, or nothing for an unmapped buffer.
    CHECK(raw(Uname, 0x1000, 0, 0, 0), -BadAddress);
    CHECK(raw(Uname, (U64)Uts, 0, 0, 0), 0);
    raw(Write, 1, (U64)Uts, sizeof Uts, 0);
    finish(0);
  }
  if (Mode == 'M')
    raw6(Mmap, 0, 4096, 1, 2, 0, 0);
  if (Mode == 'p') {
    // A buffer whose second page is unmapped: Linux counts such a copy per
    // pipe buffer, which the declared input does not fix.
    U64 Pages = raw6(Mmap, 0, 8192, 3, 0x22, ~0UL, 0);
    CHECK(raw(Munmap, Pages + 4096, 4096, 0, 0), 0);
    raw(Read, 0, Pages + 4095, 2, 0);
  }
  finish(202);
}
