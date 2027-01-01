//===- linux_kernel_wait.c - Guest wait queues      -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.18.0-neverd\0name=guest_wait_queue\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Links {
  struct Links *next, *prev;
};
struct Queue {
  unsigned lock;
#if !defined(__i386__)
  unsigned pad;
#endif
  struct Links head;
};
struct Wait {
  unsigned flags;
#if !defined(__i386__)
  unsigned pad;
#endif
  void *priv, *func;
  struct Links entry;
};
_Static_assert(sizeof(struct Queue) == 3 * sizeof(Word),
               "qspinlock and aligned list");
_Static_assert(__builtin_offsetof(struct Wait, entry) == 3 * sizeof(Word),
               "wait entry");

extern void __init_waitqueue_head(struct Queue *, const char *, void *);
extern void __init_swait_queue_head(struct Queue *, const char *, void *);
extern int __wake_up(struct Queue *, unsigned, int, void *);
extern void __wake_up_sync(struct Queue *, unsigned);
extern void __wake_up_sync_key(struct Queue *, unsigned, void *);
extern void add_wait_queue(struct Queue *, struct Wait *);
extern void add_wait_queue_exclusive(struct Queue *, struct Wait *);
extern void add_wait_queue_priority(struct Queue *, struct Wait *);
extern int add_wait_queue_priority_exclusive(struct Queue *, struct Wait *);
extern void remove_wait_queue(struct Queue *, struct Wait *);

const struct Wait guest_readonly_wait = {0};
static Word key;

Word guest_wait_op(struct Queue *q, struct Wait *w, unsigned op, unsigned i) {
  if (op == 0)
    __init_waitqueue_head(q, "wait", &key);
  else if (op == 1)
    __init_swait_queue_head(q, "swait", &key);
  else if (op == 2)
    (void)__wake_up(q, 3, i, w);
  else if (op == 3)
    __wake_up_sync(q, 1);
  else if (op == 4)
    __wake_up_sync_key(q, 2, w);
  else if (op == 5)
    add_wait_queue(q, w);
  else if (op == 6)
    add_wait_queue_exclusive(q, w);
  else if (op == 7)
    add_wait_queue_priority(q, w);
  else if (op == 8)
    remove_wait_queue(q, w);
  else
    return add_wait_queue_priority_exclusive(q, w);
  return 0;
}

Word guest_wait_round_trip(unsigned priority, unsigned separate) {
#if defined(__i386__)
  struct Queue q = {42, {0, 0}};
  struct Wait a = {3, &q, &key, {&a.entry, &a.entry}};
  struct Wait b = {2, &q, &key, {0, 0}};
  struct Wait c = {4, &key, &q, {0, 0}};
#else
  struct Queue q = {42, 77, {0, 0}};
  struct Wait a = {3, 11, &q, &key, {&a.entry, &a.entry}};
  struct Wait b = {2, 13, &q, &key, {0, 0}};
  struct Wait c = {4, 17, &key, &q, {0, 0}};
#endif
  __init_swait_queue_head(&q, "swait", &key);
#if !defined(__i386__)
  if (q.pad != 77)
    return 1;
#endif
  if (q.lock || q.head.next != &q.head || q.head.prev != &q.head)
    return 1;
  __init_waitqueue_head(&q, "wait", &key);
  __wake_up_sync(&q, 3);
  __wake_up_sync_key(&q, 1, &c);
  add_wait_queue_exclusive(&q, &b);
  if (priority)
    add_wait_queue_priority(&q, &c);
  add_wait_queue(&q, &a);
  if (a.flags != 2 || b.flags != 3 || a.entry.next != &b.entry ||
      b.entry.prev != &a.entry || q.head.prev != &b.entry)
    return 2;
  if (priority) {
    if (q.head.next != &c.entry || c.entry.next != &a.entry ||
        a.entry.prev != &c.entry || c.flags != (4 | priority | !separate))
      return 3;
    remove_wait_queue(&q, &c);
  }
  if (q.head.next != &a.entry || a.entry.prev != &q.head)
    return 4;
  remove_wait_queue(&q, &a);
  remove_wait_queue(&q, &b);
  if ((Word)a.entry.next != (Word)0xdead000000000100ULL ||
      (Word)a.entry.prev != (Word)0xdead000000000122ULL)
    return 5;
  if (separate) {
    if (add_wait_queue_priority_exclusive(&q, &a) ||
        a.flags != (3 | priority) ||
        add_wait_queue_priority_exclusive(&q, &b) != -16 ||
        b.flags != (3 | priority) || q.head.prev != &a.entry ||
        (Word)b.entry.prev != (Word)0xdead000000000122ULL)
      return 6;
    remove_wait_queue(&q, &a);
    if (add_wait_queue_priority_exclusive(&q, &b))
      return 7;
    remove_wait_queue(&q, &b);
  }
#if !defined(__i386__)
  if (q.pad != 77 || a.pad != 11 || b.pad != 13 || c.pad != 17)
    return 8;
#endif
  if (q.head.next != &q.head || q.head.prev != &q.head || q.lock ||
      a.priv != &q || a.func != &key || b.priv != &q || b.func != &key ||
      c.priv != &key || c.func != &q)
    return 8;
  return 42;
}

Word guest_wake_count(void) {
  struct Queue q;
  __init_waitqueue_head(&q, "wait", &key);
  return __wake_up(&q, 3, 1, &q) + 42;
}
