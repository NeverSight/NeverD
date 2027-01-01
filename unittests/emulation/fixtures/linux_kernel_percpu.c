//===- linux_kernel_percpu.c - CPU-local storage --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))

#ifdef PROVIDER
section(".init.text") void boot_only(void) { __builtin_trap(); }
section("__ex_table") static const Word exceptions[] = {0};
section(".data..percpu") volatile Word kernel_ticks = 35;
volatile Word end_data = 1;
section("__ksymtab_strings") const char tick_name[] = "kernel_ticks";
section("__kcrctab") const unsigned tick_version = 0x11228384;
// A linked BTF DATASEC records the variable's offset, including the
// linker's 64-byte prefix. The variable points at type ID 1 (Word).
#define NAMES "\0word\0kernel_ticks\0.data..percpu"
section(".BTF") static const struct {
  unsigned header[6], word[4], variable[4], storage[6];
  char strings[sizeof(NAMES)];
} tick_types = {{0x1eb9f, 24, 0, 56, 56, sizeof(NAMES)},
                {1, 0x01000000, sizeof(Word), 8 * sizeof(Word)},
                {6, 0x0e000000, 1, 1},
                {19, 0x0f000001, 64 + sizeof(Word), 2, 64, sizeof(Word)},
                NAMES};
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#ifdef __i386__
        ".long kernel_ticks, tick_name, 0\n"
#else
        ".long kernel_ticks - ., tick_name - ., 0\n"
#endif
        ".popsection\n");
#else
section(".modinfo") static const
    char info[] = "vermagic=6.1.0-neverd\0name=ticks\0depends=";
section("__versions") static const struct {
  Word version;
  char name[64 - sizeof(Word)];
} expected[] = {{0x11228384, "kernel_ticks"}};
section(".init.text") int init_module(void) { return 0; }
section(".gnu.linkonce.this_module") int (*__this_module)(void) = init_module;
section("__ksymtab_strings") const char add_name[] = "add_ticks";
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#ifdef __i386__
        ".long add_ticks, add_name, 0\n"
#else
        ".long add_ticks - ., add_name - ., 0\n"
#endif
        ".popsection\n");
#endif

Word add_ticks(Word amount) {
#ifdef __aarch64__
  extern volatile Word kernel_ticks;
  Word offset;
  __asm__ volatile("mrs %0, tpidr_el1" : "=r"(offset));
  volatile Word *ticks = (volatile Word *)((Word)&kernel_ticks + offset);
  *ticks += amount;
  return *ticks;
#elif defined(__i386__)
  Word result;
  __asm__ volatile("addl %1, %%fs:kernel_ticks\n\t"
                   "movl %%fs:kernel_ticks, %0"
                   : "=r"(result)
                   : "r"(amount)
                   : "memory", "cc");
  return result;
#else
  Word result;
  __asm__ volatile("addq %1, %%gs:kernel_ticks(%%rip)\n\t"
                   "movq %%gs:kernel_ticks(%%rip), %0"
                   : "=r"(result)
                   : "r"(amount)
                   : "memory", "cc");
  return result;
#endif
}
