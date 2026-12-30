//===- linux_kernel_thread.c - Guest worker and caller
//---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_thread\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

extern void *kthread_create_on_node(int (*fn)(void *), void *data, int node,
                                    const char *name, ...);
extern int wake_up_process(void *task);
extern void kthread_bind(void *task, unsigned cpu);
extern void set_user_nice(void *task, long nice);
extern int kthread_stop(void *task);
extern _Bool kthread_should_stop(void);

volatile Word steps;
volatile Word seen_task;
volatile Word initial;
volatile Word mode;
void *worker_handle;
static Word task(void) {
  Word p = 0;
#if defined(__aarch64__)
  __asm__ volatile("mrs %0, sp_el0" : "=r"(p));
#elif defined(__x86_64__)
  __asm__ volatile("movq %%gs:const_current_task(%%rip), %0" : "=r"(p));
#endif
  return p;
}

#if !defined(__i386__)
struct head {
  Word lock;
  void *next, *prev;
};
struct head ready = {0, &ready.next, &ready.next};
extern void __wake_up(struct head *, unsigned, int, void *);
#endif

int guest_threadfn(void *arg) {
  volatile Word canary = 0xa195u;
  if (arg != (void *)&steps || steps != 0)
    return -1;
  seen_task = task();
  if (mode >= 8)
    set_user_nice(worker_handle, mode == 12 ? -19 : -20);
  if (mode == 2) {
    steps = 97;
    return -13;
  }
  do {
    steps++;
  } while (!kthread_should_stop());
  if (seen_task != task() || canary != 0xa195u)
    return -3;
  steps += 10;
  return -37;
}

int guest_thread(Word which) {
  volatile Word canary = 0xa591u;
  mode = which;
  initial = task();
  if (which == 6)
    return kthread_should_stop();
  void *p =
      kthread_create_on_node(guest_threadfn, (void *)&steps, -1, "guest-test");
  worker_handle = p;
  if ((Word)p >= (Word)-4095)
    return (int)(long)p;
  if (which == 1)
    return kthread_stop(p);
  if (wake_up_process(p) != 1)
    return -4;
  if (which == 2)
    return steps;
#if !defined(__i386__)
  if (which == 3) {
    if (steps || wake_up_process(p))
      return -5;
    __wake_up(&ready, 3, 1, (void *)0);
  }
  if (seen_task != (Word)p || initial == seen_task || task() != initial)
    return -6;
#endif
  if (steps != 2)
    return -7;
  int result = kthread_stop(which == 4 ? (void *)0 : p);
  if (which == 5)
    return kthread_stop(p);
  if (canary != 0xa591u || task() != initial || steps != 12)
    return -8;
  return result;
}

int cpu_thread_start(unsigned cpu) {
  if (cpu || task() != initial)
    return -1;
  worker_handle = kthread_create_on_node(guest_threadfn, (void *)&steps, 0,
                                         "guest/%d", mode == 9 ? 1 : (int)cpu);
  if ((Word)worker_handle >= (Word)-4095)
    return (int)(long)worker_handle;
  if (mode != 10)
    kthread_bind(worker_handle, mode == 11 ? 1 : cpu);
  if (!wake_up_process(worker_handle) || steps != 2 || task() != initial)
    return -2;
  return 0;
}

int cpu_thread_stop(unsigned cpu) {
  if (cpu || task() != initial || kthread_stop(worker_handle) != -37 ||
      steps != 12 || task() != initial)
    return -3;
  steps++;
  return 0;
}

#if !defined(__i386__)
typedef int (*cpuhp_cb)(unsigned cpu);
extern int __cpuhp_setup_state(int, const char *, _Bool, cpuhp_cb, cpuhp_cb,
                               _Bool);
extern void __cpuhp_remove_state(int, _Bool);
#endif

Word guest_cpu_thread(Word which) {
  mode = which;
  initial = task();
#if defined(__i386__)
  if (cpu_thread_start(0) || cpu_thread_stop(0))
    return 1;
#else
  int id = __cpuhp_setup_state(201, "guest:thread", 1, cpu_thread_start,
                               cpu_thread_stop, 0);
  if (id != 205 || task() != initial || seen_task != (Word)worker_handle)
    return 2;
  __cpuhp_remove_state(id, 1);
#endif
  return steps == 13 && task() == initial ? 42 : 3;
}

Word guest_worker_example(void) {
  return guest_thread(0) == -37 && steps == 12 ? 42 : 0;
}
