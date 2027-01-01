//===- linux_kernel_wait_event.c - Single caller wait-event loop ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_wait_event\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Links {
  struct Links *next, *prev;
};
struct Queue {
  unsigned lock;
  struct Links head;
};
struct Wait {
  unsigned flags;
  void *priv, *func;
  struct Links entry;
};

extern void __init_waitqueue_head(struct Queue *, const char *, void *);
extern void init_wait_entry(struct Wait *, int);
extern void add_wait_queue(struct Queue *, struct Wait *);
extern void remove_wait_queue(struct Queue *, struct Wait *);
extern long prepare_to_wait_event(struct Queue *, struct Wait *, int);
extern void finish_wait(struct Queue *, struct Wait *);

static int detached(struct Wait *w) {
  return w->entry.next == &w->entry && w->entry.prev == &w->entry;
}

Word guest_wait_event(unsigned mode) {
  struct Wait w, middle;
  struct Queue head, other;
  volatile unsigned *state = (volatile unsigned *)0x60000010;
  __init_waitqueue_head(&head, "work", 0);
  __init_waitqueue_head(&other, "other", 0);
  init_wait_entry(&middle, 0);
  add_wait_queue(&head, &middle);
  init_wait_entry(&w, mode == 1 ? 4 : 0);
  if (!detached(&w) || w.flags || w.priv != (void *)0x60000000 ||
      w.func != (void *)0x51000200 || *state)
    return 1;
  if (mode == 2)
    w.priv = 0;
  if (mode == 3)
    w.func = 0;
  if (mode == 4)
    w.entry.next = 0;
  if (mode == 5)
    *state = 1;
  if (prepare_to_wait_event(&head, &w, mode == 6 ? 2 : 1) || *state != 1 ||
      head.head.next != &w.entry || w.entry.next != &middle.entry ||
      middle.entry.prev != &w.entry)
    return 2;
  if (mode == 7)
    finish_wait(&other, &w);
  if (mode == 8)
    init_wait_entry(&w, 0);
  if (mode == 9)
    remove_wait_queue(&head, &w);
  if (mode == 10)
    __init_waitqueue_head(&head, "reset", 0);
  if (prepare_to_wait_event(&head, &w, 2) || *state != 2 ||
      w.entry.next != &middle.entry)
    return 3;
  finish_wait(&head, &w);
  if (*state || !detached(&w) || head.head.next != &middle.entry)
    return 4;
  init_wait_entry(&w, 1);
  if (prepare_to_wait_event(&head, &w, 0x102) || *state != 0x102 ||
      head.head.prev != &w.entry || w.entry.prev != &middle.entry ||
      middle.entry.next != &w.entry)
    return 5;
  finish_wait(&head, &w);
  if (prepare_to_wait_event(&head, &w, 1) != -512 || *state || !detached(&w))
    return 6;
  finish_wait(&head, &w);
  if (mode == 11)
    return prepare_to_wait_event(&head, &w, 1);
  remove_wait_queue(&head, &middle);
  return head.head.next == &head.head && head.head.prev == &head.head &&
                 detached(&w) && !*state
             ? 42
             : 7;
}

extern void schedule(void);
extern long schedule_timeout(long);

Word guest_timed_wait(unsigned mode) {
  struct Wait w;
  struct Queue head;
  volatile unsigned *state = (volatile unsigned *)0x60000010;
  __init_waitqueue_head(&head, "wait", 0);
  init_wait_entry(&w, 0);
  if (prepare_to_wait_event(&head, &w, 1) || *state != 1)
    return 1;
  if (mode == 1)
    schedule();
  if (mode == 2)
    w.func = 0;
  if (schedule_timeout(5) != 3 || *state || !detached(&w) ||
      head.head.next != &head.head)
    return 2;
  if (prepare_to_wait_event(&head, &w, 1) || *state != 1)
    return 3;
  if (schedule_timeout(3) || *state || detached(&w) ||
      head.head.next != &w.entry || head.head.prev != &w.entry)
    return 4;
  if (prepare_to_wait_event(&head, &w, 1) || *state != 1)
    return 5;
  finish_wait(&head, &w);
  if (*state || !detached(&w) || head.head.next != &head.head ||
      head.head.prev != &head.head)
    return 6;
  init_wait_entry(&w, 1);
  if (prepare_to_wait_event(&head, &w, 0x102) || *state != 0x102)
    return 7;
  if (schedule_timeout(3) != 2 || *state || detached(&w))
    return 8;
  if (prepare_to_wait_event(&head, &w, 0x102) != -512 || *state ||
      !detached(&w) || head.head.next != &head.head ||
      head.head.prev != &head.head)
    return 9;
  return 42;
}

Word guest_wait_resume(unsigned mode) {
  struct Wait w;
  struct Queue head;
  volatile unsigned *state = (volatile unsigned *)0x60000010;
  __init_waitqueue_head(&head, "wait", 0);
  init_wait_entry(&w, 1);
  if (mode == 1)
    schedule();
  if (prepare_to_wait_event(&head, &w, 2) || *state != 2)
    return 1;
  if (mode == 2)
    finish_wait(&head, &w);
  if (mode == 3)
    w.func = 0;
  schedule();
  if (*state || !detached(&w) || head.head.next != &head.head ||
      head.head.prev != &head.head)
    return 2;
  if (mode == 4)
    schedule();
  if (prepare_to_wait_event(&head, &w, 0x2102) || *state != 0x2102)
    return 3;
  schedule();
  if (*state || detached(&w) || head.head.next != &w.entry ||
      head.head.prev != &w.entry)
    return 4;
  if (mode == 5)
    finish_wait(&head, &w);
  if (mode == 6)
    schedule();
  if (prepare_to_wait_event(&head, &w, 0x2102) != -512 || *state ||
      !detached(&w) || head.head.next != &head.head ||
      head.head.prev != &head.head)
    return 5;
  return 42;
}
