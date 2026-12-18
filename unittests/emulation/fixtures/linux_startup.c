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
  Exit = 60,
  ModeOffset = 24,
  StatusSize = 144
};
#endif
enum {
  BadAddress = 14,
  InvalidArgument = 22,
  NoSuchProcess = 3,
  NotImplemented = 38,
  NotTerminal = 25,
  IllegalSeek = 29,
  StackLimit = 3,
  FileLimit = 7,
  HardwareCapabilities = 16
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

void process_main(U64 *Stack) {
  if (Stack[0] != 2)
    finish(201);
  char Mode = ((const char **)(Stack + 1))[1][0];
  if (Mode == 's')
    startup(Stack);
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
  if (Mode == 'p') {
    // A buffer whose second page is unmapped: Linux counts such a copy per
    // pipe buffer, which the declared input does not fix.
    U64 Pages = raw6(Mmap, 0, 8192, 3, 0x22, ~0UL, 0);
    CHECK(raw(Munmap, Pages + 4096, 4096, 0, 0), 0);
    raw(Read, 0, Pages + 4095, 2, 0);
  }
  finish(202);
}
