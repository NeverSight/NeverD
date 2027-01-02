//===- linux_truncate.c - LP64 file length and open descriptions ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum {
  OpenAt = 257,
  MemFD = 319,
  Fcntl = 72,
  Getdents = 217,
  Directory = 00200000,
  NoFollow = 00400000,
  LargeFile = 00100000,
  Close = 3,
  Dup = 32,
  Seek = 8,
  ReadAt = 17,
  ReadV2 = 327,
  WriteV2 = 328,
  Write = 1,
  Truncate = 76,
  Ftruncate = 77,
  Fsync = 74,
  Fdatasync = 75,
  SyncFS = 306,
  SyncRange = 277,
  Fallocate = 285,
  UnlinkAt = 263,
  RenameAt2 = 316,
  CopyRange = 326,
  Sendfile = 40,
  ReadlinkAt = 267,
  Stat = 5,
  Exit = 60
};
#else
enum {
  OpenAt = 56,
  MemFD = 279,
  Fcntl = 25,
  Getdents = 61,
  Directory = 040000,
  NoFollow = 0100000,
  LargeFile = 0400000,
  Close = 57,
  Dup = 23,
  Seek = 62,
  ReadAt = 67,
  ReadV2 = 286,
  WriteV2 = 287,
  Write = 64,
  Truncate = 45,
  Ftruncate = 46,
  Fsync = 82,
  Fdatasync = 83,
  SyncFS = 267,
  SyncRange = 84,
  Fallocate = 47,
  UnlinkAt = 35,
  RenameAt2 = 276,
  CopyRange = 285,
  Sendfile = 71,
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

static long synchronize(U Route, U Number, int FD, long Offset, long Length,
                        unsigned Flags) {
#ifdef __ANDROID__
  if (Route == 2) {
    extern int *__errno(void);
    extern int fsync(int), fdatasync(int), syncfs(int);
    extern int sync_file_range(int, long, long, unsigned);
    *__errno() = 74;
    int R = Number == Fsync       ? fsync(FD)
            : Number == Fdatasync ? fdatasync(FD)
            : Number == SyncFS    ? syncfs(FD)
                                  : sync_file_range(FD, Offset, Length, Flags);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Number, FD, Offset, Length, Flags, 0, 0);
}

U sync_io(U Route) {
  const U Path = (U) "/fixture/truncate";
  long FD = call6(OpenAt, -100, Path, 2, 0, 0, 0);
  long Alias = call6(Dup, FD, 0, 0, 0, 0, 0);
  long Reader = call6(OpenAt, -100, Path, 0, 0, 0, 0);
  long OnlyPath = call6(OpenAt, -100, Path, 010000000, 0, 0, 0);
  if (FD < 0 || Alias < 0 || Reader < 0 || OnlyPath < 0 ||
      call6(Write, Alias, (U) "test", 4, 0, 0, 0) != 4)
    return 1;
  for (U I = 0; I != 4; ++I) {
    U Nr = I == 0 ? Fsync : I == 1 ? Fdatasync : I == 2 ? SyncFS : SyncRange;
    if (synchronize(Route, Nr, FD, 1, 2, 7) ||
        synchronize(Route, Nr, Reader, 4096, 0, 0) ||
        synchronize(Route, Nr, OnlyPath, -1, -1, 8) != -9 ||
        synchronize(Route, Nr, -1, -1, -1, 8) != -9)
      return 2 + I;
  }
  if (synchronize(Route, SyncRange, Alias, -1, 2, 0) != -22 ||
      synchronize(Route, SyncRange, Alias, 1, -1, 1) != -22 ||
      synchronize(Route, SyncRange, Alias, 0x7fffffffffffffffL, 1, 2) != -22 ||
      synchronize(Route, SyncRange, Alias, 0, 1, 8) != -22 ||
      synchronize(Route, SyncRange, Alias, 0x100000000L, 0, 4))
    return 6;
  char B[4];
  if (call6(Seek, FD, 0, 1, 0, 0, 0) != 4 ||
      call6(Seek, Reader, 0, 1, 0, 0, 0) ||
      call6(ReadAt, Reader, (U)B, sizeof(B), 0, 0, 0) != 4 || B[0] != 't' ||
      B[1] != 'e' || B[2] != 's' || B[3] != 't')
    return 7;
  if (call6(Close, FD, 0, 0, 0, 0, 0) ||
      synchronize(Route, Fsync, FD, 0, 0, 0) != -9 ||
      synchronize(Route, Fsync, Alias, 0, 0, 0))
    return 8;
  return 0;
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

static long allocate(U Route, int FD, int Mode, long Offset, long Length) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern int fallocate(int, int, long, long),
        fallocate64(int, int, long, long);
    *__errno() = 74;
    int R = Route == 2 ? fallocate(FD, Mode, Offset, Length)
                       : fallocate64(FD, Mode, Offset, Length);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Fallocate, FD, Mode, Offset, Length, 0, 0);
}

static long open_path(U Route, int Dir, const char *Path, int Flags) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern int open(const char *, int, ...), open64(const char *, int, ...);
    extern int openat(int, const char *, int, ...),
        openat64(int, const char *, int, ...);
    *__errno() = 74;
    int R;
    if (Dir == -100)
      R = Route == 2 ? open(Path, Flags, 0600) : open64(Path, Flags, 0600);
    else
      R = Route == 2 ? openat(Dir, Path, Flags, 0600)
                     : openat64(Dir, Path, Flags, 0600);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, OpenAt, Dir, (U)Path, Flags, 0600, 0, 0);
}

static long created(U Route, int FD) {
  enum { Query = 1028 };
#ifdef __ANDROID__
  if (Route == 2) {
    extern int *__errno(void);
    extern int fcntl(int, int, ...);
    *__errno() = 74;
    int R = fcntl(FD, Query, 0);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Fcntl, FD, Query, 123, 0, 0, 0);
}

U creation_query(U Route, U Available) {
  const char *Path = "/fixture/data";
  long Existing = open_path(Route, -100, Path, 0102);
  if (Existing < 0 || created(Route, Existing) != (Available ? 0 : -22))
    return 1;
  if (call6(UnlinkAt, -100, (U)Path, 0, 0, 0, 0))
    return 2;
  long New = open_path(Route, -100, Path, 0302);
  long Copy = call6(Dup, New, 0, 0, 0, 0, 0);
  long Again = open_path(Route, -100, Path, 0102);
  long Name = open_path(Route, -100, Path, 010000000);
  if (New < 0 || Copy < 0 || Again < 0 || Name < 0)
    return 3;
  if (created(Route, New) != (Available ? 1 : -22) ||
      created(Route, Existing) != (Available ? 0 : -22) ||
      created(Route, Again) != (Available ? 0 : -22) ||
      created(Route, Name) != (Available ? 0 : -9))
    return 4;
  if (call6(Close, New, 0, 0, 0, 0, 0) || created(Route, New) != -9 ||
      call6(Fcntl, Copy, 4, 02000, 0, 0, 0) ||
      created(Route, Copy) != (Available ? 1 : -22))
    return 5;
  return 0;
}

U memfd_data(U Route, U ExecSeals) {
  enum { AddSeals = 1033, GetSeals = 1034 };
  if (checkedCall(Route, MemFD, 1, 0x80, 0, 0, 0, 0) != -22 ||
      checkedCall(Route, MemFD, 1, 0, 0, 0, 0, 0) != -14)
    return 1;
  long FD = checkedCall(Route, MemFD, (U) "a/b", 3, 0, 0, 0, 0);
  long Alias = call6(Dup, FD, 0, 0, 0, 0, 0);
  if (FD < 0 || Alias < 0 ||
      checkedCall(Route, Fcntl, FD, 1, 0, 0, 0, 0) != 1 ||
      call6(Fcntl, Alias, 1, 0, 0, 0, 0) ||
      call6(Fcntl, Alias, 3, 0, 0, 0, 0) != (LargeFile | 2) ||
      call6(Fcntl, FD, GetSeals, 0, 0, 0, 0))
    return 2;
  U S[18], T[18];
  if (call6(Stat, FD, (U)S, 0, 0, 0, 0) || S[0] != 7 || !S[1] || S[6] || S[8])
    return 3;
  U Page = (unsigned)S[7];
  if ((Page != 4096 && Page != 16384 && Page != 65536) ||
      checkedCall(Route, Ftruncate, Alias, Page * 2, 0, 0, 0, 0) ||
      call6(Seek, FD, Page, 0, 0, 0, 0) != (long)Page ||
      checkedCall(Route, Write, FD, (U) "abc", 3, 0, 0, 0) != 3 ||
      call6(Seek, Alias, 0, 1, 0, 0, 0) != (long)(Page + 3) ||
      call6(Seek, Alias, 0, 3, 0, 0, 0) != (long)Page ||
      call6(Seek, FD, Page, 4, 0, 0, 0) != (long)(2 * Page) ||
      call6(Stat, FD, (U)T, 0, 0, 0, 0) || T[1] != S[1] || T[6] != Page * 2 ||
      T[8] != Page / 512)
    return 4;
  if (checkedCall(Route, Fcntl, FD, AddSeals, 6, 0, 0, 0) ||
      call6(Fcntl, Alias, GetSeals, 0, 0, 0, 0) != 6 ||
      checkedCall(Route, Ftruncate, Alias, 0, 0, 0, 0, 0) != -1 ||
      checkedCall(Route, Ftruncate, FD, Page * 2 + 1, 0, 0, 0, 0) != -1 ||
      checkedCall(Route, Write, FD, (U) "x", 1, 0, 0, 0) != -1 ||
      call6(Seek, Alias, Page + 1, 0, 0, 0, 0) != (long)(Page + 1) ||
      call6(Write, FD, (U) "X", 1, 0, 0, 0) != 1)
    return 5;
  if (checkedCall(Route, Fcntl, Alias, AddSeals, 9, 0, 0, 0) ||
      call6(Fcntl, FD, GetSeals, 0, 0, 0, 0) != 15 ||
      checkedCall(Route, Fcntl, FD, AddSeals, 16, 0, 0, 0) != -1 ||
      checkedCall(Route, Write, FD, (U) "z", 1, 0, 0, 0) != -1 ||
      checkedCall(Route, Fallocate, FD, 3, Page, Page, 0, 0) != -1)
    return 6;
  unsigned char B[4];
  if (call6(Close, FD, 0, 0, 0, 0, 0) ||
      checkedCall(Route, ReadAt, Alias, (U)B, 4, Page, 0, 0) != 4 ||
      B[0] != 'a' || B[1] != 'X' || B[2] != 'c' || B[3])
    return 7;
  long Other = checkedCall(Route, MemFD, (U) "a/b", 0, 0, 0, 0, 0);
  if (Other != FD || call6(Fcntl, Other, GetSeals, 0, 0, 0, 0) != 1 ||
      checkedCall(Route, Fcntl, Other, AddSeals, 8, 0, 0, 0) != -1 ||
      call6(Stat, Other, (U)T, 0, 0, 0, 0) || T[1] == S[1] || T[6])
    return 8;
  long Last = checkedCall(Route, MemFD, (U) "", 8, 0, 0, 0, 0);
  if (!ExecSeals)
    return Last == -22 ? 0 : 9;
  return Last >= 0 && call6(Fcntl, Last, GetSeals, 0, 0, 0, 0) == 32 &&
                 !checkedCall(Route, Fcntl, Last, AddSeals, 16, 0, 0, 0) &&
                 checkedCall(Route, Write, Last, (U) "X", 1, 0, 0, 0) == -1
             ? 0
             : 10;
}

static long open_how(U Route, long FD, const char *Path, U Flags, U Mode,
                     U Resolve, U Size, U Extra) {
  U How[4] = {Flags, Mode, Resolve, Extra};
  return checkedCall(Route, 437, FD, (U)Path, (U)How, Size, 0, 0);
}

U resolved_open(U Route, U Strict) {
  enum {
    Path = 010000000,
    Cloexec = 02000000,
    Beneath = 8,
    InRoot = 16,
    Cached = 32,
    NoSymlinks = 4,
    NoMagic = 2,
    NoXDev = 1
  };
  if (checkedCall(Route, 437, -1, 1, 1, 23, 0, 0) != -22 ||
      checkedCall(Route, 437, -1, 1, 1, 65537, 0, 0) != -7 ||
      checkedCall(Route, 437, -1, 1, 1, 24, 0, 0) != -14 ||
      open_how(Route, -1, 0, 0, 0, 0, 32, 1) != -7 ||
      open_how(Route, -1, 0, Path | 1, 0, 0, 24, 0) != -22 ||
      open_how(Route, -1, 0, 0, 1, 0, 24, 0) != -22 ||
      open_how(Route, -1, 0, 0, 0, InRoot | Beneath, 24, 0) != -22 ||
      open_how(Route, -1, 0, 1UL << 36, 0, 0, 24, 0) != -22 ||
      open_how(Route, -1, 0, 0100, 0600, Cached, 24, 0) != -11)
    return 1;
  long Dir =
      open_how(Route, -1, "/fixture", Path | Directory, 0, NoSymlinks, 32, 0);
  if (Dir < 0 || open_how(Route, Dir, "/data", 0, 0, Beneath, 24, 0) != -18 ||
      open_how(Route, Dir, "../data", 0, 0, Beneath, 24, 0) != -18 ||
      open_how(Route, Dir, "unknown/../data", 0, 0, Beneath, 24, 0) != -2 ||
      open_how(Route, Dir, "data/..", 0, 0, InRoot, 24, 0) != -20 ||
      open_how(Route, Dir, "unknown", 0, 0, Cached, 24, 0) != -11 ||
      open_how(Route, Dir, "link", 0, 0, NoSymlinks, 24, 0) != -40 ||
      open_how(Route, Dir, "link/", NoFollow, 0, NoSymlinks, 24, 0) != -40)
    return 2;
  long FD = open_how(Route, Dir, "link", Cloexec, 0, NoMagic | Beneath | NoXDev,
                     24, 0);
  long Other = open_how(Route, Dir, "/.././data", 0, 0, InRoot, 25, 0);
  long Link =
      open_how(Route, Dir, "link", Path | NoFollow, 0, NoSymlinks, 24, 0);
  if (FD < 0 || Other < 0 || Link < 0 || call6(Fcntl, FD, 1, 0, 0, 0, 0) != 1 ||
      call6(Fcntl, Link, 3, 0, 0, 0, 0) != (Path | NoFollow) ||
      call6(Fcntl, Other, 3, 0, 0, 0, 0) != LargeFile)
    return 3;
  unsigned char A = 0, B = 0;
  if (call6(ReadAt, FD, (U)&A, 1, 1, 0, 0) != 1 ||
      call6(ReadAt, Other, (U)&B, 1, 1, 0, 0) != 1 || A != 255 || B != A)
    return 4;
  long Masked = open_how(Route, Dir, "data", 1UL << 26, 0, 0, 24, 0);
  if (Strict ? Masked != -22 : Masked < 0)
    return 5;
  return 0;
}

U ordinary_open(U Route) {
  enum {
    Nonblock = 04000,
    NoCTTY = 0400,
    Cloexec = 02000000,
    Create = 0100,
    Exclusive = 0200
  };
  long Dir = open_path(Route, -100, "/fixture",
                       Directory | Nonblock | NoFollow | NoCTTY | Cloexec);
  if (Dir < 0 ||
      call6(Fcntl, Dir, 3, 0, 0, 0, 0) !=
          (Directory | Nonblock | NoFollow | LargeFile) ||
      call6(Fcntl, Dir, 1, 0, 0, 0, 0) != 1)
    return 1;
  if (open_path(Route, Dir, "link", NoFollow | Nonblock) != -40 ||
      open_path(Route, Dir, "link", NoFollow | Directory) != -20 ||
      open_path(Route, Dir, "link", NoFollow | Create | Exclusive) != -17 ||
      open_path(Route, Dir, "link", NoFollow | Create) != -40)
    return 2;
  if (open_path(Route, Dir, "./data", Directory | Nonblock) != -20 ||
      open_path(Route, Dir, "missing", NoFollow | NoCTTY | Nonblock) != -2)
    return 3;
  long File =
      open_path(Route, Dir, "data", NoFollow | NoCTTY | Nonblock | Cloexec);
  if (File < 0 ||
      call6(Fcntl, File, 3, 0, 0, 0, 0) != (Nonblock | NoFollow | LargeFile))
    return 4;
  long Alias = call6(Dup, File, 0, 0, 0, 0, 0);
  if (Alias < 0 || call6(Fcntl, Alias, 1, 0, 0, 0, 0) ||
      call6(Fcntl, Alias, 4, 0, 0, 0, 0) ||
      call6(Fcntl, File, 3, 0, 0, 0, 0) != (NoFollow | LargeFile))
    return 5;
  unsigned char Buf = 0;
  return call6(ReadAt, Alias, (U)&Buf, 1, 5, 0, 0) == 1 && Buf == 0x5a ? 0 : 6;
}

U path_only(U Route) {
  enum { Path = 010000000, Cloexec = 02000000, GetFlags = 3 };
  long Dir =
      open_path(Route, -100, "/fixture", Path | Directory | Cloexec | 0100);
  if (Dir < 0 ||
      call6(Fcntl, Dir, GetFlags, 0, 0, 0, 0) != (Path | Directory) ||
      call6(Fcntl, Dir, 1, 0, 0, 0, 0) != 1)
    return 1;
  long Alias = call6(Dup, Dir, 0, 0, 0, 0, 0);
  if (Alias < 0 || call6(Close, Dir, 0, 0, 0, 0, 0) ||
      call6(Fcntl, Alias, 1, 0, 0, 0, 0) ||
      call6(Getdents, Alias, 0, 64, 0, 0, 0) != -9)
    return 2;
  long File = open_path(Route, Alias, "data", Path | NoFollow | 01002);
  U Status[18];
  if (File < 0 ||
      call6(Fcntl, File, GetFlags, 0, 0, 0, 0) != (Path | NoFollow) ||
      call6(Fcntl, File, 4, 02000, 0, 0, 0) != -9 ||
      call6(Stat, File, (U)Status, 0, 0, 0, 0) || Status[1] != 42 ||
      Status[6] != 6 || call6(ReadAt, File, (U)Status, 1, 0, 0, 0) != -9 ||
      call6(Seek, File, 0, 0, 0, 0, 0) != -9 ||
      call6(Write, File, (U)Status, 1, 0, 0, 0) != -9)
    return 3;
  if (open_path(Route, File, ".", Path) != -20 ||
      open_path(Route, Alias, "data", Path | Directory) != -20 ||
      open_path(Route, Alias, "absent", Path | 0100) != -2)
    return 4;
  long Link = open_path(Route, Alias, "link", Path | NoFollow);
  char Buf[5] = {0, 0, 0, 0, '!'};
  if (Link < 0 ||
      checkedCall(Route, ReadlinkAt, Link, (U) "", (U)Buf, sizeof(Buf), 0, 0) !=
          4 ||
      Buf[0] != 'd' || Buf[1] != 'a' || Buf[2] != 't' || Buf[3] != 'a' ||
      Buf[4] != '!' ||
      checkedCall(Route, ReadlinkAt, File, (U) "", (U)Buf, 1, 0, 0) != -2)
    return 5;
  long Reader = open_path(Route, Alias, "./data", 0);
  if (Reader < 0 || call6(ReadAt, Reader, (U)Buf, 1, 5, 0, 0) != 1 ||
      Buf[0] != 0x5a)
    return 6;
  return 0;
}

U allocate_extents(U Route) {
  enum { Keep = 1, Punch = 3, Data = 3, Hole = 4 };
  const U Path = (U) "/fixture/data";
  long Reader = call6(OpenAt, -100, Path, 0, 0, 0, 0);
  long FD = call6(OpenAt, -100, Path, 2, 0, 0, 0);
  long Alias = call6(Dup, FD, 0, 0, 0, 0, 0);
  U Status[18];
  unsigned char Buf[6];
  if (Reader < 0 || FD < 0 || Alias < 0 ||
      call6(Seek, FD, 51, 0, 0, 0, 0) != 51 ||
      allocate(Route, Alias, Keep, 8191, 2) ||
      call6(Stat, Reader, (U)Status, 0, 0, 0, 0) || Status[6] != 6 ||
      Status[8] != 24)
    return 1;
  if (allocate(Route, FD, 0, 12288, 4096) ||
      call6(Stat, Reader, (U)Status, 0, 0, 0, 0) || Status[6] != 16384 ||
      Status[8] != 32 || call6(Seek, Reader, 4096, Data, 0, 0, 0) != -6)
    return 2;
  if (allocate(Route, FD, Keep, 8192, 1) ||
      call6(Seek, Reader, 4096, Data, 0, 0, 0) != 8192 ||
      call6(Seek, Reader, 8192, Hole, 0, 0, 0) != 12288)
    return 3;
  if (allocate(Route, Alias, Punch, 1, 2) ||
      call6(ReadAt, Reader, (U)Buf, 6, 0, 0, 0) != 6 || Buf[0] != 0 || Buf[1] ||
      Buf[2] || Buf[3] != 10 || Buf[4] != 128 || Buf[5] != 0x5a)
    return 4;
  if (allocate(Route, FD, Punch, 4095, 8194) ||
      call6(Stat, Reader, (U)Status, 0, 0, 0, 0) || Status[6] != 16384 ||
      Status[8] != 16 || call6(Seek, Reader, 4096, Data, 0, 0, 0) != -6 ||
      call6(Seek, Alias, 0, 1, 0, 0, 0) != 51)
    return 5;
  if (allocate(Route, -1, 0, -1, 0) != -9 ||
      allocate(Route, Reader, 0, 0, 4096) != -9 ||
      allocate(Route, FD, 0, -1, 1) != -22 ||
      allocate(Route, FD, 0, 0, 0) != -22 ||
      allocate(Route, FD, 2, 0, 1) != -95 ||
      allocate(Route, FD, 16, 0, 1) != -95 ||
      allocate(Route, FD, Keep, 0x7fffffffffffffffL, 2) != -27)
    return 6;
  return 0;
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

static long send_bytes(U Route, int Out, int In, long *Offset, U Count) {
#ifdef __ANDROID__
  if (Route >= 2) {
    extern int *__errno(void);
    extern long sendfile(int, int, long *, U), sendfile64(int, int, long *, U);
    *__errno() = 74;
    long R = Route == 2 ? sendfile(Out, In, Offset, Count)
                        : sendfile64(Out, In, Offset, Count);
    if (R == -1)
      return -*__errno();
    return *__errno() == 74 ? R : -4096;
  }
#endif
  return checkedCall(Route, Sendfile, Out, In, (U)Offset, Count, 0, 0);
}

U file_transfer(U Route) {
  const U A = (U) "/fixture/data", B = (U) "/fixture/moved";
  long From = 1, To = 5;
  if (call6(OpenAt, -100, A, 2, 0, 0, 0) != 3 ||
      call6(OpenAt, -100, B, 2, 0, 0, 0) != 4 ||
      call6(Dup, 3, 0, 0, 0, 0, 0) != 5 ||
      call6(OpenAt, -100, B, 1 | 02000, 0, 0, 0) != 6 ||
      call6(OpenAt, -100, B, 0, 0, 0, 0) != 7)
    return 1;
  if (checkedCall(Route, CopyRange, 3, (U)&From, 4, (U)&To, 9, 0) != 5 ||
      From != 6 || To != 10 || call6(Seek, 5, 0, 1, 0, 0, 0) ||
      call6(Seek, 4, 0, 1, 0, 0, 0) || send_bytes(Route, 4, 3, &From, 1) ||
      From != 6)
    return 2;
  From = 2;
  if (send_bytes(Route, 4, 5, &From, 2) != 2 || From != 4 ||
      send_bytes(Route, 4, 3, 0, 2) != 2 ||
      checkedCall(Route, CopyRange, 5, 0, 4, 0, 2, 0) != 2 ||
      call6(Seek, 3, 0, 1, 0, 0, 0) != 4 || call6(Seek, 4, 0, 1, 0, 0, 0) != 6)
    return 3;
  From = 8;
  if (checkedCall(Route, CopyRange, 4, (U)&From, 4, (U)&To, 4, 0) != 2 ||
      From != 10 || To != 12)
    return 4;
  From = 1;
  To = 2;
  if (checkedCall(Route, CopyRange, 3, (U)&From, 5, (U)&To, 2, 0) != -22 ||
      checkedCall(Route, CopyRange, 3, (U)&From, 4, (U)&To, 1, 1) != -22 ||
      checkedCall(Route, CopyRange, 3, (U)&From, 6, (U)&To, 1, 0) != -9 ||
      checkedCall(Route, CopyRange, 3, 0, 7, 0, 1, 0) != -9 ||
      send_bytes(Route, 6, 3, &From, 1) != -22 ||
      send_bytes(Route, 7, 3, &From, 1) != -9 || From != 1 || To != 2)
    return 5;
  unsigned char Buf[16];
  const unsigned char Expected[] = {0x41, 10, 0,   255,  0x41, 10,
                                    0x41, 10, 128, 0x5a, 128,  0x5a};
  if (call6(ReadAt, 7, (U)Buf, sizeof(Buf), 0, 0, 0) != sizeof(Expected))
    return 6;
  for (U I = 0; I < sizeof(Expected); ++I)
    if (Buf[I] != Expected[I])
      return 7;
  return 0;
}

U sync_modes(U Route) {
  enum {
    Data = 010000,
    FullBit = 04000000,
    Sync = FullBit | Data,
    Path = 010000000,
    Append = 02000,
    GetFL = 3,
    SetFL = 4
  };
  const char *Name = "/fixture/truncate";
  long Dir = open_path(Route, -100, "/fixture", Directory | Data);
  long File = open_path(Route, Dir, "truncate", 2 | FullBit);
  long Reader = open_path(Route, -100, Name, Data);
  long Alias = call6(Dup, File, 0, 0, 0, 0, 0);
  if (Dir < 0 || File < 0 || Reader < 0 || Alias < 0 ||
      call6(Fcntl, Dir, GetFL, 0, 0, 0, 0) != (Directory | Data | LargeFile) ||
      call6(Fcntl, File, GetFL, 0, 0, 0, 0) != (2 | Sync | LargeFile) ||
      call6(Fcntl, Reader, GetFL, 0, 0, 0, 0) != (Data | LargeFile))
    return 1;
  if (call6(Fcntl, File, SetFL, Append, 0, 0, 0) ||
      call6(Fcntl, Alias, GetFL, 0, 0, 0, 0) !=
          (2 | Sync | LargeFile | Append) ||
      call6(Fcntl, Reader, SetFL, Sync, 0, 0, 0) ||
      call6(Fcntl, Reader, GetFL, 0, 0, 0, 0) != (Data | LargeFile))
    return 2;
  long Other = open_how(Route, Dir, "truncate", 2 | Sync, 0, 0, 24, 0);
  long Only = open_path(Route, -100, Name, Path | Sync);
  if (Other < 0 ||
      call6(Fcntl, Other, GetFL, 0, 0, 0, 0) != (2 | Sync | LargeFile) ||
      Only < 0 || call6(Fcntl, Only, GetFL, 0, 0, 0, 0) != Path ||
      open_how(Route, Dir, "truncate", Path | Sync, 0, 0, 24, 0) != -22)
    return 3;
  U In[] = {(U) "D", 1, (U) "S", 1};
  if (checkedCall(Route, WriteV2, Alias, (U)In, 2, -1, 0, 2) != 2 ||
      call6(Seek, File, 0, 1, 0, 0, 0) != 5 ||
      checkedCall(Route, WriteV2, Other, (U)In, 1, 0, 0, 4 | 16) != 1 ||
      call6(Seek, Other, 0, 1, 0, 0, 0) != 0)
    return 4;
  char B[6];
  U Out[] = {(U)B, sizeof(B)};
  if (checkedCall(Route, ReadV2, Reader, (U)Out, 1, 0, 0, 6) != 6 ||
      B[0] != 'a' || B[1] != 'b' || B[2] != 'c' || B[3] != 'D' || B[4] != 'S' ||
      B[5] != 'D' ||
      call6(Fcntl, Other, GetFL, 0, 0, 0, 0) != (2 | Sync | LargeFile) ||
      call6(Fcntl, Reader, GetFL, 0, 0, 0, 0) != (Data | LargeFile))
    return 5;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  U Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  U Status = Mode == 'q'
                 ? creation_query(0, Stack[0] > 2 && *(char *)Stack[3] == '1')
             : Mode == 'f'                ? sync_io(0)
             : Mode == 'd'                ? sync_modes(0)
             : Mode == 's'                ? seek_extents(0)
             : Mode == 'p'                ? path_only(0)
             : Mode == 'h' || Mode == 'H' ? resolved_open(0, Mode == 'H')
             : Mode == 'o'                ? ordinary_open(0)
             : Mode == 'm' || Mode == 'M' ? memfd_data(0, Mode == 'M')
             : Mode == 'a'                ? allocate_extents(0)
             : Mode == 'u'                ? unlink_open(0)
             : Mode == 'r'                ? rename_replace(0)
             : Mode == 'c'                ? file_transfer(0)
                                          : truncate_io(0);
  call6(Exit, Status, 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
