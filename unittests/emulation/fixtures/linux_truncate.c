//===- linux_truncate.c - LP64 file length and open descriptions ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum {
  OpenAt = 257,
  Close = 3,
  Dup = 32,
  Seek = 8,
  ReadAt = 17,
  Write = 1,
  Truncate = 76,
  Ftruncate = 77,
  Exit = 60
};
#else
enum {
  OpenAt = 56,
  Close = 57,
  Dup = 23,
  Seek = 62,
  ReadAt = 67,
  Write = 64,
  Truncate = 45,
  Ftruncate = 46,
  Exit = 93
};
#endif

static long resize(U Route, U Nr, U Target, long Length) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern int truncate(const char *, long), truncate64(const char *, long);
    extern int ftruncate(int, long), ftruncate64(int, long);
    *__errno() = 74;
    int R;
    if (Nr == Truncate)
      R = Route == 2 ? truncate((const char *)Target, Length)
                     : truncate64((const char *)Target, Length);
    else
      R = Route == 2 ? ftruncate(Target, Length) : ftruncate64(Target, Length);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Nr, Target, Length, 0, 0, 0, 0);
}

U truncate_io(U Route) {
  const U Path = (U) "/fixture/truncate";
  long FD = call6(OpenAt, -100, Path, 2, 0, 0, 0);
  long Alias = call6(Dup, FD, 0, 0, 0, 0, 0);
  long Reader = call6(OpenAt, -100, Path, 0, 0, 0, 0);
  long Append = call6(OpenAt, -100, Path, 1 | 02000, 0, 0, 0);
  if (FD < 0 || Alias < 0 || Reader < 0 || Append < 0 ||
      call6(Seek, Alias, 5, 0, 0, 0, 0) != 5)
    return 1;

  char Buf[8];
  if (resize(Route, Ftruncate, (1UL << 32) | FD, 2) ||
      call6(Seek, Alias, 0, 1, 0, 0, 0) != 5 ||
      call6(ReadAt, Reader, (U)Buf, 8, 0, 0, 0) != 2 || Buf[0] != 'a' ||
      Buf[1] != 'b')
    return 2;
  if (resize(Route, Truncate, (U) "/fixture/./truncate", 6) ||
      call6(Seek, FD, 0, 1, 0, 0, 0) != 5 ||
      call6(Write, Append, (U) "X", 1, 0, 0, 0) != 1 ||
      call6(Write, Alias, (U) "Y", 1, 0, 0, 0) != 1 ||
      call6(ReadAt, Reader, (U)Buf, 8, 0, 0, 0) != 7 || Buf[0] != 'a' ||
      Buf[1] != 'b' || Buf[2] || Buf[3] || Buf[4] || Buf[5] != 'Y' ||
      Buf[6] != 'X')
    return 3;
  if (resize(Route, Truncate, 1, -1) != -22 ||
      resize(Route, Truncate, 1, 1) != -14 ||
      resize(Route, Truncate, (U) "/fixture/missing", 4) != -2 ||
      resize(Route, Truncate, (U) "/fixture", 0) != -21 ||
      resize(Route, Truncate, (U) "/fixture/truncate/", 3) != -20 ||
      resize(Route, Ftruncate, Reader, 0) != -22 ||
      resize(Route, Ftruncate, -1, -1) != -22 ||
      call6(Close, FD, 0, 0, 0, 0, 0) ||
      resize(Route, Ftruncate, FD, 0) != -9 ||
      call6(ReadAt, Reader, (U)Buf, 8, 0, 0, 0) != 7)
    return 4;
  if (resize(Route, Truncate, Path, 0) || resize(Route, Ftruncate, Append, 7) ||
      call6(Seek, Alias, 0, 1, 0, 0, 0) != 6 ||
      call6(Seek, Append, 0, 1, 0, 0, 0) != 7 ||
      call6(ReadAt, Reader, (U)Buf, 8, 0, 0, 0) != 7)
    return 5;
  for (U I = 0; I != 7; ++I)
    if (Buf[I])
      return 6;
  return 0;
}

static long seek(U Route, int FD, long Offset, int Whence) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern long lseek(int, long, int), lseek64(int, long, int);
    *__errno() = 74;
    long R =
        Route == 2 ? lseek(FD, Offset, Whence) : lseek64(FD, Offset, Whence);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Seek, FD, Offset, Whence, 0, 0, 0);
}

U seek_extents(U Route) {
  enum { Set = 0, Current = 1, Data = 3, Hole = 4 };
  const U Path = (U) "/fixture/data";
  long Reader = call6(OpenAt, -100, Path, 0, 0, 0, 0);
  long Alias = call6(Dup, Reader, 0, 0, 0, 0, 0);
  if (Reader < 0 || Alias < 0 || seek(Route, Reader, 1, Data) != 1 ||
      seek(Route, Alias, 2, Hole) != 6 || seek(Route, Reader, 0, Current) != 6)
    return 1;
  long FD = call6(OpenAt, -100, Path, 2, 0, 0, 0);
  if (FD < 0 || resize(Route, Ftruncate, FD, 16384) ||
      seek(Route, Reader, 0, Hole) != 4096 ||
      seek(Route, Alias, 4111, Hole) != 4111 ||
      seek(Route, Reader, 4096, Data) != -6 ||
      seek(Route, Alias, 0, Current) != 4111)
    return 2;
  // An explicit zero allocates its page. A hole also reads zero.
  char Zero = 0;
  if (seek(Route, FD, 8193, Set) != 8193 ||
      call6(Write, FD, (U)&Zero, 1, 0, 0, 0) != 1 ||
      seek(Route, Reader, 4096, Data) != 8192 ||
      seek(Route, Reader, 8195, Data) != 8195 ||
      seek(Route, Alias, 8192, Hole) != 12288 ||
      seek(Route, FD, 0, Current) != 8194)
    return 3;
  if (seek(Route, FD, 4096, Set) != 4096 ||
      call6(Write, FD, (U)&Zero, 1, 0, 0, 0) != 1 ||
      seek(Route, Alias, 0, Hole) != 12288 ||
      resize(Route, Truncate, Path, 8193) ||
      seek(Route, Reader, 1, Hole) != 8193 ||
      seek(Route, Reader, 8193, Hole) != -6 ||
      seek(Route, Reader, 8193, Data) != -6 ||
      seek(Route, Reader, -1, Hole) != -6 ||
      seek(Route, Reader, -1, Data) != -6 ||
      seek(Route, Alias, 0, Current) != 8193)
    return 4;
  if (resize(Route, Ftruncate, FD, 0) || seek(Route, Alias, 0, Hole) != -6 ||
      seek(Route, Alias, 0, Data) != -6 || resize(Route, Ftruncate, FD, 1) ||
      seek(Route, Alias, 0, Data) != -6 || seek(Route, Reader, 0, Hole) != 0)
    return 5;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  U Status = Stack[0] > 1 && *(char *)Stack[2] == 's' ? seek_extents(0)
                                                      : truncate_io(0);
  call6(Exit, Status, 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
