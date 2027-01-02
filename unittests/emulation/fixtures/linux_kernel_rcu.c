//===- linux_kernel_rcu.c - Guest PREEMPT_RCU read-side sections --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_rcu\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Task {
  unsigned prefix[4];
  volatile int depth;
  volatile unsigned special;
  unsigned suffix;
};

extern void __rcu_read_lock(void);
extern void __rcu_read_unlock(void);

Word guest_rcu(Word address, unsigned mode) {
  struct Task *t = (struct Task *)address;
#ifdef __aarch64__
  if (!address)
    __asm__ volatile("mrs %0, sp_el0" : "=r"(t));
#endif
  if (mode == 1) {
    __rcu_read_unlock();
    return 1;
  }
  if (mode == 2)
    t->depth = 0x3fffffff;
  if (mode == 3)
    t->depth = -1;
  __rcu_read_lock();
  if (t->depth != 1)
    return 2;
  __rcu_read_lock();
  if (t->depth != 2)
    return 3;
  t->special = 1;
  __rcu_read_unlock();
  if (t->depth != 1 || t->special != 1)
    return 4;
  if (mode != 4)
    t->special = 0;
  __rcu_read_unlock();
  return !t->depth && !t->special && !t->prefix[3] && !t->suffix ? 42 : 5;
}
