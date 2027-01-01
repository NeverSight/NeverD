//===- linux_kernel_irq.c - Guest interrupt mask save and restore --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_irq\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

// Freestanding guest code. Only run in the checked kernel environment.
Word guest_irq_masks(void) {
  Word before, disabled, enabled, after;
#if defined(__x86_64__) || defined(__i386__)
  __asm__ volatile("pushf; pop %0\n\t"
                   "cli; pushf; pop %1\n\t"
                   "sti; pushf; pop %2\n\t"
                   "push %0; popf; pushf; pop %3"
                   : "=&r"(before), "=&r"(disabled), "=&r"(enabled), "=r"(after)
                   :
                   : "cc", "memory");
  const Word mask = 1UL << 9;
  return before == after && disabled == (before & ~mask) &&
                 enabled == (before | mask)
             ? 42
             : 0;
#elif defined(__aarch64__)
  __asm__ volatile("mrs %0, daif\n\t"
                   "msr daifset, #3\n\t"
                   "mrs %1, daif\n\t"
                   "msr daifclr, #3\n\t"
                   "mrs %2, daif\n\t"
                   "msr daif, %0\n\t"
                   "mrs %3, daif"
                   : "=&r"(before), "=&r"(disabled), "=&r"(enabled), "=r"(after)
                   :
                   : "memory");
  const Word mask = 3UL << 6;
  return before == after && disabled == (before | mask) &&
                 enabled == (before & ~mask)
             ? 42
             : 0;
#else
#error Unsupported kernel fixture architecture
#endif
}
