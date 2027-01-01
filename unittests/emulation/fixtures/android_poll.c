/* Original LP64 imports and syscall wrappers, with no host transport. */
typedef unsigned long U;
struct PollFD {
  int fd;
  unsigned short events, revents;
};
#if defined(__x86_64__)
enum {
  NR_EVENTFD2 = 290,
  NR_PENDING = 127,
  NR_PSELECT6 = 270,
  NR_PPOLL = 271,
  NR_EPOLL_PWAIT = 281
};
struct __attribute__((packed)) Event {
#else
enum {
  NR_EVENTFD2 = 19,
  NR_PENDING = 136,
  NR_PSELECT6 = 72,
  NR_PPOLL = 73,
  NR_EPOLL_PWAIT = 22
};
struct Event {
#endif
  unsigned events;
  U data;
};
extern int *__errno(void);
extern int socket(int, int, int);
extern int connect(int, const void *, unsigned);
extern int poll(struct PollFD *, unsigned, int);
extern int ppoll(struct PollFD *, unsigned, const void *, const void *);
extern int __poll_chk(struct PollFD *, unsigned, int, U);
extern int __ppoll_chk(struct PollFD *, unsigned, const void *, const void *,
                       U);
extern int epoll_create1(int);
extern int epoll_ctl(int, int, int, const struct Event *);
extern int epoll_wait(int, struct Event *, int, int);
extern int epoll_pwait(int, struct Event *, int, int, const void *);
extern long syscall(long, ...);
extern int pthread_create(U *, const void *, void *(*)(void *), void *);
extern int pthread_join(U, void **);
extern int nanosleep(const void *, void *);
extern int clock_gettime(int, void *);
extern int gettid(void);
static const unsigned char peer[16] = {2, 0, 0x23, 0x29, 127, 0, 0, 1};

static void *pidfd_owned_thread(void *arg) {
  U delay[2] = {0, 1000000};
  __atomic_store_n((U *)arg, (U)gettid(), __ATOMIC_RELEASE);
  U pending = 0;
  if (nanosleep(delay, 0) || syscall(NR_PENDING, &pending, 8UL) ||
      pending != (1UL << 9))
    return (void *)38;
  return (void *)37;
}

U poll_checked(U *out, U use_ppoll, unsigned count, U extent) {
  int fd = socket(2, 1, 6);
  if (fd < 0 || connect(fd, peer, sizeof(peer)))
    return 1;
  struct PollFD fds[2] = {{fd, 1, 0xa5a5}, {-1, 0, 0x5a5a}};
  U timeout[2] = {0, 1000000};
  *__errno() = 73;
  out[0] = use_ppoll ? __ppoll_chk(fds, count, timeout, 0, extent)
                     : __poll_chk(fds, count, 1, extent);
  out[1] = (unsigned)*__errno();
  clock_gettime(1, out + 2);
  out[4] = fds[0].revents;
  out[5] = fds[1].revents;
  out[6] = timeout[0];
  out[7] = timeout[1];
  return 0;
}

struct State {
  U *out;
  U route;
  int fd, ep;
};
static void *waiter(void *arg) {
  struct State *s = arg;
  struct PollFD p = {s->fd, 1, 0xa5a5};
  struct Event event;
  U timeout[2] = {0, 1000000};
  *__errno() = 73;
  switch (s->route) {
  case 0:
    s->out[0] = (U)(long)poll(&p, 1, 1);
    break;
  case 1:
    s->out[0] = (U)(long)ppoll(&p, 1, timeout, 0);
    break;
  case 2:
    s->out[0] = (U)(long)epoll_wait(s->ep, &event, 1, 1);
    break;
  case 3:
    s->out[0] = (U)(long)epoll_pwait(s->ep, &event, 1, 1, 0);
    break;
  case 4:
    s->out[0] = syscall(NR_PPOLL, &p, 1UL, timeout, (void *)0, 0UL);
    break;
  default:
    s->out[0] =
        syscall(NR_EPOLL_PWAIT, s->ep, &event, 1UL, 1UL, (void *)0, 0UL);
    break;
  }
  s->out[1] = (unsigned)*__errno();
  clock_gettime(1, s->out + 2);
  int epoll = s->route == 2 || s->route == 3 || s->route == 5;
  if (!epoll || (long)s->out[0] > 0) {
    s->out[4] = epoll ? event.events : p.revents;
    s->out[5] = epoll ? event.data : 0;
  }
  s->out[6] = timeout[0];
  s->out[7] = timeout[1];
  return (void *)42;
}
static void *other(void *arg) {
  struct State *s = arg;
  U delay[2] = {0, 3};
  nanosleep(delay, 0);
  *__errno() = 91;
  clock_gettime(1, s->out + 12);
  s->out[14] = 456;
  return (void *)43;
}
U poll_workers(U *out, U route, U invalid) {
  int fd = socket(2, 1, 6);
  if (fd < 0 || connect(fd, peer, 16))
    return 1;
  int ep = -1;
  if (route == 2 || route == 3 || route == 5) {
    ep = epoll_create1(0);
    struct Event event = {1, 0x1234567887654321UL};
    if (ep < 0 || epoll_ctl(ep, 1, fd, &event))
      return 2;
  }
  struct State s = {out, route, fd, invalid ? 99 : ep};
  U threads[2];
  if (pthread_create(threads, 0, waiter, &s) ||
      pthread_create(threads + 1, 0, other, &s))
    return 3;
  if (pthread_join(threads[0], (void **)(out + 10)) ||
      pthread_join(threads[1], (void **)(out + 11)))
    return 4;
  return 0;
}

extern int eventfd(unsigned, int);
extern int eventfd_read(int, U *);
extern int eventfd_write(int, U);
extern int dup(int);
extern int fcntl(int, int, ...);
extern int close(int);

U pidfd_wait(U *out, U route) {
  U handle;
  if (pthread_create(&handle, 0, pidfd_owned_thread, out))
    return 1;
  while (!__atomic_load_n(out, __ATOMIC_ACQUIRE))
    gettid();
  int leader = (int)syscall(434, (U)gettid(), 0x80UL);
  int fd = (int)syscall(434, out[0], 0x80UL);
  if (leader != 3 || fd != 4 || fcntl(fd, 1) != 1 || fcntl(fd, 3) != 0x82)
    return 2;
  int alias = dup(fd), ep = epoll_create1(0);
  struct Event ev = {0x40000001, 0x1122334455667788UL};
  if (alias != 5 || ep != 6 || epoll_ctl(ep, 1, fd, &ev) || close(fd))
    return 3;
  struct PollFD pf[3] = {{leader, 0x41, 0}, {alias, 0x41, 0}, {alias, 0, 0}};
  if (poll(pf, 3, 0) || epoll_wait(ep, &ev, 1, 0))
    return 4;
  U pending = 0;
  if (syscall(424, alias, 10, (void *)0, 0UL) ||
      syscall(NR_PENDING, &pending, 8UL) || pending ||
      syscall(438, alias, leader, 0UL) != 4 || close(4))
    return 13;
  // Wait for the kernel task to disappear, before reclaiming the pthread.
  if (route == 0) {
    if (poll(pf, 3, 5) != 2)
      return 5;
  } else if (route == 1) {
    if (epoll_wait(ep, &ev, 1, 5) != 1)
      return 6;
  } else {
    U rd = (1UL << leader) | (1UL << alias), wr = rd, ex = rd;
    U timeout[2] = {0, 5000000};
    if (syscall(NR_PSELECT6, 6UL, &rd, &wr, &ex, timeout, (void *)0) != 1 ||
        rd != (1UL << alias) || wr || ex || timeout[1] != 4000000)
      return 7;
  }
  if (poll(pf, 3, 0) != 2 || pf[0].revents || pf[1].revents != 0x51 ||
      pf[2].revents != 0x10)
    return 8;
  if (route != 1 && epoll_wait(ep, &ev, 1, 0) != 1)
    return 9;
  if (ev.events != 0x11 || ev.data != 0x1122334455667788UL ||
      epoll_wait(ep, &ev, 1, 0) != 0)
    return 10;
  if (syscall(434, out[0], 0x80UL) != -1 || *__errno() != 3)
    return 11;
  if (syscall(424, alias, 0, (void *)0, 0UL) != -1 || *__errno() != 3 ||
      syscall(438, alias, leader, 0UL) != -1 || *__errno() != 3)
    return 14;
  if (pthread_join(handle, (void **)(out + 1)) || poll(pf, 3, 0) != 2 ||
      close(alias) || close(leader) || close(ep))
    return 12;
  return (U)clock_gettime(1, out + 2);
}

extern long read(int, void *, U);
extern long write(int, const void *, U);
extern int timerfd_create(int, int);
extern int timerfd_settime(int, int, const void *, void *);
extern int timerfd_gettime(int, void *);

U timer_wait(U *out, unsigned route) {
  int fd = timerfd_create(1, 0x80000);
  U setting[4] = {0, 5, 100, 17};
  U old[4], delay[2] = {0, 24};
  if (fd != 3 || timerfd_settime(fd, 1, setting, old) || old[0] || old[1] ||
      old[2] || old[3])
    return 1;
  if (route == 1) {
    struct PollFD p = {fd, 0x145, 0xffff};
    if (poll(&p, 1, 1) != 1 || p.revents != 1)
      return 2;
  } else if (route == 2) {
    struct Event e = {1, 0x1234567887654321UL};
    int ep = epoll_create1(0);
    if (ep != 4 || epoll_ctl(ep, 1, fd, &e) || epoll_wait(ep, &e, 1, -1) != 1 ||
        e.events != 1 || e.data != 0x1234567887654321UL)
      return 3;
  } else if (route == 3) {
    U rd = 8, wr = 8, timeout[2] = {0, 50};
    if (syscall(NR_PSELECT6, 4UL, &rd, &wr, (void *)0, timeout, (void *)0) !=
            1 ||
        rd != 8 || wr != 0)
      return 4;
  }
  if (read(fd, out + 2, 8) != 8 || clock_gettime(1, out))
    return 5;
  if (nanosleep(delay, 0) || timerfd_gettime(fd, old) || old[1] != 5 ||
      old[2] != 0)
    return 6;
  out[4] = old[3];
  if (read(fd, out + 3, 8) != 8 || fcntl(fd, 4, 0x800))
    return 7;
  if (read(fd, out + 5, 8) != -1 || *__errno() != 11)
    return 8;
  return 0;
}

U event_counter(U *out) {
  int fd = eventfd(0, 0x80800);
  if (fd != 3)
    return 1;
  if (eventfd(0, 2) != -1 || *__errno() != 22)
    return 2;
  if (eventfd_read(fd, out) != -1 || *__errno() != 11)
    return 3;
  if (fcntl(fd, 1) != 1 || fcntl(fd, 3) != 0x802 || fcntl(fd, 4, 0) ||
      fcntl(fd, 3) != 2 || fcntl(fd, 4, 0x800))
    return 13;
  if (fcntl(99, 2, 1) != -1 || *__errno() != 9)
    return 14;
  int ep = epoll_create1(0);
  struct Event e = {1, 0x1122334455667788UL};
  if (ep != 4 || epoll_ctl(ep, 1, fd, &e) || epoll_wait(ep, &e, 1, 0))
    return 4;
  struct PollFD p = {fd, 0x145, 0xffff};
  if (poll(&p, 1, 0) != 1 || p.revents != 4)
    return 5;
  if (eventfd_write(fd, ~0UL) != -1 || *__errno() != 22)
    return 6;
  *__errno() = 79;
  if (eventfd_write(fd, ~1UL) || *__errno() != 79)
    return 7;
  if (eventfd_write(fd, 1) != -1 || *__errno() != 11)
    return 8;
  if (poll(&p, 1, 0) != 1 || p.revents != 1)
    return 9;
  if (epoll_wait(ep, &e, 1, 0) != 1 || e.events != 1 ||
      e.data != 0x1122334455667788UL)
    return 10;
  if (eventfd_read(fd, out) || *out != ~1UL || epoll_wait(ep, &e, 1, 0))
    return 11;
  int another = syscall(NR_EVENTFD2, 3UL, 0x801UL);
  if (another != 5 || eventfd_read(another, out + 1) || out[1] != 1)
    return 12;
  U reads = 40, writes = 40, excepts = 40, timeout[2] = {0, 0};
  if (syscall(NR_PSELECT6, 6UL, &reads, &writes, &excepts, timeout,
              (void *)0) != 3 ||
      reads != 32 || writes != 40 || excepts)
    return 13;
  return 0;
}

struct EventState {
  U *out;
  unsigned route;
  int fd, ep;
};
static void *counter_waiter(void *arg) {
  struct EventState *s = arg;
  struct Event e;
  struct PollFD p = {s->fd, 1, 0};
  *__errno() = 73;
  switch (s->route) {
  case 0:
    s->out[0] = read(s->fd, s->out + 1, 8);
    break;
  case 1:
    s->out[0] = write(s->fd, s->out + 4, 8);
    break;
  case 2:
    s->out[0] = eventfd_read(s->fd, s->out + 1);
    break;
  case 3:
    s->out[0] = eventfd_write(s->fd, s->out[4]);
    break;
  case 4:
    s->out[0] = poll(&p, 1, -1);
    s->out[1] = p.revents;
    break;
  default:
    s->out[0] = epoll_wait(s->ep, &e, 1, -1);
    s->out[1] = e.events;
    s->out[5] = e.data;
    break;
  }
  s->out[2] = (unsigned)*__errno();
  return (void *)42;
}

U event_wait(U *out, unsigned route) {
  int fd = eventfd(0, 0);
  int alias = dup(fd);
  int writer = route == 1 || route == 3;
  if (fd != 3 || alias != 4 || (writer && eventfd_write(fd, ~1UL)))
    return 1;
  struct EventState s = {out, route, fd, -1};
  if (route == 5) {
    struct Event e = {1, 0x1234567887654321UL};
    s.ep = epoll_create1(0);
    if (s.ep < 0 || epoll_ctl(s.ep, 1, fd, &e))
      return 2;
  }
  out[4] = 9;
  U t, delay[2] = {0, 5};
  if (pthread_create(&t, 0, counter_waiter, &s) || nanosleep(delay, 0))
    return 3;
  // Virtual time only advances once the other thread has blocked.
  out[4] = 777;
  if (route < 4 && (close(fd) || eventfd(55, 0x800) != fd))
    return 4;
  if (writer ? eventfd_read(alias, out + 6) : eventfd_write(alias, 9))
    return 5;
  if (pthread_join(t, (void **)(out + 3)))
    return 6;
  if (route < 4 && (eventfd_read(fd, out + 7) || out[7] != 55))
    return 7;
  if ((writer || route >= 4) && eventfd_read(alias, out + 8))
    return 8;
  return 0;
}

extern int pipe(int *);
extern int pipe2(int *, int);
struct PipeState {
  U *out;
  unsigned route;
  int fd, ep;
};
static void *pipe_waiter(void *ctx) {
  struct PipeState *s = ctx;
  U *out = s->out;
  switch (s->route) {
  case 0:
    out[0] = read(s->fd, out + 1, 8);
    break;
  case 1:
    out[0] = write(s->fd, out + 12, 8);
    break;
  case 2:
  case 4: {
    struct PollFD p = {s->fd, s->route == 2 ? 1 : 0, 0};
    out[0] = poll(&p, 1, 100);
    out[1] = p.revents;
    break;
  }
  case 3: {
    struct Event event;
    out[0] = epoll_wait(s->ep, &event, 1, 100);
    out[1] = event.events;
    out[2] = event.data;
    break;
  }
  default: {
    U mask = 1UL << s->fd;
    out[0] = syscall(NR_PSELECT6, s->fd + 1, &mask, 0, 0, 0, 0);
    out[1] = mask;
  }
  }
  return (void *)51;
}

U pipe_wait(U *out, unsigned route) {
  int fds[2];
  if (pipe2(fds, 1) != -1 || *__errno() != 22)
    return 1;
  if ((route & 1 ? pipe2(fds, 0x80000) : pipe(fds)) || fds[0] != 3 ||
      fds[1] != 4)
    return 2;
  if (fcntl(3, 1) != (int)(route & 1) || fcntl(4, 1) != (int)(route & 1))
    return 3;
  int writing = route == 1 || route == 4;
  int fd = fds[writing], peer = fds[!writing];
  int alias = dup(route < 2 ? fd : peer);
  if (alias != 5)
    return 4;
  struct PipeState state = {out, route, fd, -1};
  if (route == 1)
    for (int i = 0; i < 16; ++i)
      if (write(fd, out + 128, 4096) != 4096)
        return 5;
  if (route == 3) {
    struct Event event = {1, 0x1234567887654321UL};
    state.ep = epoll_create1(0);
    if (state.ep < 0 || epoll_ctl(state.ep, 1, fd, &event))
      return 6;
  }
  out[12] = 17;
  U t, delay[2] = {0, 5};
  if (pthread_create(&t, 0, pipe_waiter, &state) || nanosleep(delay, 0))
    return 7;
  out[12] = 79;
  if (route < 2) {
    if (close(fd) || eventfd(33, 0x800) != fd)
      return 8;
    if (route ? read(peer, out + 128, 4096) != 4096
              : write(peer, out + 12, 8) != 8)
      return 9;
  } else {
    if (close(peer))
      return 10;
    struct PollFD p = {fd, 0, 0};
    if (poll(&p, 1, 0) != 0)
      return 11;
    if (route == 3 && write(alias, out + 12, 8) != 8)
      return 12;
    if (close(alias))
      return 13;
    if (route == 3) {
      p.events = 1;
      if (poll(&p, 1, 0) != 1 || p.revents != 17)
        return 20;
    }
  }
  if (pthread_join(t, (void **)(out + 3)))
    return 14;
  if (route < 2 && (eventfd_read(fd, out + 4) || out[4] != 33))
    return 15;
  if (route == 1) {
    for (int i = 0; i < 15; ++i)
      if (read(peer, out + 128, 4096) != 4096)
        return 16;
    if (read(peer, out + 1, 8) != 8)
      return 17;
  }
  if (route == 3 && (read(fd, out + 5, 8) != 8 || out[5] != 79))
    return 18;
  if (route >= 2 && !writing && read(fd, out + 6, 8) != 0)
    return 19;
  return 0;
}
