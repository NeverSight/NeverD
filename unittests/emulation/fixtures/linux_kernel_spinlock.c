//===- linux_kernel_spinlock.c - Single caller in checked guest memory ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_spinlock\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct raw_lock {
  volatile unsigned value;
  volatile unsigned guard;
};
extern Word _raw_spin_lock_irqsave(struct raw_lock *);
extern void _raw_spin_unlock_irqrestore(struct raw_lock *, Word);
extern void _raw_spin_lock_irq(struct raw_lock *);
extern void _raw_spin_unlock_irq(struct raw_lock *);
extern void _raw_spin_lock(struct raw_lock *);
extern void _raw_spin_unlock(struct raw_lock *);
extern int _raw_spin_trylock(struct raw_lock *);
extern void _raw_spin_lock_bh(struct raw_lock *);
extern void _raw_spin_unlock_bh(struct raw_lock *);

static const struct raw_lock read_only;

Word guest_spin_at(Word address) {
  struct raw_lock a = {0, 0x12345678};
  Word saved = ((Word (*)(struct raw_lock *))address)(&a);
  if (a.value != 1)
    return 1;
  _raw_spin_unlock_irqrestore(&a, saved);
  return !a.value && a.guard == 0x12345678 ? 42 : 0;
}

static Word mask(void) {
  Word state;
#if defined(__x86_64__)
  __asm__ volatile("pushfq; popq %0" : "=r"(state) : : "memory");
#elif defined(__i386__)
  __asm__ volatile("pushfl; popl %0" : "=r"(state) : : "memory");
#else
  __asm__ volatile("mrs %0, daif" : "=r"(state) : : "memory");
#endif
  return state;
}
static _Bool enabled(Word state) {
#if defined(__x86_64__) || defined(__i386__)
  return (state & 0x200) != 0;
#else
  return (state & 0xc0) == 0;
#endif
}

Word guest_spinlock(Word mode, Word address) {
  struct raw_lock a = {0, 0x12345678}, b = {0, 0x9abcdef0};
  if (mode == 0) {
    // Force a known enabled outer mask and a disabled inner one.
    Word initial = mask();
#if defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("sti" : : : "memory");
#else
    __asm__ volatile("msr daifclr, #3" : : : "memory");
#endif
    Word first = _raw_spin_lock_irqsave(&a);
    if (!enabled(first) || enabled(mask()) || a.value != 1)
      return 1;
    Word second = _raw_spin_lock_irqsave(&b);
    if (enabled(second) || enabled(mask()) || b.value != 1)
      return 2;
    _raw_spin_unlock_irqrestore(&b, second);
    if (enabled(mask()) || b.value || a.value != 1)
      return 3;
    _raw_spin_unlock_irqrestore(&a, first);
    if (!enabled(mask()))
      return 4;
#if defined(__x86_64__)
    __asm__ volatile("pushq %0; popfq" : : "r"(initial) : "cc", "memory");
#elif defined(__i386__)
    __asm__ volatile("pushl %0; popfl" : : "r"(initial) : "cc", "memory");
#else
    __asm__ volatile("msr daif, %0" : : "r"(initial) : "memory");
#endif
  } else if (mode == 1) {
    if (!_raw_spin_trylock(&a) || a.value != 1 || _raw_spin_trylock(&a))
      return 5;
    _raw_spin_unlock(&a);
    _raw_spin_lock(&a);
    if (a.value != 1)
      return 6;
    _raw_spin_unlock(&a);
  } else if (mode == 2) {
    _raw_spin_lock_irq(&a);
    if (enabled(mask()) || a.value != 1)
      return 7;
    _raw_spin_unlock_irq(&a);
    if (!enabled(mask()))
      return 8;
  } else if (mode == 3) {
    _raw_spin_lock((struct raw_lock *)address);
  } else if (mode == 4) {
    _raw_spin_lock((struct raw_lock *)&read_only);
  } else if (mode == 5) {
    _raw_spin_lock(&a);
    _raw_spin_lock(&a);
  } else if (mode == 6) {
    _raw_spin_unlock(&a);
  } else if (mode == 7) {
    a.value = 0x101;
    _raw_spin_unlock(&a);
  } else if (mode == 8) {
    _raw_spin_lock_bh(&a);
    _raw_spin_unlock_bh(&a);
  } else {
    return 9;
  }
  return !a.value && !b.value && a.guard == 0x12345678 && b.guard == 0x9abcdef0
             ? 42
             : 0;
}
