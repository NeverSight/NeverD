//===- linux_eventfd.c - Independent Linux event counter workloads --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long U;
extern U linux_service(U, U, U, U);
#if defined(__aarch64__)
enum {
  EventFD2 = 19,
  Dup = 23,
  Fcntl = 25,
  Close = 57,
  Seek = 62,
  Read = 63,
  Write = 64,
  WriteV = 66,
  Exit = 93
};
#else
enum {
  EventFD2 = 290,
  Dup = 32,
  Fcntl = 72,
  Close = 3,
  Seek = 8,
  Read = 0,
  Write = 1,
  WriteV = 20,
  Exit = 60
};
#endif

static void finish(U status) {
  linux_service(Exit, status, 0, 0);
  __builtin_trap();
}
static void require(int ok, unsigned status) {
  if (!ok)
    finish(status);
}
static U get(U fd, U *value) { return linux_service(Read, fd, (U)value, 8); }
static U put(U fd, U value) { return linux_service(Write, fd, (U)&value, 8); }
static U ctrl(U fd, U cmd, U arg) { return linux_service(Fcntl, fd, cmd, arg); }
static void controls(U fd, int query) {
  U value;
  require(ctrl(99, 1, 0) == (U)-9 && ctrl(99, 0, ~0UL) == (U)-9, 34);
  require(ctrl(fd, 0, ~0UL) == (U)-22 && ctrl(fd, 1030, 5) == (U)-22, 35);
  require(ctrl(fd, 1, 0) == 1 && ctrl(fd, 3, 0) == 0x802, 36);
  U other = ctrl(fd, 0, 4);
  require(other == 4 && ctrl(other, 1, 0) == 0, 37);
  require(ctrl(fd, 1030, 0) == (U)-24 && ctrl(fd, 2, 0x80000) == 0, 38);
  require(ctrl(other, 2, 3) == 0 && ctrl(other, 1, 0) == 1 &&
              ctrl(fd, 1, 0) == 0,
          39);
  require(ctrl(other, 4, 0x80401) == 0 && ctrl(fd, 3, 0) == 0x402, 40);
  require(ctrl(fd, 4, 0x800) == 0 && ctrl(other, 3, 0) == 0x802, 41);
  require(get(other, &value) == (U)-11, 42);
  require(ctrl(other, 1027, fd) == (query ? 1 : (U)-22), 43);
  require(linux_service(Close, fd, 0, 0) == 0 &&
              ctrl(other, 1027, fd) == (query ? (U)-9 : (U)-22),
          44);
  require(ctrl(other, 1030, 0) == fd && ctrl(fd, 1, 0) == 1, 45);
  require(linux_service(Close, fd, 0, 0) == 0 &&
              linux_service(EventFD2, 2, 1, 0) == fd,
          46);
  require(ctrl(other, 1027, fd) == (query ? 0 : (U)-22), 47);
  require(ctrl(fd, 3, 0) == 2 && ctrl(fd, 4, 0x800) == 0, 48);
  require(get(fd, &value) == 8 && value == 1, 49);
  finish(0);
}
void process_main(U *stack) {
  require(stack[0] == 3, 1);
  const char **args = (const char **)(stack + 1);
  U words[2];
  words[0] = 7;
  words[1] = 11;
  U fd = linux_service(EventFD2, 1UL << 32, (1UL << 32) | 0x80800, 0);
  require(fd == 3, 2);
  if (args[1][0] == 'f')
    controls(fd, args[2][0] == '1');
  if (args[1][0] == 'w') {
    int exact = args[2][0] == '1';
    U r = linux_service(Write, fd, (U)words, 16);
    require(r == (exact ? (U)-22 : 8), 3);
    require(get(fd, words) == (exact ? (U)-11 : 8) && words[0] == 7, 4);
    finish(0);
  }
  require(get(fd, words) == (U)-11 && words[0] == 7, 5);
  require(linux_service(Read, fd, 0, 7) == (U)-22, 6);
  require(linux_service(Read, fd, ~0UL, 8) == (U)-14, 7);
  require(linux_service(Write, fd, 0, 7) == (U)-22, 8);
  require(linux_service(Write, fd, 0, 8) == (U)-14, 9);
  require(put(fd, ~0UL) == (U)-22 && put(fd, ~1UL) == 8, 10);
  require(put(fd, 1) == (U)-11 && put(fd, 0) == 8, 11);
  U alias = linux_service(Dup, fd, 0, 0);
  require(alias == 4, 12);
  require(linux_service(EventFD2, 1, 2, 0) == (U)-22, 13);
  require(linux_service(EventFD2, 1, 0, 0) == (U)-24, 14);
  require(linux_service(Read, alias, (U)words, 16) == 8 && words[0] == ~1UL &&
              words[1] == 11,
          15);
  require(get(fd, words) == (U)-11, 16);
  require(linux_service(Seek, fd, 123, 0) == 0, 17);
  require(linux_service(Seek, fd, 0, 5) == (U)-22, 18);
  require(linux_service(Close, fd, 0, 0) == 0, 19);
  require(linux_service(EventFD2, 2, 0x801, 0) == fd, 20);
  require(get(fd, words) == 8 && words[0] == 1, 21);
  require(get(fd, 0) == (U)-14 && get(fd, words) == (U)-11, 22);
  require(get(alias, words) == (U)-11, 23);
  words[0] = 3;
  struct vector {
    const void *base;
    U size;
  } v[2];
  v[0].base = words;
  v[0].size = 8;
  v[1].base = words + 1;
  v[1].size = 8;
  require(linux_service(WriteV, alias, (U)v, 2) == 16, 24);
  require(get(alias, words) == 8 && words[0] == 14, 25);
  v[1].base = 0;
  require(linux_service(WriteV, alias, (U)v, 2) == 8, 26);
  require(get(alias, words) == 8 && words[0] == 14, 27);
  v[0].size = 0;
  require(linux_service(WriteV, alias, (U)v, 1) == 0, 28);
  require(linux_service(Write, fd, 0, 0) == (U)-22, 29);
  require(linux_service(Close, alias, 0, 0) == 0, 30);
  require(get(alias, words) == (U)-9, 31);
#if defined(__x86_64__)
  require(linux_service(284, 0xffffffffUL, 2, 0) == alias, 32);
  require(get(alias, words) == 8 && words[0] == 0xffffffffUL, 33);
#endif
  finish(0);
}
