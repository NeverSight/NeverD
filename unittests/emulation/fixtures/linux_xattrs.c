//===- linux_xattrs.c - LP64 extended attribute queries -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum { Get = 191, List = 194, OpenAt = 257, Read = 0, Close = 3, Exit = 60 };
#else
enum { Get = 8, List = 11, OpenAt = 56, Read = 63, Close = 57, Exit = 93 };
#endif

static long query(U Route, U Nr, U Target, U Name, U Buffer, U Size) {
#ifdef __ANDROID__
  extern int *__errno(void);
  extern long getxattr(const char *, const char *, void *, U);
  extern long lgetxattr(const char *, const char *, void *, U);
  extern long fgetxattr(int, const char *, void *, U);
  extern long listxattr(const char *, char *, U);
  extern long llistxattr(const char *, char *, U);
  extern long flistxattr(int, char *, U);
  if (Route == 2) {
    *__errno() = 73;
    long R;
    if (Nr == Get)
      R = getxattr((const char *)Target, (const char *)Name, (void *)Buffer,
                   Size);
    else if (Nr == Get + 1)
      R = lgetxattr((const char *)Target, (const char *)Name, (void *)Buffer,
                    Size);
    else if (Nr == Get + 2)
      R = fgetxattr(Target, (const char *)Name, (void *)Buffer, Size);
    else if (Nr == List)
      R = listxattr((const char *)Target, (char *)Buffer, Size);
    else if (Nr == List + 1)
      R = llistxattr((const char *)Target, (char *)Buffer, Size);
    else
      R = flistxattr(Target, (char *)Buffer, Size);
    if (R == -1)
      return -*__errno();
    return *__errno() == 73 ? R : -4096;
  }
#endif
  if (Nr >= List)
    return checkedCall(Route, Nr, Target, Buffer, Size, 0, 0, 0);
  return checkedCall(Route, Nr, Target, Name, Buffer, Size, 0, 0);
}

U xattr_queries(U Route, U Mode) {
  const U Path = (U) "/fixture/attrs", Kind = (U) "user.kind";
  static const char Expected[] = "user.kind\0user.hidden";
  volatile unsigned char B[32];
  if (Mode == 'u')
    return query(Route, Get, Path, (U) "user.hidden", (U)B, sizeof(B));
  if (Mode == 'l')
    return query(Route, List, Path, 0, 1, 32);
  if (Mode == 'e')
    return query(Route, List, Path, 0, 1, 32) != -95;
  if (Mode != 'q')
    return 99;
  long FD = call6(OpenAt, -100UL, Path, 0, 0, 0, 0);
  if (FD < 0 || call6(Read, FD, (U)B, 1, 0, 0, 0) != 1 || B[0] != 'a')
    return 1;
  for (U I = 0; I < 3; ++I) {
    U Target = I == 2 ? (U)FD | (1UL << 40) : Path;
    B[0] = B[3] = 0x79;
    if (query(Route, Get + I, Target, Kind, 1, 0) != 3 ||
        query(Route, Get + I, Target, Kind, (U)B, 2) != -34 || B[0] != 0x79 ||
        query(Route, Get + I, Target, Kind, (U)B, 3) != 3 || B[0] != 'A' ||
        B[1] || B[2] != 255 || B[3] != 0x79)
      return 2;
    if (query(Route, Get + I, Target, (U) "user.empty", 1, 8) ||
        query(Route, Get + I, Target, (U) "user.missing", 1, 8) != -61 ||
        query(Route, Get + I, Target, Kind, 1, 3) != -14)
      return 3;
    B[0] = B[sizeof(Expected)] = 0x5f;
    if (query(Route, List + I, Target, 0, 1, 0) != sizeof(Expected) ||
        query(Route, List + I, Target, 0, (U)B, sizeof(Expected) - 1) != -34 ||
        B[0] != 0x5f ||
        query(Route, List + I, Target, 0, 1, sizeof(B)) != -14 ||
        query(Route, List + I, Target, 0, (U)B, sizeof(B)) !=
            sizeof(Expected) ||
        B[sizeof(Expected)] != 0x5f)
      return 4;
    for (U J = 0; J < sizeof(Expected); ++J)
      if (B[J] != Expected[J])
        return 5;
  }
  if (query(Route, List, (U) "/fixture/absent", 0, 1, 4) != -2 ||
      query(Route, List + 1, (U) "/fixture/attrs/sub", 0, 1, 4) != -20 ||
      query(Route, List + 2, -1, 0, 1, 4) != -9)
    return 6;
  if (call6(Read, FD, (U)B, 1, 0, 0, 0) != 1 || B[0] != 'b' ||
      call6(Close, FD, 0, 0, 0, 0, 0) ||
      query(Route, Get + 2, FD, Kind, 1, 3) != -9)
    return 7;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  U Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  call6(Exit, xattr_queries(0, Mode), 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
