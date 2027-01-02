//===- linux_kernel_softirq.c - Bottom-half nesting ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_softirq\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern void __local_bh_enable_ip(Word, unsigned);
extern void __local_bh_disable_ip(Word, unsigned);

#if defined(__x86_64__) || defined(__i386__)
#define Idle 0x80000000u
#if defined(__i386__)
#define Counter "%%fs:__preempt_count"
#else
#define Counter "%%gs:__preempt_count(%%rip)"
#endif
static unsigned count(unsigned offset) {
  unsigned value;
  __asm__ volatile("movl " Counter ", %0" : "=r"(value));
  return value;
}
static void set_count(unsigned offset, unsigned value) {
  __asm__ volatile("movl %0, " Counter ::"r"(value) : "memory");
}
#else
#define Idle 0u
static volatile unsigned *field(unsigned offset) {
  Word base;
  __asm__ volatile("mrs %0, sp_el0" : "=r"(base));
  return (volatile unsigned *)(base + offset);
}
static unsigned count(unsigned offset) {
  volatile unsigned *p = field(offset);
  return p[1] == 1 ? p[0] : ~0u;
}
static void set_count(unsigned offset, unsigned value) {
  *field(offset) = value;
}
#endif

int guest_bh(unsigned mode, unsigned offset) {
  const Word site = (Word)&guest_bh;
  if (mode == 1)
    __local_bh_enable_ip(site, 0x200);
  if (mode == 2)
    __local_bh_disable_ip(site, 0x100);
  if (mode == 3)
    set_count(offset, Idle | 0x10000);
  if (mode == 4)
    set_count(offset, Idle | 0xfe00);
  if (mode == 5)
    set_count(offset, Idle | 1);
  __local_bh_disable_ip(site, 0x200);
  if (count(offset) != (Idle | 0x200))
    return 1;
  // Production modules often inline the increment.
  set_count(offset, count(offset) + 0x200);
  __local_bh_enable_ip(site, 0x200);
  if (count(offset) != (Idle | 0x200))
    return 2;
  __local_bh_enable_ip(site, 0x200);
  return count(offset) == Idle ? 42 : 3;
}

struct bh_lock {
  volatile unsigned value, wait;
};
extern void _raw_spin_lock_bh(struct bh_lock *);
extern int _raw_spin_trylock_bh(struct bh_lock *);
extern void _raw_spin_unlock_bh(struct bh_lock *);
extern void _raw_read_lock_bh(struct bh_lock *);
extern void _raw_read_unlock_bh(struct bh_lock *);
extern void _raw_write_lock_bh(struct bh_lock *);
extern void _raw_write_unlock_bh(struct bh_lock *);

int guest_bh_locks(unsigned step, unsigned offset) {
  const Word site = (Word)&guest_bh_locks;
  struct bh_lock a = {0, 0x12345678}, b = {0, 0xabcdef}, rw = {0, 0};
  const unsigned locked = Idle + 0x200 + step;
  __local_bh_disable_ip(site, 0x200);
  _raw_spin_lock_bh(&a);
  if (count(offset) != locked || a.value != 1)
    return 1;
  if (_raw_spin_trylock_bh(&a) || count(offset) != locked || a.value != 1)
    return 2;
  if (!_raw_spin_trylock_bh(&b) || count(offset) != locked + step ||
      b.value != 1)
    return 3;
  _raw_spin_unlock_bh(&b);
  _raw_read_lock_bh(&rw);
  _raw_read_lock_bh(&rw);
  if (count(offset) != locked + 2 * step || rw.value != 0x400)
    return 4;
  _raw_read_unlock_bh(&rw);
  _raw_read_unlock_bh(&rw);
  _raw_write_lock_bh(&rw);
  if (count(offset) != locked + step || rw.value != 0xff)
    return 5;
  _raw_write_unlock_bh(&rw);
  _raw_spin_unlock_bh(&a);
  if (count(offset) != Idle + 0x200 || a.value || b.value || rw.value ||
      rw.wait || a.wait != 0x12345678 || b.wait != 0xabcdef)
    return 6;
  __local_bh_enable_ip(site, 0x200);
  if (count(offset) != Idle)
    return 7;
  // Model an inline lock/unlock pair whose final enable is out of line.
  set_count(offset, Idle + step);
  __local_bh_enable_ip(site, step);
  return count(offset) == Idle ? 42 : 8;
}

struct bh_lock bh_test_lock;
static const struct bh_lock bh_read_only;
int guest_bad_bh_lock(unsigned mode, unsigned offset, struct bh_lock *other) {
  switch (mode) {
  case 0:
    _raw_spin_lock_bh((struct bh_lock *)&bh_read_only);
    break;
  case 1:
    bh_test_lock.value = 1;
    _raw_spin_unlock_bh(&bh_test_lock);
    break;
  case 2:
    bh_test_lock.value = 1;
    _raw_spin_lock_bh(&bh_test_lock);
    break;
  case 3:
    set_count(offset, Idle + 0xfe00);
    _raw_spin_lock_bh(&bh_test_lock);
    break;
  case 4:
    bh_test_lock.wait = 1;
    _raw_read_lock_bh(&bh_test_lock);
    break;
  case 5:
    _raw_spin_lock_bh(other);
    break;
  case 6:
    bh_test_lock.value = 1;
    set_count(offset, Idle + 0x200);
    _raw_spin_unlock_bh(&bh_test_lock);
    break;
  }
  return 0;
}
