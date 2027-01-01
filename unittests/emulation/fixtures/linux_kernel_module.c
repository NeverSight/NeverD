//===- linux_kernel_module.c - Original freestanding test object ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
// The tiny descriptor has no host kernel layout. Tests only use guest RAM.
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=guest_counter";
extern Word ktime_get_ns(void);
extern void *memmove(void *, const void *, Word);
extern Word unavailable_provider(Word);

volatile Word guest_state = 35;
static volatile Word *volatile pointer = &guest_state;
static volatile Word zeroed;
__attribute__((noinline)) Word guest_add(Word a, Word b) {
  return *pointer + a + b + zeroed;
}
section(".init.text") int init_module(void) {
  Word now = ktime_get_ns();
  if (!now)
    return -22;
  *pointer = guest_add(now, 0);
  return 0;
}
section(".exit.text") void cleanup_module(void) { *pointer = 123; }
section(".gnu.linkonce.this_module") struct {
  int (*initialize)(void);
  void (*cleanup)(void);
} __this_module = {init_module, cleanup_module};

Word guest_move(void *dst, const void *src, Word n) {
  return memmove(dst, src, n) == dst ? n : 0;
}
Word guest_missing(Word value) { return unavailable_provider(value); }
Word guest_loop(void) {
  while (guest_state)
    ++zeroed;
  return zeroed;
}

extern void *__kmalloc(Word, unsigned);
extern void *__kmalloc_noprof(Word, unsigned);
extern void kfree(const void *);
extern void kfree_sensitive(const void *);
extern void *kmemdup(const void *, Word, unsigned);
extern char *kstrdup(const char *, unsigned);
extern int memcmp(const void *, const void *, Word);
extern void *memchr(const void *, int, Word);
extern Word strlen(const char *);
extern Word strnlen(const char *, Word);
extern int strcmp(const char *, const char *);
extern int strncmp(const char *, const char *, Word);
extern long sized_strscpy(char *, const char *, Word);
extern int _printk(const char *, ...);
extern int snprintf(char *, Word, const char *, ...);
extern int scnprintf(char *, Word, const char *, ...);

Word guest_heap(void) {
  unsigned char *a = __kmalloc(17, 0);
  unsigned char *b = __kmalloc_noprof(32, 0x100);
  if (!a || !b || a[16] != 0xa5 || b[31] != 0 || (Word)b % 32)
    return 1;
  if (__kmalloc(4096, 0) != 0)
    return 2;
  kfree_sensitive(a);
  kfree(b);
  void *c = __kmalloc(4096, 0x100);
  if (!c || ((Word)c & 4095))
    return 3;
  kfree(c);
  void *empty = __kmalloc(0, 0);
  if ((Word)empty != 16)
    return 4;
  kfree(empty);
  kfree(0);

  char *text = kstrdup("kernel", 0);
  char *copy = kmemdup(text, 7, 0);
  if (!text || !copy || memcmp(copy, text, 7) || strcmp(text, "kernel") ||
      strlen(text) != 6 || strnlen(copy, 3) != 3 ||
      strncmp(copy, "kernels", 6) || memchr(copy, 'r', 6) != copy + 2)
    return 5;
  if (sized_strscpy(copy, text, 5) != -7 || strcmp(copy, "kern"))
    return 6;
  kfree(text);
  kfree_sensitive(copy);
  return 0;
}

Word guest_double_free(void) {
  void *p = __kmalloc(8, 0);
  kfree(p);
  kfree(p);
  return 1;
}

Word guest_log(void) {
  char buf[6];
  if (snprintf(buf, sizeof(buf), "%s-%.2d", "linux", 7) != 8 ||
      strcmp(buf, "linux") || scnprintf(buf, 6, "%s", "kernel") != 5 ||
      strcmp(buf, "kerne"))
    return 1;
  return _printk("\0016%s %#x %04u %d %lld %c %zu %.*s %%\n", "ok", 41, 7, -3,
                 -10000000001LL, 'Z', (Word)9, 3, "abcdef");
}
Word guest_error_log(void) {
  return _printk("\0013%pe %9pe %.4pe %pe %pe %pe %pe %pe %pe\n", (void *)-16L,
                 (void *)-22L, (void *)-17L, (void *)-517L, (void *)-1L,
                 (void *)-530L, (void *)-41L, (void *)-520L, (void *)-4095L);
}

Word guest_bad_error(void *ptr) { return _printk("%pe", ptr); }

Word guest_bad_extension(void) { return _printk("%peX", (void *)-1L); }

Word guest_bad_format(void) { return _printk("%p", (void *)0); }

#ifdef __aarch64__
static volatile Word cpu_slots[] = {41, 50, 91};
Word guest_next_cpu_value(void) {
  Word offset;
  __asm__ volatile("mrs %0, tpidr_el1" : "=r"(offset));
  return ++*(volatile Word *)((Word)&cpu_slots[1] + offset);
}

// Keep both compiler-generated function prologues and register allocation
// out of the independent EL1 and shadow-stack probes.
__attribute__((naked)) Word guest_current(void) {
  __asm__("str x30, [x18], #8\n"
          "mrs xzr, sp_el0\n"
          "mrs x8, sp_el0\n"
          "ldr x0, [x8, #8]\n"
          "add x0, x0, #1\n"
          "str x0, [x8, #8]\n"
          "ldr x30, [x18, #-8]!\n"
          "ret");
}
__attribute__((naked)) Word guest_shadow_unbalanced(void) {
  __asm__("add x18, x18, #8\nret");
}
__attribute__((naked)) Word guest_shadow_underflow(void) {
  __asm__("ldr x30, [x18, #-8]!\nret");
}
__attribute__((naked)) Word guest_task_write(void) {
  __asm__("msr sp_el0, x0\nret");
}
#endif
