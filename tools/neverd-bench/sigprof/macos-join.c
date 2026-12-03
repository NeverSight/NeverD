// SPDX-License-Identifier: AGPL-3.0-only
// Private measurement library for the initial thread's single joined worker.
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <mach/thread_info.h>
#include <pthread.h>
#include <pthread/introspection.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/proc_info.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Shared with macos_join.py. The parent reads the mapping after child exit,
// including a wake that returned to the worker after the joiner resumed.
enum field {
  Version,
  Creates,
  Joins,
  Returned,
  Terminating,
  JoinStart,
  JoinEnd,
  WaitCount,
  WaitStart,
  WaitEnd,
  WaitCpuStart,
  WaitCpuEnd,
  WaitOK,
  WakeCount,
  StateStart,
  MainBlocked,
  WakeStart,
  WakeEnd,
  WakeOK,
  FieldCount
};
static _Atomic uint64_t *trace;
static atomic_bool enabled;
static _Atomic(pthread_introspection_hook_t) previous_hook;
static uint64_t main_id;
static pthread_t target;
static _Atomic(pthread_t) worker;
static _Atomic(void *) exit_gate;
static mach_port_t owner;
static void *(*start_routine)(void *);
static void *start_argument;

static void thread_event(unsigned event, pthread_t thread, void *address,
                         size_t size) {
  if (event == PTHREAD_INTROSPECTION_THREAD_TERMINATE &&
      thread == atomic_load(&worker))
    trace[Terminating] = mach_absolute_time();
  pthread_introspection_hook_t previous = atomic_load(&previous_hook);
  if (previous)
    previous(event, thread, address, size);
}

__attribute__((constructor)) static void start_recording(void) {
  const char *path = getenv("NEVERD_BENCH_JOIN_RECORD");
  if (!path)
    return;
  int fd = open(path, O_RDWR);
  struct stat st;
  if (fd < 0 || fstat(fd, &st) ||
      st.st_size != (off_t)(FieldCount * sizeof(*trace)))
    _exit(125);
  trace = mmap(NULL, st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (trace == MAP_FAILED || pthread_threadid_np(NULL, &main_id))
    _exit(125);
  close(fd);
  trace[Version] = 1;
  atomic_store(&previous_hook,
               pthread_introspection_hook_install(thread_event));
  atomic_store(&enabled, 1);
}

static void *record_worker(void *unused) {
  (void)unused;
  atomic_store(&worker, pthread_self());
  void *result = start_routine(start_argument);
  trace[Returned] = mach_absolute_time();
  return result;
}

static int record_create(pthread_t *thread, const pthread_attr_t *attributes,
                         void *(*start)(void *), void *argument) {
  if (!atomic_load(&enabled) || !pthread_main_np())
    return pthread_create(thread, attributes, start, argument);
  if (++trace[Creates] != 1)
    return pthread_create(thread, attributes, start, argument);
  start_routine = start;
  start_argument = argument;
  int result = pthread_create(thread, attributes, record_worker, NULL);
  if (result == 0)
    target = *thread;
  return result;
}

static int record_join(pthread_t thread, void **result) {
  if (!atomic_load(&enabled) || !pthread_main_np() || thread != target)
    return pthread_join(thread, result);
  if (++trace[Joins] != 1)
    return pthread_join(thread, result);
  owner = pthread_mach_thread_np(thread);
  trace[JoinStart] = mach_absolute_time();
  int status = pthread_join(thread, result);
  if (status == 0)
    trace[JoinEnd] = mach_absolute_time();
  return status;
}

// Darwin libpthread uses an untimed unfair-lock wait on the worker's Mach
// port. Match the initial thread's wait and the exiting worker's wake by
// address. Other locks and interrupted or repeated calls cannot certify it.
extern int __ulock_wait(uint32_t, void *, uint64_t, uint32_t);
extern int __ulock_wake(uint32_t, void *, uint64_t);
enum { UlockOpcodeMask = 0xff, UlockUnfairLock = 2 };

static int record_wait(uint32_t operation, void *address, uint64_t value,
                       uint32_t timeout) {
  if (!atomic_load(&enabled) || !pthread_main_np() || !trace[JoinStart] ||
      trace[JoinEnd] || (operation & UlockOpcodeMask) != UlockUnfairLock ||
      value != owner || timeout)
    return __ulock_wait(operation, address, value, timeout);
  trace[WaitCount]++;
  atomic_store(&exit_gate, address);
  trace[WaitCpuStart] = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
  trace[WaitStart] = mach_absolute_time();
  int result = __ulock_wait(operation, address, value, timeout);
  trace[WaitEnd] = mach_absolute_time();
  trace[WaitCpuEnd] = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
  trace[WaitOK] = result == 0;
  return result;
}

static int record_wake(uint32_t operation, void *address, uint64_t value) {
  if (!atomic_load(&enabled) || !trace[Terminating] ||
      pthread_self() != atomic_load(&worker) ||
      (operation & UlockOpcodeMask) != UlockUnfairLock ||
      address != atomic_load(&exit_gate))
    return __ulock_wake(operation, address, value);
  trace[WakeCount]++;
  struct proc_threadinfo info;
  trace[StateStart] = mach_absolute_time();
  int size = proc_pidinfo(getpid(), PROC_PIDTHREADID64INFO, main_id, &info,
                          sizeof(info));
  trace[MainBlocked] =
      size == sizeof(info) && (info.pth_run_state == TH_STATE_WAITING ||
                               info.pth_run_state == TH_STATE_UNINTERRUPTIBLE);
  trace[WakeStart] = mach_absolute_time();
  int result = __ulock_wake(operation, address, value);
  trace[WakeEnd] = mach_absolute_time();
  trace[WakeOK] = result == 0;
  return result;
}

#define JOIN_INTERPOSE(probe, original)                                        \
  __attribute__((used, section("__DATA,__interpose"))) static const struct {   \
    const void *replacement, *function;                                        \
  } map_##probe = {(const void *)&probe, (const void *)&original}
JOIN_INTERPOSE(record_create, pthread_create);
JOIN_INTERPOSE(record_join, pthread_join);
JOIN_INTERPOSE(record_wait, __ulock_wait);
JOIN_INTERPOSE(record_wake, __ulock_wake);
