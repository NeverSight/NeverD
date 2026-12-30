//===- linux_pidfd.c - Independent process-descriptor workloads ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long U64;
extern U64 linux_service(U64, U64, U64, U64);
#if defined(__aarch64__)
enum {
  Mmap = 222,
  Mprotect = 226,
  Munmap = 215,
  ClockGetTime = 113,
  ClockGetRes = 114,
  Nanosleep = 101,
  PPoll = 73,
  Fcntl = 25,
  Pending = 136,
  GetPID = 172,
  OpenAt = 56,
  Close = 57,
  Read = 63,
  ReadV = 65,
  Write = 64,
  WriteV = 66,
  Seek = 62,
  Exit = 93
};
#else
enum {
  Mmap = 9,
  Mprotect = 10,
  Munmap = 11,
  ClockGetTime = 228,
  ClockGetRes = 229,
  Nanosleep = 35,
  PPoll = 271,
  Fcntl = 72,
  Pending = 127,
  GetPID = 39,
  OpenAt = 257,
  Close = 3,
  Read = 0,
  ReadV = 19,
  Write = 1,
  WriteV = 20,
  Seek = 8,
  Exit = 60
};
#endif
// The metadata ordering case needs all six anonymous-mmap arguments.
static U64 call6(U64 number, U64 a0, U64 a1, U64 a2, U64 a3, U64 a4, U64 a5) {
#if defined(__aarch64__)
  register U64 x0 __asm__("x0") = a0;
  register U64 x1 __asm__("x1") = a1;
  register U64 x2 __asm__("x2") = a2;
  register U64 x3 __asm__("x3") = a3;
  register U64 x4 __asm__("x4") = a4;
  register U64 x5 __asm__("x5") = a5;
  register U64 x8 __asm__("x8") = number;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                   : "memory", "cc");
  return x0;
#else
  register U64 r10 __asm__("r10") = a3;
  register U64 r8 __asm__("r8") = a4;
  register U64 r9 __asm__("r9") = a5;
  U64 result;
  __asm__ volatile("syscall"
                   : "=a"(result)
                   : "a"(number), "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8),
                     "r"(r9)
                   : "rcx", "r11", "memory", "cc");
  return result;
#endif
}
typedef struct {
  const void *base;
  U64 length;
} Vector;
#if defined(__aarch64__)
static const U64 UserLimit = 0x0001000000000000UL;
#else
static const U64 UserLimit = 0x0000800000000000UL;
#endif
static void finish(U64 status) {
  linux_service(Exit, status, 0, 0);
  __builtin_trap();
}
static void require(int condition, unsigned code) {
  if (!condition)
    finish(code);
}
static U64 pidfd(U64 pid, U64 flags) {
  return linux_service(434, pid, flags, 0);
}
static U64 send_signal(U64 fd, U64 sig, U64 flags) {
  return call6(424, fd, sig, 0, flags, 0, 0);
}
static void operations(U64 self, char release) {
  U64 all = (U64)-1;
  U64 fd = pidfd(self, 0x800);
  require(fd == 3, 141);
  require(linux_service(438, all, all, 1) == (U64)-22, 142);
  require(linux_service(438, all, fd, 0) == (U64)-9, 143);
  require(linux_service(438, 1, fd, 0) == (U64)-9, 144);
  require(linux_service(438, fd | (1UL << 32), fd, 1UL << 32) == 4, 145);
  require(linux_service(Fcntl, 4, 1, 0) == 1, 146);
  require(linux_service(Fcntl, 4, 3, 0) == 0x802, 147);
  require(linux_service(438, fd, 0, 0) == (U64)-24, 148);
  require(linux_service(438, fd, 8, 0) == (U64)-9, 149);
  require(send_signal(all, 0, 3) == (U64)-22, 150);
  require(send_signal(0, 0, 0) == (U64)-9, 151);
  require(send_signal(4, 65, 0) == (U64)-22, 152);
  require(send_signal(4, 0, 1UL << 32) == 0, 153);
  require(send_signal(4, 0, 1) == (release == '0' ? (U64)-22 : 0), 154);
  require(send_signal(4, 0, 2) == (release == '0' ? (U64)-22 : 0), 155);
  require(send_signal(-10000, 0, 0) == (release == '0' ? (U64)-9 : 0), 156);
  require(send_signal(-20000, 0, 0) == (release == '1' ? 0 : (U64)-9), 157);
  require(send_signal(-10001, 0, 0) == (release == '2' ? 0 : (U64)-9), 158);
  require(linux_service(438, -10000, 0, 0) == (U64)-9, 159);
  require(linux_service(Close, 3, 0, 0) == 0, 160);
  require(send_signal(3, 10, 0) == (U64)-9, 161);
  U64 pending = all;
  require(linux_service(Pending, (U64)&pending, 8, 0) == 0 && !pending, 162);
  require(send_signal(4, 10UL | (1UL << 32), 0) == 0, 163);
  require(linux_service(Pending, (U64)&pending, 8, 0) == 0 &&
              pending == (1UL << 9),
          164);
}
void process_main(U64 *stack) {
  require(stack[0] == 3, 90);
  const char **arguments = (const char **)(stack + 1);
  char mode = arguments[1][0];
  // Old imports validate the original extent; the newer one-buffer path
  // caps it first. No payload exists here, and the output budget is one byte.
  const Vector capped = {(void *)(UserLimit - 0x7ffff000UL), 0x80000000UL};
  if (mode == 'b') {
    require(linux_service(WriteV, 1, (U64)&capped, 1) == (U64)-14, 50);
    finish(0);
  }
  U64 self = linux_service(GetPID, 0, 0, 0);
  if (mode == 's') {
    operations(self, arguments[2][0]);
    finish(0);
  }
  if (mode == 'x' || mode == 'y' || mode == 'i') {
    U64 fd = pidfd(mode == 'i' ? self : 2000, 0);
    require(fd == 3, 165);
    if (mode == 'x')
      send_signal(fd, 0, 0);
    else if (mode == 'y')
      linux_service(438, fd, 0, 0);
    else
      call6(424, fd, 10, (U64)&self, 0, 0, 0);
    finish(166);
  }
  if (mode == 'o' || mode == 'h' || mode == 'j' || mode == 'k' || mode == 'r') {
    struct time_value {
      long seconds, nanoseconds;
    } timeout, wall;
    timeout.seconds = 0;
    timeout.nanoseconds = 0;
    struct poll_descriptor {
      int fd;
      unsigned short events, revents;
    } entries[5];
    // Freestanding O0 fixtures cannot call an out-of-line aggregate memcpy.
    entries[0].fd = 3;
    entries[0].events = 17;
    entries[0].revents = 0xa5a5;
    entries[1].fd = 4;
    entries[1].events = 0xffff;
    entries[1].revents = 0x5a5a;
    entries[2].fd = -1;
    entries[2].events = 0xf0;
    entries[2].revents = 0xa5a5;
    entries[3].fd = 99;
    entries[3].events = 0;
    entries[3].revents = 0x5a5a;
    entries[4].fd = 99;
    entries[4].events = 0xffff;
    entries[4].revents = 77;
    if (mode == 'h') {
      require(call6(PPoll, 1, 0, (U64)&timeout, 0, 0, 0) == 0, 160);
      finish(0);
    }
    require(pidfd(self, 0) == 3, 103);
    if (mode == 'j') {
      U64 mask = 0;
      call6(PPoll, (U64)entries, 1, (U64)&timeout, (U64)&mask, 8, 0);
      finish(91);
    }
    if (mode == 'k') {
      timeout.nanoseconds = 1;
      require(call6(PPoll, (U64)entries, 1, (U64)&timeout, 0, 0, 0) == 0, 161);
      finish(0);
    }
    if (mode == 'r') {
      require(linux_service(OpenAt, (U64)-100, (U64) "/catalog/input", 0) == 4,
              104);
      require(call6(PPoll, (U64)(entries + 1), 1, (U64)&timeout, 0, 0, 0) == 1,
              162);
      require(entries[1].revents == 0x145, 163);
      finish(0);
    }
    require(pidfd(2000, 0) == 4, 105);
    require(call6(PPoll, (U64)entries, 0x100000005UL, (U64)&timeout, 0, ~0UL,
                  ~0UL) == 2,
            106);
    require(entries[0].fd == 3 && entries[0].events == 17 &&
                entries[0].revents == 0 && entries[1].revents == 0 &&
                entries[2].fd == -1 && entries[2].events == 0xf0 &&
                entries[2].revents == 0 && entries[3].revents == 32 &&
                entries[4].revents == 32,
            107);
    require(call6(PPoll, 1, 6, (U64)&timeout, 0, 0, 0) == (U64)-22, 108);
    require(call6(PPoll, 1, 6, 1, 1, 7, 0) == (U64)-14, 109);
    timeout.seconds = -1;
    require(call6(PPoll, 1, 0, (U64)&timeout, 1, 7, 0) == (U64)-22, 110);
    timeout.seconds = 0;
    timeout.nanoseconds = -1;
    require(call6(PPoll, 1, 0, (U64)&timeout, 0, 0, 0) == (U64)-22, 111);
    timeout.nanoseconds = 1000000000;
    require(call6(PPoll, 1, 0, (U64)&timeout, 0, 0, 0) == (U64)-22, 112);
    timeout.nanoseconds = 0;
    require(call6(PPoll, 1, 0, (U64)&timeout, 1, 7, 0) == (U64)-22, 113);
    require(call6(PPoll, 1, 0, (U64)&timeout, 1, 8, 0) == (U64)-14, 114);
    require(call6(PPoll, 1, 1UL << 32, (U64)&timeout, 0, ~0UL, 0) == 0, 115);
    require(call6(PPoll, ~0UL, 0, (U64)&timeout, 0, 0, 0) == (U64)-14, 116);
    require(linux_service(ClockGetTime, 1, (U64)&wall, 0) == 0 &&
                wall.seconds == 31 && wall.nanoseconds == 0,
            117);
    U64 pages = call6(Mmap, 0, 12288, 3, 0x22, ~0UL, 0);
    require((long)pages >= 0, 118);
    struct poll_descriptor *tail = (void *)(pages + 4096 - 8);
    tail[0] = (struct poll_descriptor){-1, 17, 0xa5a5};
    tail[1] = (struct poll_descriptor){3, 17, 0x5a5a};
    struct time_value *readonly_timeout = (void *)(pages + 8192);
    *readonly_timeout = timeout;
    require(linux_service(Mprotect, pages + 8192, 4096, 1) == 0, 119);
    require(linux_service(Mprotect, pages + 4096, 4096, 1) == 0, 120);
    require(call6(PPoll, (U64)tail, 2, (U64)readonly_timeout, 0, 0, 0) ==
                (U64)-14,
            121);
    require(tail[0].revents == 0 && tail[1].revents == 0x5a5a &&
                tail[0].fd == -1 && tail[0].events == 17 && tail[1].fd == 3 &&
                tail[1].events == 17,
            122);
    require(call6(PPoll, (U64)tail, 1, (U64)readonly_timeout, 0, 0, 0) == 0,
            123);
    tail[0].fd = 1; // Unknown readiness must follow complete metadata import.
    tail[0].revents = 77;
    require(linux_service(Mprotect, pages + 4096, 4096, 0) == 0, 124);
    require(call6(PPoll, (U64)tail, 2, (U64)readonly_timeout, 0, 0, 0) ==
                    (U64)-14 &&
                tail[0].revents == 77,
            125);
    require(linux_service(Munmap, pages, 12288, 0) == 0, 126);
    require(linux_service(Close, 3, 0, 0) == 0, 127);
    require(linux_service(Close, 4, 0, 0) == 0, 128);
    require(call6(PPoll, (U64)entries, 1, (U64)&timeout, 0, 0, 0) == 1 &&
                entries[0].revents == 32,
            129);
    if (arguments[2][0] == '1') {
      require(pidfd(3000, 0x80) == 3, 130);
      require(call6(PPoll, (U64)entries, 1, (U64)&timeout, 0, 0, 0) == 0 &&
                  entries[0].revents == 0,
              131);
    }
    finish(0);
  }
  if (mode == 'a') {
    struct {
      U64 seconds, nanoseconds;
    } value;
    static const int ids[] = {0,  1,     2,     3,     4,     5,      6,     7,
                              8,  9,     11,    -2,    -3,    -4,     -6,    -7,
                              -8, -8002, -8003, -8004, -8006, -16006, -16007};
    for (unsigned i = 0; i != sizeof(ids) / sizeof(ids[0]); ++i) {
      const int id = ids[i];
      const U64 encoded = 0x8765432100000000UL | (unsigned)id;
      const U64 expected = id == 5 || id == 6             ? 3333333
                           : id < 0 && (id & 3) != 2      ? 3333334
                           : id == 2 || id == 3 || id < 0 ? 1
                                                          : 700;
      value.seconds = ~0UL;
      value.nanoseconds = ~0UL;
      require(linux_service(ClockGetRes, encoded, 0, 0) == 0, 131 + i);
      require(linux_service(ClockGetRes, encoded, (U64)&value, 0) == 0 &&
                  !value.seconds && value.nanoseconds == expected,
              155 + i);
    }
    require(linux_service(ClockGetRes, 10, 1, 0) == (U64)-22, 180);
    require(linux_service(ClockGetRes, 1, 1, 0) == (U64)-14, 181);
    require(linux_service(ClockGetRes, (U64)-1, 0, 0) == (U64)-22, 182);
    require(linux_service(ClockGetRes, (U64)-24006, 0, 0) == (U64)-22, 183);
    require(linux_service(ClockGetRes, (U64)-16002, 1, 0) == (U64)-22, 184);
    require(linux_service(ClockGetTime, (U64)-16002, 1, 0) == (U64)-22, 185);
    require(linux_service(ClockGetTime, (U64)-8004, (U64)&value, 0) == 0 &&
                value.seconds == 12 && value.nanoseconds == 13,
            186);
    require(linux_service(ClockGetTime, (U64)-3, (U64)&value, 0) == 0 &&
                value.seconds == 14 && value.nanoseconds == 15,
            187);
    require(linux_service(ClockGetTime, 3, (U64)&value, 0) == 0 &&
                value.seconds == 16 && value.nanoseconds == 17,
            188);
    finish(0);
  }
  if (mode == 'q' || mode == 'z' || mode == 'w') {
    U64 id = mode == 'q' ? (U64)-16006 : mode == 'z' ? (U64)-29 : (U64)-2;
    linux_service(ClockGetTime, id, ~0UL, 0);
    finish(91);
  }
  if (mode == 'p') {
    struct time_value {
      U64 seconds, nanoseconds;
    } value = {0xa5, 0x5a};
    const U64 aliases[] = {2, (U64)-6, (U64)-8006};
    for (unsigned i = 0; i < 3; ++i) {
      require(linux_service(ClockGetTime, aliases[i], (U64)&value, 0) == 0, 80);
      require(value.seconds == 3 && value.nanoseconds == 4, 81);
    }
    require(linux_service(ClockGetTime, 0x12345678ffffc17aUL, (U64)&value, 0) ==
                0,
            82);
    require(value.seconds == 7 && value.nanoseconds == 9, 83);
    require(linux_service(ClockGetTime, (U64)-16007, (U64)&value, 0) == 0, 84);
    require(value.seconds == 8 && value.nanoseconds == 10, 85);
    require(linux_service(ClockGetTime, (U64)-16008, (U64)&value, 0) == 0, 86);
    require(value.seconds == 9 && value.nanoseconds == 11, 87);
    const U64 own[] = {(U64)-8, (U64)-8008, (U64)-7, (U64)-8007};
    for (unsigned i = 0; i < 4; ++i) {
      require(linux_service(ClockGetTime, own[i], (U64)&value, 0) == 0, 88);
      require(value.seconds == (i < 2 ? 13 : 16) &&
                  value.nanoseconds == (i < 2 ? 15 : 17),
              89);
    }
    require(linux_service(ClockGetTime, (U64)-16014, ~0UL, 0) == (U64)-22, 92);
    require(linux_service(ClockGetTime, (U64)-24006, ~0UL, 0) == (U64)-22, 93);
    require(linux_service(ClockGetTime, (U64)-1, ~0UL, 0) == (U64)-22, 94);
    require(linux_service(ClockGetTime, (U64)-16006, ~0UL, 0) == (U64)-14, 95);
    const struct time_value duration = {0, 2};
    require(linux_service(Nanosleep, (U64)&duration, 0, 0) == 0, 96);
    require(linux_service(ClockGetTime, 1, (U64)&value, 0) == 0, 97);
    require(value.seconds == 11 && value.nanoseconds == 1, 98);
    require(linux_service(ClockGetTime, (U64)-6, (U64)&value, 0) == 0, 99);
    require(value.seconds == 3 && value.nanoseconds == 4, 100);
    require(linux_service(ClockGetTime, (U64)-16006, (U64)&value, 0) == 0, 101);
    require(value.seconds == 7 && value.nanoseconds == 9, 102);
    finish(0);
  }
  if (mode == 'e') {
    require(pidfd(2000, 0) == (U64)-3, 61);
    require(pidfd(self, 0) == 3, 62);
    require(linux_service(Close, 3, 0, 0) == 0, 63);
    finish(0);
  }
  if (mode == 'c') {
    unsigned truth = arguments[2][0] - '0';
    U64 nonleader_error = (truth & 2) ? (U64)-2 : (U64)-22;
    require(pidfd(2000UL | (1UL << 32), 0x800UL | (1UL << 32)) == 3, 64);
    require(pidfd(2001, 0) == (U64)-3, 65);
    require(pidfd(2001, 1) == (U64)-22, 66);
    require(pidfd(3000, 0) == nonleader_error, 67);
    U64 thread = pidfd(3000, 0x80);
    if (truth & 1) {
      require(thread == 4, 68);
      require(linux_service(Close, thread, 0, 0) == 0, 69);
    } else
      require(thread == (U64)-22, 70);
    require(pidfd(self, 0) == 4, 71);
    require(pidfd(2001, 0) == (U64)-3, 72);
    require(pidfd(3000, 0) == nonleader_error, 73);
    require(pidfd(2000, 0) == (U64)-24, 74);
    require(pidfd(2000, 1) == (U64)-22, 75);
    require(linux_service(Close, 3, 0, 0) == 0, 76);
    require(pidfd(2000, 0) == 3, 77);
    require(linux_service(Close, 3, 0, 0) == 0, 78);
    require(linux_service(Close, 4, 0, 0) == 0, 79);
    finish(0);
  }
  if (mode == 'v') {
    int single_buffer = (arguments[2][0] - '0') & 1;
    int mode_first = (arguments[2][0] - '0') & 2;
    U64 fd = pidfd(self, 0);
    require(fd == 3, 51);
    U64 region = call6(Mmap, 0, 8192, 3, 0x22, ~0UL, 0);
    require(region && region < UserLimit, 52);
    Vector *tail = (Vector *)(region + 4096 - sizeof(Vector));
    tail->base = (void *)1;
    tail->length = ~0UL;
    require(linux_service(Mprotect, region + 4096, 4096, 0) == 0, 53);
    U64 expected = single_buffer ? (U64)-22 : (U64)-14;
    require(linux_service(WriteV, fd, (U64)tail, 2) == expected, 54);
    require(linux_service(WriteV, 1, (U64)tail, 2) == expected, 55);
    require(linux_service(WriteV, 2, (U64)tail, 2) == expected, 56);
    require(linux_service(WriteV, fd, (U64)&capped, 1) == expected, 57);
    const Vector multiple[] = {capped, {(void *)1, 0}};
    require(linux_service(WriteV, fd, (U64)multiple, 2) ==
                (mode_first ? (U64)-22 : (U64)-14),
            58);
    require(linux_service(ReadV, fd, (U64)multiple, 2) ==
                (mode_first ? (U64)-22 : (U64)-14),
            164);
    require(linux_service(ReadV, fd, (U64)tail, 2) == expected, 165);
    require(linux_service(ReadV, 1, (U64)multiple, 2) ==
                (mode_first ? (U64)-9 : (U64)-14),
            166);
    require(linux_service(ReadV, 100, (U64)multiple, 2) == (U64)-9, 167);
    require(linux_service(Close, fd, 0, 0) == 0, 59);
    require(linux_service(Munmap, region, 8192, 0) == 0, 60);
    finish(0);
  }
  if (mode == 'u') {
    pidfd(2000, 0);
    finish(91);
  }
  if (mode == 'm') {
    pidfd(self, 0);
    finish(91);
  }
  if (mode == 't') {
    U64 r = pidfd(self, 0x880);
    if (arguments[2][0] == '1') {
      require(r == 3, 1);
      require(linux_service(Close, r, 0, 0) == 0, 2);
    } else
      require(r == (U64)-22, 3);
    finish(0);
  }
  require(pidfd(0, 0) == (U64)-22, 4);
  require(pidfd(~0UL, 0) == (U64)-22, 5);
  require(pidfd(0x80000000UL, 0) == (U64)-22, 6);
  require(pidfd(2000, 1) == (U64)-22, 7);
  if (mode == 'd') {
    require(pidfd(self, 0) == (U64)-24, 8);
    require(linux_service(Close, 0, 0, 0) == 0, 9);
    require(pidfd(self, 0x800) == 0, 10);
    require(linux_service(Close, 0, 0, 0) == 0, 11);
    require(linux_service(Close, 0, 0, 0) == (U64)-9, 12);
    finish(0);
  }
  U64 first = pidfd(self | (1UL << 32), 1UL << 32);
  require(first == 3, 13);
  U64 file = linux_service(OpenAt, (U64)-100, (U64) "/catalog/input", 0);
  require(file == 4, 14);
  unsigned char byte = 0x5a;
  require(linux_service(Read, first, (U64)&byte, 1) == (U64)-22, 15);
  require(byte == 0x5a, 16);
  require(linux_service(Read, first, ~0UL, ~0UL) == (U64)-22, 17);
  require(linux_service(Write, first, ~0UL, 1) == (U64)-22, 18);
  require(linux_service(Seek, first, 0, 0) == (U64)-29, 19);
  require(linux_service(WriteV, first, ~0UL, 0) == (U64)-22, 33);
  U64 bad_array = arguments[2][0] == '1' ? (U64)-22 : (U64)-14;
  require(linux_service(WriteV, first, ~0UL, 1) == bad_array, 34);
  require(linux_service(ReadV, first, ~0UL, 1) == bad_array, 168);
  require(linux_service(ReadV, first, ~0UL, 0) == (U64)-22, 169);
  require(linux_service(WriteV, file, ~0UL, 1) ==
              (arguments[2][0] == '1' ? (U64)-9 : (U64)-14),
          170);
  const struct {
    const void *base;
    U64 length;
  } vector = {&byte, 1};
  require(linux_service(WriteV, first, (U64)&vector, 1) == (U64)-22, 35);
  require(byte == 0x5a, 36);
  const struct {
    const void *base;
    U64 length;
  } invalid_vector = {&byte, ~0UL};
  require(linux_service(WriteV, first, (U64)&invalid_vector, 1) == (U64)-22,
          37);
  const struct {
    const void *base;
    U64 length;
  } invalid_range = {(void *)~0UL, 1};
  require(linux_service(WriteV, first, (U64)&invalid_range, 1) == bad_array,
          38);
  const struct {
    const void *base;
    U64 length;
  } unmapped_payload = {(void *)1, 1};
  require(linux_service(WriteV, first, (U64)&unmapped_payload, 1) == (U64)-22,
          39);
  require(linux_service(WriteV, first, ~0UL, 1025) == (U64)-22, 40);
  require(linux_service(Seek, first, 0, 5) == (U64)-22, 41);
  require(pidfd(self, 1) == (U64)-22, 20);
  require(pidfd(self, 0) == (U64)-24, 21);
  require(linux_service(Close, first, 0, 0) == 0, 22);
  require(linux_service(Close, first, 0, 0) == (U64)-9, 23);
  require(linux_service(Read, first, (U64)&byte, 1) == (U64)-9, 24);
  require(linux_service(Write, first, (U64)&byte, 1) == (U64)-9, 25);
  U64 reused = linux_service(OpenAt, (U64)-100, (U64) "/catalog/input", 0);
  require(reused == first, 26);
  require(linux_service(Read, reused, (U64)&byte, 1) == 1 && byte == 0xa5, 27);
  require(linux_service(Read, file, (U64)&byte, 1) == 1 && byte == 0xa5, 28);
  require(linux_service(Close, file, 0, 0) == 0, 29);
  require(pidfd(self, 0x800) == 4, 30);
  require(linux_service(Close, 4, 0, 0) == 0, 31);
  require(linux_service(Close, reused, 0, 0) == 0, 32);
  finish(0);
}
