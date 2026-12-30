//===- linux_kernel_cpuid.c - Explicit supervisor CPUID replies ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_cpuid\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

#if defined(__i386__) || defined(__x86_64__)
Word guest_cpuid(Word leaf, Word subleaf) {
  Word a = leaf, b, c = subleaf, d;
  unsigned char carry;
  __asm__ volatile("stc\n\tcpuid\n\tsetc %4"
                   : "+a"(a), "=b"(b), "+c"(c), "=d"(d), "=m"(carry)
                   :
                   : "cc");
  if (a != 64 || b != 128 || c != 3 || d != 32 || !carry)
    return 1;
  a = 7;
  c = 1;
  __asm__ volatile("clc\n\tcpuid\n\tsetc %4"
                   : "+a"(a), "=b"(b), "+c"(c), "=d"(d), "=m"(carry)
                   :
                   : "cc");
  return a == 0xfffffff0u && b == 0x80000001u && c == 9 && d == 42 && !carry
             ? 42
             : 2;
}
#endif

#if defined(__x86_64__)
typedef void (*Query)(unsigned *, unsigned *, unsigned *, unsigned *);
extern Query pv_ops[];
unsigned output[4] = {5, 20, 0, 22};

Word guest_pv_cpuid(Word mode) {
  unsigned *last = &output[3];
  if (mode == 1)
    last = &output[0];
  if (mode == 2)
    last = (unsigned *)0x1000;
  if (mode == 3)
    last = (unsigned *)pv_ops;
  if (mode == 4)
    last = (unsigned *)((char *)last + 1);
  pv_ops[mode == 5 ? 22 : 21](&output[0], &output[1], &output[2], last);
  return output[0] == 64 && output[1] == 128 && output[2] == 3 &&
                 output[3] == 32
             ? 42
             : 1;
}
#endif
