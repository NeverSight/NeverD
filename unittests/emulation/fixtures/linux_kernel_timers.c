//===- linux_kernel_timers.c - Stopped timer wheel fixtures --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_timers\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern volatile Word jiffies;
struct timer {
  struct timer *next, **pprev;
  Word expires;
  void (*function)(struct timer *);
  unsigned flags;
};
extern void init_timer_key(struct timer *, void (*)(struct timer *), unsigned,
                           const char *, void *);
extern void timer_init_key(struct timer *, void (*)(struct timer *), unsigned,
                           const char *, void *);
extern void add_timer(struct timer *);
extern int mod_timer(struct timer *, Word);
extern int mod_timer_pending(struct timer *, Word);
extern int timer_reduce(struct timer *, Word);
extern int timer_delete_sync(struct timer *);
extern int del_timer_sync(struct timer *);
extern int timer_shutdown_sync(struct timer *);
static volatile Word callbacks;
static void fire(struct timer *t) { callbacks += (Word)t; }
static void wrong(struct timer *t) { callbacks -= (Word)t; }

static struct timer first, third;
static struct timer second = {.next = (void *)0x300, .function = fire};
static struct timer fourth = {.next = (void *)0x300, .function = fire};

static int exercise(Word mode) {
  Word early = jiffies + 250, late = jiffies + 750;
  init_timer_key(&first, mode == 2 ? wrong : fire, mode == 3, 0, 0);
  timer_init_key(&third, fire, 0, 0, 0);
  if (first.function != fire || third.function != fire ||
      mod_timer_pending(&first, early) || timer_delete_sync(&third))
    return -1;
  first.expires = early;
  add_timer(&first);
  if (mode == 1)
    add_timer(&first);
  if (mode == 4)
    first.expires++;
  if (mod_timer(&second, early) || timer_reduce(&third, early) ||
      mod_timer(&fourth, late))
    return -2;
  // The first three share a bucket. A same-bucket change keeps list order.
  if (!mod_timer_pending(&second, early + 1) || !timer_reduce(&second, late) ||
      second.expires != early + 1 || third.next != &second ||
      second.pprev != &third.next || second.next != &first ||
      first.pprev != &second.next || first.next)
    return -3;
  if (mode == 5)
    first.pprev = 0;
  if (mode == 6)
    *fourth.pprev = 0;
  if (mode == 7)
    return mod_timer(&second, jiffies - 1);
  // Move the middle node to a different, already populated bucket.
  if (!mod_timer(&second, late) || second.next != &fourth ||
      fourth.pprev != &second.next || third.next != &first ||
      first.pprev != &third.next || !third.pprev || !second.pprev ||
      *third.pprev != &third || *second.pprev != &second)
    return -4;
  return callbacks ? -5 : 0;
}

extern Word round_jiffies(Word);
extern Word round_jiffies_up(Word);
extern Word round_jiffies_relative(Word);
extern Word round_jiffies_up_relative(Word);
Word guest_round(Word op, Word ticks) {
  if (!op)
    return round_jiffies(ticks);
  if (op == 1)
    return round_jiffies_up(ticks);
  if (op == 2)
    return round_jiffies_relative(ticks);
  return round_jiffies_up_relative(ticks);
}

int guest_timer_error(Word mode) { return exercise(mode); }
int init_module(void) { return exercise(0); }
static volatile Word cleanup_status;
void cleanup_module(void) {
  if (!del_timer_sync(&third) || third.pprev || (Word)third.next != 0x122 ||
      !timer_shutdown_sync(&fourth) || fourth.function ||
      mod_timer(&fourth, jiffies + 100) || fourth.pprev ||
      !timer_reduce(&second, jiffies + 250) || second.next != &first ||
      first.pprev != &second.next || !timer_delete_sync(&first) ||
      timer_delete_sync(&first) || !timer_delete_sync(&second) || callbacks)
    return;
  cleanup_status = 42;
}
