//===- linux_kernel_linked_heap.c - Per-module heap selection -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))

#ifdef PROVIDER
section("__ex_table") static const Word exceptions[] = {0};
section(".altinstructions") static const Word alternatives[] = {0};
section(".init.text") void boot_only(void) { __builtin_trap(); }

static unsigned char small = 5, cached = 3;
void *kmalloc_caches[] = {[8 / sizeof(Word)] = &cached};
void *__kmalloc(Word size, unsigned flags) { return &small; }
void *kmalloc_trace(void *cache, unsigned flags, Word size) { return cache; }
void kfree(const void *ptr) {}

section("__ksymtab_strings") const
    char names[] = "__kmalloc\0kfree\0kmalloc_caches\0kmalloc_trace";
section("__kcrctab") const unsigned crcs[] = {11, 12, 13, 14};
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#if defined(__i386__)
        ".long __kmalloc, names, 0\n"
        ".long kfree, names + 10, 0\n"
        ".long kmalloc_caches, names + 16, 0\n"
        ".long kmalloc_trace, names + 31, 0\n"
#else
        ".long __kmalloc - ., names - ., 0\n"
        ".long kfree - ., names + 10 - ., 0\n"
        ".long kmalloc_caches - ., names + 16 - ., 0\n"
        ".long kmalloc_trace - ., names + 31 - ., 0\n"
#endif
        ".popsection\n");
#else
#ifdef CLIENT
section(".modinfo") static const char version[] =
    "vermagic=6.12.0-neverd\0name=heap_client\0depends=heap_helper";
extern int heap_sample(void);
#else
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=heap_helper\0depends=";
section("__ksymtab_strings") const char name[] = "heap_sample";
section("__kcrctab") static const unsigned crc = 15;
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
        ".long heap_sample - ., name - ., 0\n"
        ".popsection\n");
#endif

section(".gnu.linkonce.this_module") Word __this_module;
section("__versions") static const struct {
  Word crc;
  char symbol[64 - sizeof(Word)];
} expected[] = {
#ifdef MISMATCH
    {10, "__kmalloc"},
#else
    {11, "__kmalloc"},
#endif
    {12, "kfree"},       {13, "kmalloc_caches"}, {14, "kmalloc_trace"},
#ifdef CLIENT
    {15, "heap_sample"},
#endif
};
extern void *kmalloc_caches[];
extern void *__kmalloc(Word, unsigned);
extern void *kmalloc_trace(void *, unsigned, Word);
extern void kfree(const void *);
#ifdef STORE_ADDRESS
void (*stored)(const void *) = kfree;
#endif

static int sample(void) {
  unsigned char *a = __kmalloc(16, 0);
  unsigned char *b = kmalloc_trace(kmalloc_caches[8 / sizeof(Word)], 0x100, 48);
  int result = a && b ? a[0] + b[0] : -1;
  kfree(b);
  kfree(a);
  return result;
}
#ifndef CLIENT
int heap_sample(void) { return sample(); }
#endif
section(".init.text") int init_module(void) {
#ifdef CLIENT
  int helper = heap_sample();
  return helper * 256 + sample();
#else
  return sample();
#endif
}
#endif
