//===- linux_statx.c - LP64 status layouts and descriptor queries --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum {
  OpenAt = 257,
  Close = 3,
  Fstat = 5,
  FstatAt = 262,
  Statx = 332,
  Exit = 60
};
#else
enum {
  OpenAt = 56,
  Close = 57,
  Fstat = 80,
  FstatAt = 79,
  Statx = 291,
  Exit = 93
};
#endif
enum { FaccessAt2 = 439, Empty = 0x1000, Basic = 0x7ff };

// Compare every byte, including unused timestamps and reserved fields.
// This is the independent observation from LinuxFileTestMetadata.h.
static const U expected[32] = {
    [0] = 0x4000000007ffUL, [2] = 0x8765432189abcdefUL,
    [3] = 0x81a4fedcba98UL, [4] = 0xfedcba9876543210UL,
    [6] = 0x1234567890UL,   [8] = 0x8000000000000001UL,
    [9] = 123456789,        [12] = 0x7fffffffffffffffUL,
    [13] = 999999999,       [14] = 4294967297UL,
    [15] = 987654321,       [17] = 0xfe134000002cdUL,
};

U statx_queries(U Bionic, U NullFD, U HostPath) {
  U Name = HostPath ? HostPath : (U) "/fixture/data";
  long fd = call6(OpenAt, -100, Name, 0, 0, 0, 0);
  if (fd < 0)
    return 1;
  U native[18], storage[34], *out = storage + 1;
  for (int i = 0; i < 34; ++i)
    storage[i] = ~0UL;
  if (checkedCall(Bionic, Statx, -100, Name, 0x4900, 0x1fff, (U)out, 0) ||
      call6(Fstat, fd, (U)native, 0, 0, 0, 0))
    return 2;
  if (storage[0] != ~0UL || storage[33] != ~0UL || (out[0] & Basic) != Basic ||
      out[4] != native[1] || out[5] != native[6])
    return 3;
  if (!HostPath)
    for (int i = 0; i < 32; ++i)
      if (out[i] != expected[i])
        return 32 + i;
  if (checkedCall(Bionic, FaccessAt2, -100, Name, 0, 0x300, 0, 0) ||
      checkedCall(Bionic, FaccessAt2, fd, (U) "", 0, Empty, 0, 0))
    return 4;
  if (checkedCall(Bionic, FaccessAt2, fd, Name, 8, 0, 0, 0) != -22 ||
      checkedCall(Bionic, FaccessAt2, fd, Name, 0, 0x4000, 0, 0) != -22)
    return 5;
  if (checkedCall(Bionic, Statx, fd, (U) "", Empty, 0, (U)out, 0) ||
      out[4] != native[1] || out[5] != native[6])
    return 6;
  if (checkedCall(Bionic, Statx, fd, 0, Empty, Basic, (U)out, 0) !=
      (NullFD ? 0 : -14))
    return 7;
  if (!HostPath && checkedCall(Bionic, Statx, fd, 0, Empty | 0x100, Basic,
                               (U)out, 0) != (NullFD == 2 ? 0 : -14))
    return 11;
  if (checkedCall(Bionic, FstatAt, fd, 0, (U)out, Empty, 0, 0) !=
          (NullFD ? 0 : -14) ||
      (NullFD && (out[1] != native[1] || out[6] != native[6])))
    return 12;
  if (!HostPath) {
    // The 6.12 statx fast path strips AT_NO_AUTOMOUNT, while newfstatat
    // only accepts an exact AT_EMPTY_PATH before reading the user string.
    if (checkedCall(Bionic, Statx, fd, 0, Empty | 0x4800, Basic, (U)out, 0) !=
            (NullFD ? 0 : -14) ||
        checkedCall(Bionic, FstatAt, fd, 0, (U)out, Empty | 0x800, 0, 0) !=
            (NullFD == 2 ? 0 : -14) ||
        checkedCall(Bionic, FstatAt, fd, 0, (U)out, Empty | 0x100, 0, 0) !=
            (NullFD == 2 ? 0 : -14) ||
        checkedCall(Bionic, FaccessAt2, fd, 0, 0, Empty, 0, 0) != -14)
      return 13;
  }
  out[0] = 91;
  if (checkedCall(Bionic, Statx, fd, Name, 0, 0x80000000, (U)out, 0) != -22 ||
      checkedCall(Bionic, Statx, fd, Name, 0x6000, Basic, (U)out, 0) != -22 ||
      checkedCall(Bionic, Statx, fd, (U) "", 0, Basic, (U)out, 0) != -2 ||
      checkedCall(Bionic, Statx, fd, Name, 0, Basic, 1, 0) != -14 ||
      out[0] != 91)
    return 8;
#if defined(__x86_64__)
  for (int nr = 4; nr <= 6; nr += 2)
    if (call6(nr, Name, (U)out, 0, 0, 0, 0) || out[1] != native[1] ||
        out[6] != native[6])
      return 9;
#endif
  if (call6(Close, fd, 0, 0, 0, 0, 0) ||
      checkedCall(Bionic, Statx, fd, (U) "", Empty, Basic, (U)out, 0) != -9 ||
      checkedCall(Bionic, FaccessAt2, fd, (U) "", 0, Empty, 0, 0) != -9)
    return 10;
  return 0;
}

#ifndef __ANDROID__
void process_main(U *Stack) {
  char Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  U HostPath = Stack[0] > 2 && Mode == 'h' ? Stack[3] : 0;
  U NullFD = Mode == 'o' ? 0 : Mode == 'f' ? 2 : 1;
  call6(Exit, statx_queries(0, NullFD, HostPath), 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
