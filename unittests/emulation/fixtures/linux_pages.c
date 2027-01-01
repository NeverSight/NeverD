//===- linux_pages.c - Guest page geometry on Linux and Android -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "linux_syscall.h"
typedef unsigned char Byte;
#if defined(__aarch64__)
enum {
  Fcntl = 25,
  OpenAt = 56,
  Close = 57,
  Pipe2 = 59,
  Read = 63,
  Write = 64,
  Exit = 93,
  Munmap = 215,
  Mmap = 222,
  Mprotect = 226,
  Mincore = 232
};
#else
enum {
  Read = 0,
  Write = 1,
  Close = 3,
  Mmap = 9,
  Mprotect = 10,
  Munmap = 11,
  Mincore = 27,
  Exit = 60,
  Fcntl = 72,
  OpenAt = 257,
  Pipe2 = 293
};
#endif

static U call(U Nr, U A, U B, U C) { return call6(Nr, A, B, C, 0, 0, 0); }

// Return the independently observed page size in KiB, or a distinct error.
static U check_pages(U Page) {
  if (Page != 4096 && Page != 16384 && Page != 65536)
    return 101;
  U Hint = 0x60000000;
  U Base = call6(Mmap, Hint, Page + 1, 3, 0x22, ~0UL, 0);
  if (Base != Hint)
    return 102;
  Byte *Area = (Byte *)Base;
  Area[0] = 0x31;
  Area[Page] = 0x57;
  Area[2 * Page - 1] = 0x85;
  Byte Vec[3];
  Vec[0] = Vec[1] = Vec[2] = 0xcc;
  if (call(Mincore, Base, Page + 1, (U)Vec) || Vec[0] != 1 || Vec[1] != 0 ||
      Vec[2] != 0xcc)
    return 103;
  if (call(Mprotect, Base + Page / 2, 1, 1) != (U)-22 ||
      call(Mprotect, Base + Page, 1, 1))
    return 104;
  int FDs[2];
  if (call(Pipe2, (U)FDs, 04000, 0))
    return 105;
  if (call(Fcntl, FDs[1], 1032, 0) != Page * 16)
    return 106;
  if (call(Write, FDs[1], Base, Page + 1) != Page + 1 ||
      call(Read, FDs[0], Base, Page) != Page ||
      call(Read, FDs[0], Base + 1, 1) != 1 || Area[0] != 0x31 ||
      Area[1] != 0x57 || Area[2 * Page - 1] != 0x85)
    return 107;
  if (call(Close, FDs[0], 0, 0) || call(Close, FDs[1], 0, 0) ||
      call(Munmap, Base + Page / 2, 1, 0) != (U)-22 ||
      call(Munmap, Base, Page + 1, 0))
    return 108;
  U Device = call(OpenAt, (U)-100, (U) "/fixture/pages", 0);
  if (Device >= (U)-4095)
    return 109;
  U Shared = call6(Mmap, Hint, 1, 1, 1, Device, Page);
  if (Shared != Hint || ((Byte *)Shared)[0] != 0xa1 ||
      ((Byte *)Shared)[Page - 1] != 0xb2)
    return 110;
  if (call(Close, Device, 0, 0) || call(Munmap, Shared, 1, 0))
    return 111;
  return Page >> 10;
}

#ifdef __ANDROID__
extern int getpagesize(void);
extern U getauxval(U);
extern long sysconf(int);
extern int pthread_attr_init(void *);
extern int pthread_attr_getguardsize(const void *, U *);

U page_queries(void) {
  U Page = getpagesize();
  if (getauxval(6) != Page || (U)sysconf(0x27) != Page ||
      (U)sysconf(0x28) != Page)
    return 112;
  U Attr[7], Guard;
  if (pthread_attr_init(Attr) || pthread_attr_getguardsize(Attr, &Guard) ||
      Guard != Page)
    return 113;
  return check_pages(Page);
}
#else
void process_main(U *Stack) {
  U *Aux = Stack + Stack[0] + 2;
  while (*Aux)
    ++Aux;
  for (++Aux; *Aux; Aux += 2)
    if (Aux[0] == 6)
      call(Exit, check_pages(Aux[1]), 0, 0);
  call(Exit, 114, 0, 0);
  __builtin_trap();
}
#endif
