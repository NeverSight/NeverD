//===- linux_vectors.c - Independent LP64 vectored transfers --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long U;
extern U linux_service(U, U, U, U);
typedef struct {
  void *base;
  U length;
} Vector;
#if defined(__aarch64__)
enum {
  EventFD2 = 19,
  Dup = 23,
  OpenAt = 56,
  Close = 57,
  Pipe2 = 59,
  Read = 63,
  Write = 64,
  ReadV = 65,
  WriteV = 66,
  Exit = 93,
  Direct = 0200000
};
#else
enum {
  EventFD2 = 290,
  Dup = 32,
  OpenAt = 257,
  Close = 3,
  Pipe2 = 293,
  Read = 0,
  Write = 1,
  ReadV = 19,
  WriteV = 20,
  Exit = 60,
  Direct = 040000
};
#endif
enum { NonBlock = 04000 };
static void finish(U status) {
  linux_service(Exit, status, 0, 0);
  __builtin_trap();
}
static void check(int ok, U status) {
  if (!ok)
    finish(status);
}
static void close_fd(U fd) { check(!linux_service(Close, fd, 0, 0), 100); }
static U readv(U fd, const Vector *v, U n) {
  return linux_service(ReadV, fd, (U)v, n);
}
static void counter(void) {
  U fd = linux_service(EventFD2, 0x12345678, NonBlock, 0);
  check(fd == 3, 2);
  U low = ~0UL, high = ~0UL;
  Vector v[4] = {{0, 0}, {&low, 3}, {&high, 5}, {(void *)1, 4}};
  check(!readv(fd, (void *)~0UL, 0) && !readv(fd, v, 1), 3);
  check(readv(fd, v, 2) == (U)-22, 4);
  check(readv(fd, v, 1025) == (U)-22, 5);
  check(readv(fd, (void *)1, 1) == (U)-14, 6);
  check(readv(fd, v, 4) == 8, 7);
  check(low == 0xffffffffff345678UL && high == 0xffffff0000000012UL, 8);
  check(readv(fd, v, 4) == (U)-11, 9);
  U add = 0x1122334455667788UL;
  check(linux_service(Write, fd, (U)&add, 8) == 8, 10);
  v[2].base = (void *)1;
  check(readv(fd, v, 3) == (U)-14 && low == 0xffffffffff667788UL, 11);
  check(linux_service(Read, fd, (U)&low, 8) == (U)-11, 12);
  close_fd(fd);
}
static void pipe_records(void) {
  int fd[2];
  check(!linux_service(Pipe2, (U)fd, NonBlock | Direct, 0), 13);
  U src = 0x0807060504030201UL;
  U x = 0, y = 0;
  Vector v[] = {{&x, 2}, {0, 0}, {&y, 2}};
  check(linux_service(Write, fd[1], (U)&src, 8) == 8, 14);
  check(linux_service(Write, fd[1], (U)&src, 5) == 5, 15);
  check(readv(fd[0], v, 3) == 4 && x == 0x0201 && y == 0x0403, 16);
  v[2].base = (void *)1;
  x = 0;
  check(readv(fd[0], v, 3) == (U)-14 && x == 0x0201, 17);
  check(linux_service(Read, fd[0], (U)&x, 8) == 5 && x == 0x0504030201UL, 18);
  check(readv(fd[0], v, 3) == (U)-11, 19);
  close_fd(fd[1]);
  check(!readv(fd[0], v, 3), 20);
  close_fd(fd[0]);
  check(!linux_service(Pipe2, (U)fd, NonBlock, 0), 21);
  Vector input[] = {{&src, 3}, {&src, 2}};
  check(linux_service(WriteV, fd[1], (U)input, 2) == 5, 22);
  // The first write to guest memory replaces the second descriptor.
  // Already imported addresses and lengths must survive that alias.
  y = 0;
  Vector overlap[] = {{0, 3}, {&y, 2}};
  overlap[0].base = &overlap[1].base;
  check(readv(fd[0], overlap, 2) == 5 && y == 0x0201, 23);
  close_fd(fd[0]);
  close_fd(fd[1]);
}
static void files(void) {
  U a = 0, b = 0;
  Vector pair[] = {{&a, 1}, {&b, 1}};
  Vector fault[] = {{&a, 0}, {(void *)1, 1}, {&b, 1}};
  check(readv(0, fault, 3) == (U)-14 && !a && !b, 36);
  check(readv(0, pair, 2) == 2 && a == 0x33 && b == 0x44, 24);
  check(!readv(0, pair, 2), 25);
  U fd = linux_service(OpenAt, (U)-100, (U) "/catalog/input", 0);
  U alias = linux_service(Dup, fd, 0, 0);
  check(fd == 3 && alias == 4, 26);
  pair[1].base = (void *)~0UL;
  check(readv(fd, pair, 2) == (U)-14 && a == 0x33, 27);
  pair[1].base = (void *)1;
  check(readv(fd, pair, 2) == 1 && a == 0xa5, 28);
  check(readv(alias, pair + 1, 1) == (U)-14, 29);
  check(readv(alias, pair, 2) == 1 && a == 0x5a, 30);
  check(!readv(fd, pair, 2), 31);
  close_fd(alias);
  close_fd(fd);
  fd = linux_service(OpenAt, (U)-100, (U) "/proc/self/status", 0);
  check(fd == 3, 32);
  Vector status[] = {{&a, 6}, {&b, 8}};
  check(readv(fd, status, 2) == 14, 33);
  check(a == 0x093a656d614eUL && b == 0x0a65727574786966UL, 34);
  check(linux_service(Read, fd, (U)&a, 1) == 1 && (a & 255) == 'S', 35);
  close_fd(fd);
}
void process_main(U *stack) {
  check(stack[0] == 3, 1);
  const char **args = (const char **)(stack + 1);
  if (args[1][0] == 'f')
    files();
  else {
    counter();
    pipe_records();
  }
  finish(0);
}
