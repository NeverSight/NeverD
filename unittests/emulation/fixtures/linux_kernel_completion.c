//===- linux_kernel_completion.c - Immediate guest completions ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_completion\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Links {
  struct Links *next, *prev;
};
struct SimpleWait {
  unsigned lock;
#if !defined(__i386__)
  unsigned pad;
#endif
  struct Links head;
};
struct Completion {
  unsigned done;
#if !defined(__i386__)
  unsigned pad;
#endif
  struct SimpleWait wait;
};
_Static_assert(sizeof(struct Completion) == 4 * sizeof(Word), "completion");
_Static_assert(__builtin_offsetof(struct Completion, wait) == sizeof(Word),
               "swait");
#if defined(__i386__)
#define INITIAL_COMPLETION                                                     \
  {                                                                            \
    0, { 5, {0, 0} }                                                           \
  }
#else
#define INITIAL_COMPLETION                                                     \
  {                                                                            \
    0, 17, { 5, 23, {0, 0} }                                                   \
  }
#endif

extern void __init_swait_queue_head(struct SimpleWait *, const char *, void *);
extern void complete(struct Completion *);
extern void complete_all(struct Completion *);
extern _Bool try_wait_for_completion(struct Completion *);
extern _Bool completion_done(struct Completion *);
extern void wait_for_completion(struct Completion *);
extern Word wait_for_completion_timeout(struct Completion *, Word);
extern void wait_for_completion_io(struct Completion *);
extern Word wait_for_completion_io_timeout(struct Completion *, Word);
extern int wait_for_completion_interruptible(struct Completion *);
extern long wait_for_completion_interruptible_timeout(struct Completion *,
                                                      Word);
extern int wait_for_completion_killable(struct Completion *);
extern long wait_for_completion_killable_timeout(struct Completion *, Word);
extern int wait_for_completion_state(struct Completion *, unsigned);
static Word key;

Word guest_completion_op(struct Completion *c, unsigned op, Word timeout) {
  if (op == 0)
    __init_swait_queue_head(&c->wait, "wait", &key);
  else if (op == 1)
    complete(c);
  else if (op == 2)
    complete_all(c);
  else if (op == 3)
    return try_wait_for_completion(c);
  else if (op == 4)
    return completion_done(c);
  else if (op == 5)
    wait_for_completion(c);
  else if (op == 6)
    return wait_for_completion_timeout(c, timeout);
  else if (op == 7)
    wait_for_completion_io(c);
  else if (op == 8)
    return wait_for_completion_io_timeout(c, timeout);
  else if (op == 9)
    return wait_for_completion_interruptible(c);
  else if (op == 10)
    return wait_for_completion_interruptible_timeout(c, timeout);
  else if (op == 11)
    return wait_for_completion_killable(c);
  else if (op == 12)
    return wait_for_completion_killable_timeout(c, timeout);
  else
    return wait_for_completion_state(c, 2);
  return 0;
}

static Word irqs_disabled(void) {
  Word flags;
#if defined(__x86_64__) || defined(__i386__)
  __asm__ volatile("pushf; pop %0" : "=r"(flags) : : "memory");
  return !(flags & 0x200);
#elif defined(__aarch64__)
  __asm__ volatile("mrs %0, daif" : "=r"(flags) : : "memory");
  return flags & 0xc0;
#else
#error Unsupported kernel fixture architecture
#endif
}

Word guest_completion_timeout(Word mode) {
  struct Completion c = INITIAL_COMPLETION;
  __init_swait_queue_head(&c.wait, "wait", &key);
  if (mode == 1)
    c.wait.head.prev = 0;
  if (mode == 2)
    return wait_for_completion_interruptible_timeout(&c, 10);
  if (mode == 3)
    return wait_for_completion_timeout(&c, (~(Word)0) >> 1);
  if (wait_for_completion_timeout(&c, 100) ||
      wait_for_completion_io_timeout(&c, 0) || c.done ||
      c.wait.head.next != &c.wait.head || c.wait.head.prev != &c.wait.head)
    return 1;
  complete(&c);
  return wait_for_completion_timeout(&c, 42);
}

Word guest_completion_round_trip(void) {
  struct Completion c = INITIAL_COMPLETION;
  Word before = irqs_disabled();
  __init_swait_queue_head(&c.wait, "wait", &key);
  if (completion_done(&c) || try_wait_for_completion(&c))
    return 1;
  complete(&c);
  complete(&c);
  if (!completion_done(&c) || c.done != 2 || !try_wait_for_completion(&c) ||
      c.done != 1 || irqs_disabled() != before)
    return 2;
  if (wait_for_completion_timeout(&c, 0) != 1 || c.done || irqs_disabled())
    return 3;
  complete_all(&c);
  if (!completion_done(&c) || !try_wait_for_completion(&c) || c.done != ~0u)
    return 4;
  const Word timeout = (1UL << (sizeof(Word) * 8 - 2)) + 9;
  if (wait_for_completion_io_timeout(&c, timeout) != timeout ||
      wait_for_completion_interruptible_timeout(&c, 17) != 17 ||
      wait_for_completion_killable_timeout(&c, 0) != 1)
    return 5;
  wait_for_completion(&c);
  wait_for_completion_io(&c);
  if (wait_for_completion_interruptible(&c) ||
      wait_for_completion_killable(&c) || wait_for_completion_state(&c, 2))
    return 6;
#if !defined(__i386__)
  if (c.pad != 17 || c.wait.pad != 23)
    return 7;
#endif
  if (c.done != ~0u || c.wait.lock || c.wait.head.next != &c.wait.head ||
      c.wait.head.prev != &c.wait.head)
    return 7;
  c.done = ~0u - 1;
  complete(&c);
  complete(&c);
  return c.done == ~0u ? 42 : 8;
}
