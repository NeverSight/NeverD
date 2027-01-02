//===- linux_positioned.c - Positioned file I/O on LP64 ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum { OpenAt = 257, Seek = 8, Dup = 32, Exit = 60 };
enum {
  ReadAt = 17,
  WriteAt = 18,
  ReadV = 295,
  WriteV = 296,
  ReadV2 = 327,
  WriteV2 = 328
};
#else
enum { OpenAt = 56, Seek = 62, Dup = 23, Exit = 93 };
enum {
  ReadAt = 67,
  WriteAt = 68,
  ReadV = 69,
  WriteV = 70,
  ReadV2 = 286,
  WriteV2 = 287
};
#endif

struct Range {
  void *base;
  U size;
};

static long transfer(U Route, U Nr, int FD, void *Buf, U Count, long Offset) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern long pread(int, void *, U, long), pread64(int, void *, U, long);
    extern long pwrite(int, const void *, U, long),
        pwrite64(int, const void *, U, long);
    extern long preadv(int, const struct Range *, int, long),
        preadv64(int, const struct Range *, int, long);
    extern long pwritev(int, const struct Range *, int, long),
        pwritev64(int, const struct Range *, int, long);
    *__errno() = 74;
    long R;
    if (Nr == ReadAt)
      R = Route == 2 ? pread(FD, Buf, Count, Offset)
                     : pread64(FD, Buf, Count, Offset);
    else if (Nr == WriteAt)
      R = Route == 2 ? pwrite(FD, Buf, Count, Offset)
                     : pwrite64(FD, Buf, Count, Offset);
    else if (Nr == ReadV)
      R = Route == 2 ? preadv(FD, Buf, Count, Offset)
                     : preadv64(FD, Buf, Count, Offset);
    else
      R = Route == 2 ? pwritev(FD, Buf, Count, Offset)
                     : pwritev64(FD, Buf, Count, Offset);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  // pos_h in the raw vector ABI cannot alter the low 64-bit offset.
  return checkedCall(Route, Nr, FD, (U)Buf, Count, Offset, ~0UL, 0);
}

U positioned_io(U Route) {
  const U Path = (U) "/fixture/positioned";
  const long FD = call6(OpenAt, -100, Path, 2, 0, 0, 0);
  const long Alias = call6(Dup, FD, 0, 0, 0, 0, 0);
  const long Append = call6(OpenAt, -100, Path, 2 | 02000, 0, 0, 0);
  if (FD < 0 || Alias < 0 || Append < 0 ||
      call6(Seek, Alias, 2, 0, 0, 0, 0) != 2)
    return 1;
  char Buf[12];
  for (U I = 0; I < sizeof(Buf); ++I)
    Buf[I] = '#';
  struct Range Parts[3];
  Parts[0].base = "UV";
  Parts[0].size = 2;
  Parts[1].base = (void *)1;
  Parts[1].size = 0;
  Parts[2].base = "W";
  Parts[2].size = 1;
  if (transfer(Route, WriteAt, FD, "XY", 2, 5) != 2 ||
      transfer(Route, WriteV, Alias, Parts, 3, 1) != 3 ||
      transfer(Route, ReadAt, FD, Buf + 1, 9, 0) != 7)
    return 2;
  if (Buf[0] != '#' || Buf[1] != 'a' || Buf[2] != 'U' || Buf[3] != 'V' ||
      Buf[4] != 'W' || Buf[5] || Buf[6] != 'X' || Buf[7] != 'Y' ||
      Buf[8] != '#')
    return 3;
  if (transfer(Route, WriteAt, Append, "K", 1, 0) != 1 ||
      transfer(Route, WriteV, Append, Parts, 3, 0) != 3 ||
      call6(Seek, Append, 0, 1, 0, 0, 0) != 0 ||
      call6(Seek, FD, 0, 1, 0, 0, 0) != 2)
    return 4;
  struct Range Out[2];
  Out[0].base = Buf + 8;
  Out[0].size = 2;
  Out[1].base = Buf + 1;
  Out[1].size = 4;
  if (transfer(Route, ReadV, FD, Out, 2, 7) != 4 || Buf[8] != 'K' ||
      Buf[9] != 'U' || Buf[10] != '#' || Buf[1] != 'V' || Buf[2] != 'W' ||
      Buf[3] != 'V' || transfer(Route, ReadV, Alias, Out, 2, 1UL << 32) != 0)
    return 5;
  if (transfer(Route, ReadAt, -1, Buf, 1, -1) != -22 ||
      transfer(Route, WriteAt, FD, (void *)1, 1, 0) != -14 ||
      transfer(Route, ReadV, -1, (void *)1, 1, 0) != -9 ||
      transfer(Route, WriteV, FD, (void *)1, 1025, 0) != -22 ||
      transfer(Route, ReadV, FD, Out, 2, -1) != -22)
    return 6;
  if (call6(Seek, Alias, 0, 1, 0, 0, 0) != 2)
    return 7;
  // Android API 28 has no named v2 imports. Test the raw ABI and syscall.
  U ViaLibc = Route == 1;
  if (checkedCall(ViaLibc, WriteV2, Alias, (U)Parts, 3, -1, 1, 0) != 3 ||
      call6(Seek, FD, 0, 1, 0, 0, 0) != 5 ||
      checkedCall(ViaLibc, ReadV2, FD, (U)Out, 2, 2, 1, 0) != 6 ||
      Buf[8] != 'U' || Buf[9] != 'V' || Buf[1] != 'W' || Buf[2] != 'X' ||
      Buf[3] != 'Y' || Buf[4] != 'K' || call6(Seek, Alias, 0, 1, 0, 0, 0) != 5)
    return 8;
  if (checkedCall(ViaLibc, WriteV2, FD, (U)Parts, 3, 6, 1, 0) != 3 ||
      checkedCall(ViaLibc, ReadV2, Alias, (U)Out, 2, -1, 1, 0) != 6 ||
      Buf[8] != 'X' || Buf[9] != 'U' || Buf[1] != 'V' || Buf[2] != 'W' ||
      Buf[3] != 'V' || Buf[4] != 'W' || call6(Seek, FD, 0, 1, 0, 0, 0) != 11)
    return 9;
  // RWF_APPEND affects one vector only. An explicit position leaves the
  // shared cursor alone. A position of -1 publishes the new end via dup.
  if (checkedCall(ViaLibc, WriteV2, FD, (U)Parts, 3, 1, 1, 0x10) != 3 ||
      call6(Seek, Alias, 0, 1, 0, 0, 0) != 11 ||
      checkedCall(ViaLibc, WriteV2, Alias, (U)Parts, 1, -1, 1, 0x10) != 2 ||
      call6(Seek, FD, 0, 1, 0, 0, 0) != 16 ||
      checkedCall(ViaLibc, ReadV2, FD, (U)Out, 2, 11, 1, 0x10) != 5 ||
      Buf[8] != 'U' || Buf[9] != 'V' || Buf[1] != 'W' || Buf[2] != 'U' ||
      Buf[3] != 'V' || transfer(Route, WriteV, Alias, Parts, 1, 0) != 2 ||
      call6(Seek, FD, 0, 2, 0, 0, 0) != 16)
    return 10;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  (void)Stack;
  call6(Exit, positioned_io(0), 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
