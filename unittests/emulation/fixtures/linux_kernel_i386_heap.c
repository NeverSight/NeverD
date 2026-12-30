//===- linux_kernel_i386_heap.c - ILP32 allocations and cache slots -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=guest_heap\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;
extern void *kmalloc_caches[];
extern void *__kmalloc(Word, unsigned);
extern void *kmalloc_trace(void *, unsigned, Word);
extern void *kmem_cache_alloc(void *, unsigned);
extern void *kmem_cache_alloc_trace(void *, unsigned, Word);
extern void kfree(void *);
extern void kfree_sensitive(void *);
extern char *kstrdup(const char *, unsigned);
extern char *kstrndup(const char *, Word, unsigned);
extern void *kmemdup(const void *, Word, unsigned);
extern char *kmemdup_nul(const void *, Word, unsigned);
extern int strcmp(const char *, const char *);

Word guest_allocations(Word mode) {
  if (mode == 1)
    return (Word)kmem_cache_alloc(kmalloc_caches[2], 0);
  if (mode == 2)
    return (Word)kmalloc_trace(kmalloc_caches[1], 0, 33);
  if (mode == 3)
    return (Word)kmemdup_nul("abc", ~0UL, 0);
  if (mode == 4)
    return (Word)__kmalloc(32, 0);
  if (mode == 5) {
    void *p = __kmalloc(1, 0);
    kfree(p);
    kfree(p);
    return 0;
  }
  if (mode == 6)
    return (Word)__kmalloc(~0UL, 0);
  // Offsets 0 and 4 are adjacent pointers. Offset 4092 is the last
  // complete pointer in this guest's cache table.
  unsigned char *a = kmalloc_trace(kmalloc_caches[0], 0, 64);
  unsigned char *b = kmem_cache_alloc(kmalloc_caches[1], 0x100);
  unsigned char *c = kmem_cache_alloc_trace(kmalloc_caches[1023], 0, 96);
  if (!a || !b || !c || a == b || a == c || b == c)
    return 1;
  if (a[0] != 165 || a[63] != 165 || b[0] || b[31] || c[0] != 165 ||
      c[95] != 165)
    return 2;
  kfree(a);
  kfree(b);
  kfree_sensitive(c);
  if ((Word)__kmalloc(0, 0) != 16)
    return 3;
  kfree((void *)16);
  char *whole = kstrdup("kernel", 0);
  char *part = kstrndup("kernel", 3, 0);
  char *bytes = kmemdup("A\0B", 3, 0);
  char *terminated = kmemdup_nul("i386!", 4, 0);
  if (!whole || !part || !bytes || !terminated || strcmp(whole, "kernel") ||
      strcmp(part, "ker") || bytes[0] != 'A' || bytes[1] || bytes[2] != 'B' ||
      strcmp(terminated, "i386"))
    return 4;
  kfree(whole);
  kfree(part);
  kfree(bytes);
  kfree(terminated);
  unsigned char *page = __kmalloc(4096, 0x100);
  if (!page || page[0] || page[4095] || __kmalloc(1, 0))
    return 5;
  kfree(page);
  return 42;
}
