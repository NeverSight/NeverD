//===- linux_kernel_rwlock.c - Queued reader/writer lock fixture ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_rwlock\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct rwlock {
  volatile unsigned count, queue;
};
extern void _raw_read_lock(struct rwlock *);
extern void _raw_write_lock(struct rwlock *);
extern void _raw_read_unlock(struct rwlock *);
extern void _raw_write_unlock(struct rwlock *);
extern int _raw_read_trylock(struct rwlock *);
extern int _raw_write_trylock(struct rwlock *);
static const struct rwlock readonly;

Word guest_rwlock(Word mode) {
  // Four-byte alignment is sufficient even on LP64.
  struct {
    volatile unsigned before;
    struct rwlock lock;
    volatile unsigned after;
  } s __attribute__((aligned(8))) = {0x12345678, {0, 0}, 0x89abcdef};
  struct rwlock *a = &s.lock;
  if (mode == 0) {
    _raw_read_lock(a);
    if (a->count != 512 || !_raw_read_trylock(a) || a->count != 1024 ||
        _raw_write_trylock(a) || a->count != 1024)
      return 1;
    _raw_read_unlock(a);
    if (a->count != 512)
      return 2;
    _raw_read_unlock(a);
    if (a->count || !_raw_write_trylock(a) || a->count != 255 ||
        _raw_read_trylock(a) || _raw_write_trylock(a) || a->count != 255)
      return 3;
    _raw_write_unlock(a);
    _raw_write_lock(a);
    if (a->count != 255)
      return 4;
    _raw_write_unlock(a);
  } else if (mode == 1) {
    _raw_write_lock(a);
    _raw_read_lock(a);
  } else if (mode == 2) {
    _raw_read_lock(a);
    _raw_write_lock(a);
  } else if (mode == 3) {
    _raw_read_lock(a);
    _raw_write_unlock(a);
  } else if (mode == 4) {
    _raw_write_lock(a);
    _raw_read_unlock(a);
  } else if (mode == 5) {
    a->queue = 1;
    _raw_write_trylock(a);
  } else if (mode == 6) {
    a->count = 0xfffffe00u;
    _raw_read_lock(a);
  } else if (mode == 7) {
    a->count = 0x100;
    _raw_read_trylock(a);
  } else if (mode == 8) {
    _raw_write_lock((struct rwlock *)((char *)a + 1));
  } else if (mode == 9) {
    _raw_read_lock((struct rwlock *)&readonly);
  } else if (mode == 10) {
    _raw_read_lock(a);
  } else if (mode == 11) {
    _raw_read_unlock(a);
  } else if (mode == 12) {
    _raw_write_unlock(a);
  } else if (mode == 13) {
    a->count = 0x2ff;
    _raw_write_unlock(a);
  } else if (mode == 14) {
    // Simulate an inline reader. Helpers must preserve its reference.
    a->count = 1024;
    if (!_raw_read_trylock(a) || a->count != 1536)
      return 5;
    _raw_read_unlock(a);
    if (a->count != 1024)
      return 6;
    a->count = 0;
  } else if (mode == 15) {
    _raw_write_lock((struct rwlock *)4);
  }
  return !a->count && !a->queue && s.before == 0x12345678 &&
                 s.after == 0x89abcdef
             ? 42
             : 7;
}

extern Word _raw_read_lock_irqsave(struct rwlock *);
extern Word _raw_write_lock_irqsave(struct rwlock *);
extern void _raw_read_unlock_irqrestore(struct rwlock *, Word);
extern void _raw_write_unlock_irqrestore(struct rwlock *, Word);
extern void _raw_read_lock_irq(struct rwlock *);
extern void _raw_write_lock_irq(struct rwlock *);
extern void _raw_read_unlock_irq(struct rwlock *);
extern void _raw_write_unlock_irq(struct rwlock *);

static Word mask(void) {
  Word state;
#if defined(__x86_64__)
  __asm__ volatile("pushfq; popq %0" : "=r"(state) : : "memory");
  return state & 0x200;
#elif defined(__i386__)
  __asm__ volatile("pushfl; popl %0" : "=r"(state) : : "memory");
  return state & 0x200;
#else
  __asm__ volatile("mrs %0, daif" : "=r"(state) : : "memory");
  return ~state & 0xc0;
#endif
}

Word guest_rwlock_irq(void) {
  // Explicit volatile stores keep helper byte counts independent of whether
  // a compiler lowers aggregate initialization to external memset calls.
  struct rwlock a, b;
  a.count = 0;
  a.queue = 0;
  b.count = 0;
  b.queue = 0;
  _raw_read_lock_irq(&a);
  if (mask() || a.count != 512)
    return 1;
  _raw_read_unlock_irq(&a);
  Word original = mask();
  if (!original || a.count)
    return 2;
  Word before = _raw_write_lock_irqsave(&b);
  if (mask() || b.count != 255)
    return 3;
  Word nested = _raw_read_lock_irqsave(&a);
  if (mask() || a.count != 512)
    return 4;
  _raw_read_unlock_irqrestore(&a, nested);
  if (mask() || a.count)
    return 5;
  _raw_write_unlock_irqrestore(&b, before);
  if (mask() != original || b.count)
    return 6;
  _raw_write_lock_irq(&b);
  if (mask() || b.count != 255)
    return 7;
  _raw_write_unlock_irq(&b);
  return mask() == original && !a.queue && !b.queue && !b.count ? 42 : 8;
}
