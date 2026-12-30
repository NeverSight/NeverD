/* Original LP64 Bionic vector I/O callers. No host sockets or system headers.
 */
typedef unsigned long U;
struct Vector {
  void *base;
  U length;
};
extern long readv(int, const struct Vector *, int);
extern long writev(int, const struct Vector *, int);
extern long write(int, const void *, U);
extern int *__errno(void);
extern long syscall(long, ...);
extern int close(int);
extern int pipe(int *);
extern int dup(int);
extern int eventfd(unsigned, int);
extern int eventfd_read(int, U *);
extern int pthread_create(U *, const void *, void *(*)(void *), void *);
extern int pthread_join(U, void **);
extern int nanosleep(const void *, void *);
extern int socket(int, int, int);
extern int connect(int, const void *, unsigned);
#if defined(__x86_64__)
enum { ReadV = 19 };
#else
enum { ReadV = 65 };
#endif
struct State {
  U *out;
  int fd;
  unsigned wrapper;
  struct Vector entries[2];
};

static void *reader(void *arg) {
  struct State *s = arg;
  *__errno() = 74;
  s->out[0] = s->wrapper ? syscall(ReadV, (U)s->fd, s->entries, 2UL)
                         : readv(s->fd, s->entries, 2);
  s->out[1] = (unsigned)*__errno();
  return (void *)37;
}

U vector_wait(U *out, unsigned route) {
  int fds[2];
  if (route & 1) {
    if (pipe(fds))
      return 1;
  } else {
    fds[0] = eventfd(0, 0);
    fds[1] = dup(fds[0]);
  }
  if (fds[0] != 3 || fds[1] != 4)
    return 2;
  struct State s = {out, fds[0], route >> 1, {{out + 2, 3}, {out + 3, 5}}};
  U task, delay[2] = {0, 7};
  if (pthread_create(&task, 0, reader, &s) || nanosleep(delay, 0))
    return 3;
  // Only an idle scheduler can advance the clock. The read has imported its
  // metadata and retained the open description by the time we resume.
  s.entries[0].base = out + 5;
  s.entries[1].length = 0;
  if (close(3) || eventfd(99, 0x800) != 3)
    return 4;
  U value = 0x1122334455667788UL;
  if (write(4, &value, 8) != 8 || pthread_join(task, (void **)(out + 6)))
    return 5;
  if (eventfd_read(3, out + 4))
    return 6;
  if (readv(3, (void *)1, 1) != -1 || *__errno() != 14)
    return 7;
  if (readv(3, s.entries, 1) != -1 || *__errno() != 22)
    return 8;
  return 0;
}

U vector_socket(U *out, unsigned datagram) {
  const unsigned char peer[16] = {2, 0, 0x23, 0x29, 127, 0, 0, 1};
  int fd = socket(2, datagram ? 2 : 1, datagram ? 17 : 6);
  if (fd != 3 || connect(fd, peer, sizeof(peer)))
    return 1;
  struct Vector send[] = {{"Hi", 2}, {0, 0}, {"!", 1}};
  struct Vector recv[] = {{out + 2, 2}, {out + 3, 3}, {(void *)1, 4}};
  if (writev(fd, send, 3) != 3 || readv(fd, 0, 0))
    return 2;
  out[0] = readv(fd, recv, datagram ? 2 : 3);
  out[1] = syscall(ReadV, (U)fd, recv + 2, 0UL);
  struct Vector next = {out + 4, 8};
  out[5] = readv(fd, &next, 1);
  return 0;
}
