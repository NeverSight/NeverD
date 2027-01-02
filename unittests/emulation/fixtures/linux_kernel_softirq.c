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
