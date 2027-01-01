//===- linux_kernel_i386.c - i386 module calls and REL fields ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=guest_i386\0depends=";
extern void *memmove(void *, const void *, Word);
extern Word strlen(const char *);
extern int strcmp(const char *, const char *);
extern int printk(const char *, ...);

static char letters[12] = "ABCDEF";
static char *volatile start = letters + 1;
volatile Word phase;

static Word answer(void) { return 42; }
static Word (*volatile next)(void) = answer;

__attribute__((noinline)) Word dispatch(void) {
  Word value;
  __asm__ volatile("call __x86_indirect_thunk_eax"
                   : "=a"(value)
                   : "a"(next)
                   : "ecx", "edx", "cc", "memory");
  return value;
}

Word compare(void) { return strcmp("A", "B"); }
int variadic(void) { return printk("%u", 42); }
section(".init.text") int init_module(void) {
  if (strlen(start) != 5 || memmove(start, letters, 4) != start ||
      strcmp(letters, "AABCDF") || dispatch() != 42)
    return -22;
  phase = 1;
  return 0;
}
section(".exit.text") void cleanup_module(void) { phase += 41; }
section(".gnu.linkonce.this_module") int (*__this_module)(void) = init_module;
