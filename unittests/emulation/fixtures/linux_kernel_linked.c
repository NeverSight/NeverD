//===- linux_kernel_linked.c - Linked supervisor call fixture -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section("__ex_table") static const Word exceptions[] = {0};
section(".altinstructions") static const Word alternatives[] = {0};
section(".init.text") void boot_only(void) { __builtin_trap(); }
// The public data name exists only in the final export table.
volatile Word storage = 17;
Word accumulate(Word x, Word y) {
  storage += x * 3 + y;
  return storage;
}

// Used by the same CLI smoke check as distribution kernels.
Word int_sqrt(Word value) {
  Word lo = 0, hi = 1UL << (sizeof(Word) * 4);
  while (hi - lo > 1) {
    Word mid = (lo + hi) >> 1;
    if (mid * mid > value)
      hi = mid;
    else
      lo = mid;
  }
  return lo;
}

// Independently compiled 250 Hz calls for the public CLI check.
Word clock_t_to_jiffies(Word value) { return value * 5 / 2; }
Word __msecs_to_jiffies(unsigned value) {
  if ((int)value < 0)
    return (__LONG_MAX__ >> 1) - 1;
  return (value + 3UL) / 4;
}
Word __usecs_to_jiffies(unsigned value) { return (value + 3999UL) / 4000; }

typedef unsigned long long U64;
U64 jiffies64_to_nsecs(U64 ticks) { return ticks * 4000000ULL; }

#if defined(__i386__)
U64 spill_pair(Word a, Word b, U64 c, Word d) {
  return (((U64)a << 32) | b) + c - d;
}
U64 pair_buffer(Word a, U64 b, U64 *out) {
  *out = b + a;
  return ~*out;
}
Word mix_words(Word a, Word b, Word c, Word d, Word e, Word f) {
  return a + 3 * b + 5 * c + 7 * d + 11 * e + 13 * f;
}
Word increment_word(Word *p, Word n) {
  *p += n;
  return *p;
}
#endif

// Use a different implementation from the kernels under test. In particular,
// the 64-bit entry also checks i386 arguments spanning two registers.
unsigned __sw_hweight32(unsigned value) {
  unsigned count = 0;
  while (value) {
    value &= value - 1;
    ++count;
  }
  return count;
}

Word __sw_hweight64(unsigned long long value) {
  Word count = 0;
  for (; value; value >>= 1)
    count += value & 1;
  return count;
}

// Absolute i386 or PREL32 fields, with independently verifiable versions.
section("__ksymtab_strings") const
    char kernel_names[] = "accumulate\0int_sqrt\0total";
section("__kcrctab") const
    unsigned kernel_versions[] = {0x12345678, 0x17324125, 0x89abcdef};
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#if defined(__i386__)
        ".long accumulate, kernel_names, 0\n"
        ".long int_sqrt, kernel_names + 11, 0\n"
        ".long storage, kernel_names + 20, 0\n"
#else
        ".long accumulate - ., kernel_names - ., 0\n"
        ".long int_sqrt - ., kernel_names + 11 - ., 0\n"
        ".long storage - ., kernel_names + 20 - ., 0\n"
#endif
        ".popsection\n");
