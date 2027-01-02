//===- linux_kernel_cache.c - Fixed-size kernel allocation paths ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_cache\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Cache;
extern struct Cache *kmalloc_caches[];
extern void *kmem_cache_alloc_trace(struct Cache *, unsigned, Word);
extern void *kmem_cache_alloc(struct Cache *, unsigned);
extern void *kmalloc_trace(struct Cache *, unsigned, Word);
extern void *__kmalloc_cache_noprof(struct Cache *, unsigned, Word);
extern void kfree(void *);

extern Word ksize(const void *);
extern void *krealloc(const void *, Word, unsigned);

int guest_resize_cache(void) {
  unsigned char *a = kmalloc_trace(kmalloc_caches[1], 0, 70);
  if (!a || ksize(a) != 96 || krealloc(a, 95, 0) != a)
    return 1;
  a[95] = 37;
  unsigned char *b = krealloc(a, 97, 0x100);
  if (!b || a == b || ksize(b) != 128 || b[95] != 37 || b[96])
    return 2;
  kfree(b);
  return 42;
}

int guest_allocations(void) {
  struct Cache *Small = kmalloc_caches[1], *Large = kmalloc_caches[11];
  if (!Small || !Large || Small == Large || kmalloc_caches[0])
    return 1;
  unsigned char *A = kmem_cache_alloc_trace(Small, 0x100, 70);
  unsigned char *B = kmalloc_trace(Large, 0xdc0, 1296);
  if (!A || !B || A[69] || B[1295])
    return 2;
  if (__kmalloc_cache_noprof(Large, 0, 1296))
    return 3;
  kfree(A);
  kfree(B);
  A = kmem_cache_alloc(Small, 0);
  B = __kmalloc_cache_noprof(Large, 0, 1296);
  if (!A || !B || A[95] != 165 || B[1295] != 165)
    return 4;
  kfree(A);
  kfree(B);
  return 0;
}

void *guest_bad_size(void) { return kmalloc_trace(kmalloc_caches[1], 0, 97); }
void *guest_missing_cache(void) {
  return __kmalloc_cache_noprof(kmalloc_caches[2], 0, 96);
}
void *guest_bad_handle(void) {
  return kmem_cache_alloc((struct Cache *)&descriptor, 0);
}
void guest_store_table(void) { kmalloc_caches[1] = 0; }
