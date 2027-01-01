//===- linux_kernel_delayed_work.c - Pending work and embedded timers -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef _Bool Bool;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_delayed_work\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct work {
  Word data;
  void *next, *prev;
  void (*function)(struct work *);
};
struct timer {
  struct timer *next, **pprev;
  Word expires;
  void (*function)(struct timer *);
  unsigned flags;
};
struct delayed {
  struct work work;
  struct timer timer;
  void *queue;
  int cpu;
};
#define NoPool ((Word)0x7fffffff << 5)
#define NewNoPool ((Word)0x7fffffff << 21)
#define IRQSafe 0x200000U
#define Deferrable 0x80000U
#define Unbound 32
#define Queue ((void *)0x4b000000UL)
extern Bool queue_delayed_work_on(int, void *, void *, Word);
extern Bool mod_delayed_work_on(int, void *, void *, Word);
extern Bool cancel_delayed_work_sync(void *);
extern Bool cancel_delayed_work(void *);
extern Bool flush_delayed_work(void *);
extern Bool cancel_work_sync(struct work *);
extern void delayed_work_timer_fn(struct timer *);
extern void init_timer_key(struct timer *, void (*)(struct timer *), unsigned,
                           const char *, void *);
extern void timer_init_key(struct timer *, void (*)(struct timer *), unsigned,
                           const char *, void *);
extern int mod_timer(struct timer *, Word);
extern int timer_delete_sync(struct timer *);
static volatile unsigned events;
static void worker(struct work *w) { ++events; }
static void other(struct work *w) { events += 2; }
static void tick(struct timer *t) { events += 4; }

#define Work(var, value) {value, &var.work.next, &var.work.next, worker}
#define Timer(flags) {(struct timer *)0x300, 0, 0, delayed_work_timer_fn, flags}
static struct delayed first = {Work(first, NoPool), Timer(IRQSafe)};
static struct delayed second;
static struct delayed quiet = {Work(quiet, NewNoPool),
                               Timer(IRQSafe | Deferrable)};
static struct timer regular;

static void setup(unsigned flags, Bool bad) {
  second.work.data = NewNoPool;
  second.work.next = second.work.prev = &second.work.next;
  second.work.function = worker;
  init_timer_key(&second.timer, bad ? tick : delayed_work_timer_fn, flags, 0,
                 0);
}

static Bool add(void *p, Word delay) {
  return queue_delayed_work_on(Unbound, Queue, p, delay);
}
static Bool modify(void *p, Word delay) {
  return mod_delayed_work_on(Unbound, Queue, p, delay);
}
static int lifecycle(Word now) {
  if (cancel_delayed_work(&first) || !add(&first, 5) ||
      first.work.data != (NoPool | 1) || !first.timer.pprev ||
      *first.timer.pprev != &first.timer || first.timer.expires != now + 5 ||
      first.queue != Queue || first.cpu != Unbound)
    return 1;
  if (add(&first, 7) || first.timer.expires != now + 5 || !modify(&first, 9) ||
      first.timer.expires != now + 9 || !cancel_delayed_work_sync(&first) ||
      first.timer.pprev || first.timer.next != (struct timer *)0x122 ||
      first.work.data != NoPool)
    return 2;
  if (modify(&first, 8) || !modify(&first, 0) || first.timer.pprev ||
      first.timer.expires != now + 8 || first.work.data != (NoPool | 1) ||
      !cancel_delayed_work(&first) || cancel_delayed_work_sync(&first))
    return 3;
  return !events && !flush_delayed_work(&first) ? 42 : 4;
}

static int adjacent(Word now) {
  setup(IRQSafe, 0);
  if (!add(&first, 7) || !add(&second, 7) ||
      second.timer.next != &first.timer ||
      first.timer.pprev != &second.timer.next ||
      *second.timer.pprev != &second.timer)
    return 5;
  if (!modify(&first, 7) || first.timer.next != &second.timer ||
      second.timer.pprev != &first.timer.next ||
      *first.timer.pprev != &first.timer)
    return 6;
  if (!modify(&second, 9) || first.timer.next || second.timer.next ||
      second.timer.expires != now + 9 || first.timer.expires != now + 7)
    return 7;
  if (!cancel_delayed_work(&second) || !cancel_delayed_work_sync(&first))
    return 8;
  return 42;
}

static int mixed(Word now) {
  timer_init_key(&regular, tick, 0, 0, 0);
  if (mod_timer(&regular, now + 6) || !add(&first, 6) ||
      regular.pprev != &first.timer.next || first.timer.next != &regular ||
      !add(&quiet, 6) || quiet.timer.next ||
      !(quiet.timer.flags & Deferrable) ||
      first.timer.pprev == quiet.timer.pprev)
    return 9;
  if (!cancel_delayed_work_sync(&first) || *regular.pprev != &regular ||
      !cancel_delayed_work(&quiet) || !timer_delete_sync(&regular))
    return 10;
  return events ? 11 : 42;
}

#if __SIZEOF_POINTER__ == 8
static struct {
  struct work work;
  Word work_reserved[2];
  struct timer timer;
  Word timer_reserved[2];
  void *queue;
  int cpu;
  unsigned sentinel;
  Word tail[2];
} legacy = {Work(legacy, NoPool), {12, 34}, Timer(IRQSafe), {0, 0}, 0, 0,
            0x1234abcd,           {56, 78}};
static struct {
  struct delayed item;
  Word tail[2];
} newer = {{Work(newer.item, NewNoPool), Timer(IRQSafe)}, {90, 12}};
static int android(Word now, Bool old) {
  if (old) {
    if (!add(&legacy, 100) || legacy.timer.expires != now + 100 ||
        legacy.cpu != Unbound || legacy.queue != Queue ||
        !cancel_delayed_work_sync(&legacy) || legacy.work_reserved[0] != 12 ||
        legacy.work_reserved[1] != 34 || legacy.timer_reserved[0] ||
        legacy.timer_reserved[1] || legacy.sentinel != 0x1234abcd ||
        legacy.tail[0] != 56 || legacy.tail[1] != 78)
      return 12;
  } else if (!add(&newer, 100) || newer.item.timer.expires != now + 100 ||
             newer.item.cpu != Unbound || newer.item.queue != Queue ||
             !cancel_delayed_work_sync(&newer) || newer.tail[0] != 90 ||
             newer.tail[1] != 12)
    return 13;
  return 42;
}
#endif

// The device is supplied by the caller and lives outside the module.
// Leave the unrelated fields around the member intact.
int guest_embedded(void *device, Word offset, Word now, Word shift) {
  struct delayed *item = (struct delayed *)((unsigned char *)device + offset);
  Word expected = (Word)0x7fffffff << shift;
  if (item->work.data != expected || item->work.next != &item->work.next ||
      item->work.prev != &item->work.next || item->work.function != worker ||
      item->timer.next || item->timer.pprev ||
      item->timer.function != delayed_work_timer_fn ||
      item->timer.flags != IRQSafe)
    return 20;
  if (!add(item, 6) || item->work.data != (expected | 1) ||
      item->timer.expires != now + 6 || !item->timer.pprev ||
      *item->timer.pprev != &item->timer || item->queue != Queue ||
      item->cpu != Unbound)
    return 21;
  if (!cancel_delayed_work_sync(item) || item->timer.pprev ||
      item->work.data != expected)
    return 22;
  return events ? 23 : 42;
}

int guest_delayed(Word mode, Word now) {
  if (mode == 0)
    return lifecycle(now);
  if (mode == 1) {
    setup(IRQSafe, 0);
    if (!add(&second, 5) || !second.timer.pprev ||
        second.timer.expires != now + 5)
      return 14;
    return 42;
  }
  if (mode == 2) {
    setup(IRQSafe, 0);
    if (!add(&second, 0) || second.timer.pprev || second.queue || second.cpu ||
        second.timer.expires || second.work.data != (NewNoPool | 1) ||
        !cancel_delayed_work(&second))
      return 15;
    return 42;
  }
  if (mode == 3)
    return adjacent(now);
  if (mode == 4)
    return mixed(now);
#if __SIZEOF_POINTER__ == 8
  if (mode == 5 || mode == 6)
    return android(now, mode == 5);
#endif
  if (mode == 7)
    return cancel_work_sync(&first.work);
  if (mode == 8)
    return cancel_delayed_work_sync(&first);
  if (mode == 9)
    return queue_delayed_work_on(2, Queue, &first, 6);
  if (mode == 10)
    return queue_delayed_work_on(Unbound, &second, &first, 6);
  if (mode == 11)
    return add(&first, 0x4000000);
  if (mode == 12 || mode == 13) {
    setup(mode == 12 ? 0 : IRQSafe, mode == 13);
    return 16;
  }
  if (mode == 14)
    return mod_timer(&first.timer, now + 1);
  if (mode == 15)
    return add(&second, 1);
  if (mode == 16)
    first.work.function = other;
  if (mode == 17)
    first.timer.function = tick;
  if (!add(&first, 6))
    return 17;
  if (mode == 18)
    return flush_delayed_work(&first);
  if (mode == 19)
    first.timer.flags ^= 1;
  if (mode == 20)
    first.cpu++;
  if (mode == 21)
    first.queue = 0;
  if (mode == 22)
    first.timer.next = &first.timer;
  if (mode == 23)
    first.work.data = NoPool;
  if (mode == 24)
    return modify(&first, 0x4000000);
  if (mode == 25) {
    setup(IRQSafe, 0);
    first.timer.expires++;
    return add(&second, 6);
  }
  if (mode == 26) {
    setup(IRQSafe, 0);
    return modify(&second, 6) || second.timer.next != &first.timer ? 18 : 42;
  }
  if (mode == 27)
    return 42;
  return cancel_delayed_work_sync(&first);
}
