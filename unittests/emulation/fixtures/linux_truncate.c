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
  UnlinkAt = 263,
  RenameAt2 = 316,
  ReadlinkAt = 267,
  Stat = 5,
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
  UnlinkAt = 35,
  RenameAt2 = 276,
  ReadlinkAt = 78,
  Stat = 80,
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

static long remove_file(U Route, const char *Path) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern int unlink(const char *), unlinkat(int, const char *, int);
    *__errno() = 74;
    int R = Route == 2 ? unlink(Path) : unlinkat(-100, Path, 0);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, UnlinkAt, -100, (U)Path, 0, 0, 0, 0);
}

U unlink_open(U Route) {
  const char *Path = "/fixture/data";
  const U Link = (U) "/proc/self/fd/4";
  static const char Deleted[] = "/fixture/data (deleted)";
  char Buf[32];
  U Status[18];
  long FD = call6(OpenAt, -100, (U)Path, 2, 0, 0, 0);
  if (FD != 3 || call6(Dup, FD, 0, 0, 0, 0, 0) != 4 ||
      call6(Close, FD, 0, 0, 0, 0, 0) || remove_file(Route, Path) ||
      remove_file(Route, Path) != -2 ||
      call6(OpenAt, -100, (U)Path, 0, 0, 0, 0) != -2)
    return 1;
  if (call6(Stat, 4, (U)Status, 0, 0, 0, 0) || Status[1] != 42 ||
      Status[6] != 6)
    return 2;
#if defined(__x86_64__)
  if (Status[2] != 0)
    return 3;
#else
  if ((Status[2] >> 32) != 0)
    return 3;
#endif
  if (call6(OpenAt, -100, (U)Path, 0102, 0600, 0, 0) != 3 ||
      call6(Stat, 3, (U)Status, 0, 0, 0, 0) || Status[1] == 42 ||
      Status[6] != 0 ||
      call6(ReadlinkAt, -100, Link, (U)Buf, sizeof(Buf), 0, 0) !=
          sizeof(Deleted) - 1)
    return 4;
  for (U I = 0; I < sizeof(Deleted) - 1; ++I)
    if (Buf[I] != Deleted[I])
      return 5;
  if (resize(Route, Ftruncate, 4, 2) ||
      call6(Write, 4, (U) "A", 1, 0, 0, 0) != 1 ||
      call6(Write, 3, (U) "new", 3, 0, 0, 0) != 3 ||
      call6(ReadAt, 4, (U)Buf, 8, 0, 0, 0) != 2 || Buf[0] != 'A' ||
      (unsigned char)Buf[1] != 0xff || call6(Close, 4, 0, 0, 0, 0, 0) ||
      call6(ReadlinkAt, -100, Link, (U)Buf, sizeof(Buf), 0, 0) != -2 ||
      call6(ReadAt, 3, (U)Buf, 8, 0, 0, 0) != 3 || Buf[0] != 'n' ||
      Buf[1] != 'e' || Buf[2] != 'w')
    return 6;
  return 0;
}

static long move_file(U Route, const char *From, const char *To, U Flags) {
#ifdef __ANDROID__
  // API 28 provides rename and renameat. Pass flags via syscall.
  if (!Flags && Route >= 2) {
    extern int *__errno(void);
    extern int rename(const char *, const char *);
    extern int renameat(int, const char *, int, const char *);
    *__errno() = 74;
    int R = Route == 2 ? rename(From, To) : renameat(-100, From, -100, To);
    return R == -1 ? -*__errno() : (*__errno() == 74 ? R : -4096);
  }
#endif
  return checkedCall(Route, RenameAt2, -100, (U)From, -100, (U)To, Flags, 0);
}

U rename_replace(U Route) {
  static const char A[] = "/fixture/data", B[] = "/fixture/moved";
  const U Link = (U) "/proc/self/fd/4";
  static const char Deleted[] = "/fixture/data (deleted)";
  char Buf[32];
  U Status[18];
  if (call6(OpenAt, -100, (U)A, 2, 0, 0, 0) != 3 ||
      call6(OpenAt, -100, (U)B, 2, 0, 0, 0) != 4 ||
      move_file(Route, A, B, 1) != -17 || move_file(Route, A, B, 3) != -22 ||
      move_file(Route, A, B, 2))
    return 1;
  // Exchange moves both names. The second descriptor now refers to A.
  if (call6(ReadlinkAt, -100, Link, (U)Buf, sizeof(Buf), 0, 0) !=
          sizeof(A) - 1 ||
      call6(Stat, 4, (U)Status, 0, 0, 0, 0) || Status[1] != 43 ||
      Status[6] != 3)
    return 2;
  for (U I = 0; I < sizeof(A) - 1; ++I)
    if (Buf[I] != A[I])
      return 3;
  if (move_file(Route, B, A, 0) || move_file(Route, A, B, 2) != -2 ||
      call6(OpenAt, -100, (U)B, 0, 0, 0, 0) != -2 ||
      call6(OpenAt, -100, (U)A, 0, 0, 0, 0) != 5 ||
      call6(Stat, 5, (U)Status, 0, 0, 0, 0) || Status[1] != 42 ||
      call6(Stat, 4, (U)Status, 0, 0, 0, 0) || Status[1] != 43 ||
      call6(ReadlinkAt, -100, Link, (U)Buf, sizeof(Buf), 0, 0) !=
          sizeof(Deleted) - 1)
    return 4;
#if defined(__x86_64__)
  if (Status[2] != 0)
#else
  if (Status[2] >> 32)
#endif
    return 5;
  for (U I = 0; I < sizeof(Deleted) - 1; ++I)
    if (Buf[I] != Deleted[I])
      return 6;
  if (call6(Write, 4, (U) "V", 1, 0, 0, 0) != 1 ||
      call6(Write, 3, (U) "S", 1, 0, 0, 0) != 1 ||
      call6(ReadAt, 5, (U)Buf, sizeof(Buf), 0, 0, 0) != 6 || Buf[0] != 'S' ||
      call6(ReadAt, 4, (U)Buf, sizeof(Buf), 0, 0, 0) != 3 || Buf[0] != 'V' ||
      Buf[1] != 'l' || Buf[2] != 'd')
    return 7;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  U Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  U Status = Mode == 's'   ? seek_extents(0)
             : Mode == 'u' ? unlink_open(0)
             : Mode == 'r' ? rename_replace(0)
                           : truncate_io(0);
  call6(Exit, Status, 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
