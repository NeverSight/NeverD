//===- linux_pipe.c - Freestanding anonymous pipe checks ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long U;
extern U linux_service(U, U, U, U);
#if defined(__aarch64__)
enum {
  Fcntl = 25,
  Ioctl = 29,
  Close = 57,
  Pipe2 = 59,
  Seek = 62,
  Read = 63,
  Write = 64,
  WriteV = 66,
  Exit = 93,
  Direct = 0200000
};
#else
enum {
  Fcntl = 72,
  Ioctl = 16,
  Close = 3,
  Pipe2 = 293,
  Seek = 8,
  Read = 0,
  Write = 1,
  WriteV = 20,
  Exit = 60,
  Direct = 040000
};
#endif
enum { NonBlock = 04000, CloseExec = 02000000 };
static unsigned char page[4096];

static void finish(U status) {
  linux_service(Exit, status, 0, 0);
  __builtin_trap();
}
static void require(int ok, unsigned status) {
  if (!ok)
    finish(status);
}
static void drop(U fd) { require(linux_service(Close, fd, 0, 0) == 0, 100); }
static U read_bytes(U n) { return linux_service(Read, 3, (U)page, n); }
static U write_bytes(U n) { return linux_service(Write, 4, (U)page, n); }
static unsigned queued(U fd) {
  unsigned n[2] = {~0u, 0x31415926};
  require(!linux_service(Ioctl, fd, 0x541b, (U)n) && n[1] == 0x31415926, 101);
  return n[0];
}

void process_main(U *stack) {
  require(stack[0] == 3, 1);
  const char **args = (const char **)(stack + 1);
  int fds[3];
  fds[2] = 72;
  require(linux_service(Pipe2, 0, 1, 0) == (U)-22, 2);
  require(linux_service(Pipe2, 0, 0, 0) == (U)-14, 3);
  require(!linux_service(Pipe2, (U)fds, NonBlock | CloseExec, 0) &&
              fds[0] == 3 && fds[1] == 4 && fds[2] == 72,
          4);
  if (args[1][0] == 'b') {
    drop(3);
    require(!write_bytes(0), 5);
    require(write_bytes(1) == (U)-32, 6);
    finish(0);
  }
  require(linux_service(Pipe2, 0, 0, 0) == (U)-24, 7);
  require(linux_service(Fcntl, 3, 1, 0) == 1 &&
              linux_service(Fcntl, 4, 1, 0) == 1,
          8);
  require(linux_service(Fcntl, 3, 3, 0) == NonBlock &&
              linux_service(Fcntl, 4, 3, 0) == (NonBlock | 1),
          9);
  require(linux_service(Fcntl, 3, 1032, 0) == 65536, 10);
  require(linux_service(Seek, 4, 0, 0) == (U)-29, 11);
  require(linux_service(Read, 4, 0, 1) == (U)-9 &&
              linux_service(Write, 3, 0, 1) == (U)-9,
          12);
  require(read_bytes(1) == (U)-11 && !read_bytes(0), 13);
  static const U iov[] = {(U) "abc", 3, 0, 0, (U) "defg", 4};
  require(linux_service(WriteV, 4, (U)iov, 3) == 7 && queued(3) == 7, 14);
  require(linux_service(Read, 3, 0, 7) == (U)-14 && queued(4) == 7, 15);
  require(read_bytes(3) == 3 && page[0] == 'a' && page[2] == 'c', 16);
  require(read_bytes(8) == 4 && page[0] == 'd' && page[3] == 'g', 17);
  for (int i = 0; i < 15; ++i)
    require(write_bytes(4096) == 4096, 18);
  require(write_bytes(3000) == 3000 && write_bytes(1100) == (U)-11, 19);
  require(write_bytes(1096) == 1096 && queued(3) == 65536, 20);
  require(read_bytes(1) == 1 && write_bytes(1) == (U)-11, 21);
  require(read_bytes(4095) == 4095 && write_bytes(1) == 1, 22);
  drop(4);
  require(linux_service(Pipe2, (U)fds, 0, 0) == (U)-24, 23);
  for (int i = 0; i < 15; ++i)
    require(read_bytes(4096) == 4096, 24);
  require(read_bytes(8) == 1 && read_bytes(8) == 0, 25);
  drop(3);
  require(!linux_service(Pipe2, (U)fds, NonBlock | Direct, 0), 26);
  require(linux_service(Fcntl, 3, 3, 0) == NonBlock &&
              linux_service(Fcntl, 4, 3, 0) == (1 | NonBlock | Direct),
          27);
  require(write_bytes(9) == 9 && write_bytes(6) == 6, 28);
  require(read_bytes(2) == 2 && queued(4) == 6 && read_bytes(100) == 6, 29);
  require(!linux_service(Fcntl, 4, 4, NonBlock), 30);
  require(write_bytes(9) == 9 && write_bytes(6) == 6 && read_bytes(11) == 11 &&
              queued(3) == 4,
          31);
  drop(3);
  drop(4);
#if defined(__x86_64__)
  require(linux_service(22, (U)fds, ~0UL, 0) == 0, 32);
  require(linux_service(Fcntl, 3, 3, 0) == 0 && write_bytes(1) == 1 &&
              read_bytes(2) == 1,
          33);
#endif
  finish(0);
}
