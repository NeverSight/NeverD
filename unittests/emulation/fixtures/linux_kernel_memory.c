//===- linux_kernel_memory.c - Memory pages and heap calls ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_memory\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct sysinfo {
  Word uptime, loads[3];
  Word totalram, freeram, sharedram, bufferram;
  Word totalswap, freeswap;
  unsigned short procs, pad;
  Word totalhigh, freehigh;
  unsigned mem_unit;
  unsigned char tail[8];
};
extern void si_meminfo(struct sysinfo *);
extern void *__kmalloc_node(Word, unsigned, int);
extern void *kvmalloc_node(Word, unsigned, int);
extern void *kvmalloc_node_noprof(Word, unsigned, int);
extern void kvfree(void *);
extern void kvfree_sensitive(void *, Word);

// Different kernel configurations emit these prototypes under the same names.
extern void *km_plain(Word, unsigned, int) __asm__("__kmalloc_node_noprof");
extern void *km_bucket(Word, void *, unsigned,
                       int) __asm__("__kmalloc_node_noprof");
extern void *kv_plain(Word, unsigned, int) __asm__("__kvmalloc_node_noprof");
extern void *kv_bucket(Word, void *, unsigned,
                       int) __asm__("__kvmalloc_node_noprof");
extern void *kv_align(Word, Word, unsigned,
                      int) __asm__("__kvmalloc_node_noprof");
extern void *kv_both(Word, void *, Word, unsigned,
                     int) __asm__("__kvmalloc_node_noprof");

extern void *vmalloc(Word);
extern void vfree(const void *);
extern _Bool is_vmalloc_addr(const void *);

extern void *kvmemdup(const void *, Word, unsigned);
extern void *kmemdup(const void *, Word, unsigned);
extern void *kmemdup_nul(const void *, Word, unsigned);
extern void *devm_kmemdup(void *, const void *, Word, unsigned);

Word guest_kvmemdup(Word mode, Word count, unsigned char *src) {
  static unsigned char local[4097];
  if (mode == 4)
    return (Word)kmemdup((void *)1, 19, 0);
  if (mode == 5)
    return (Word)kvmemdup((void *)1, count, 0xcc0);
  if (mode == 6)
    return (Word)devm_kmemdup((void *)0x1000, (void *)1, 19, 0);
  if (mode == 7)
    return (Word)kmemdup_nul((void *)1, 19, 0);
  if (!src) {
    if (!count || count > sizeof(local))
      return 1;
    src = local;
    src[0] = 0x23;
    src[count / 2] = 0x69;
    src[count - 1] = 0xfa;
  }
  if ((Word)kvmemdup(0, 0, 0) != 16)
    return 2;
  unsigned char *p =
      kvmemdup(src, mode == 3 ? ~(Word)0 : count, mode == 2 ? 0 : 0xcc0);
  if (mode == 2 || mode == 3)
    return p ? 3 : 42;
  if (!p || p == src || is_vmalloc_addr(p) != (mode == 1) || p[0] != src[0] ||
      p[count / 2] != src[count / 2] || p[count - 1] != src[count - 1])
    return 4;
  p[0] ^= 1;
  if (src[0] == p[0])
    return 5;
  kvfree(p);
  return 42;
}

Word guest_kvmalloc(Word Page, Word Mode) {
  const Word Count = Page + 1;
  unsigned char *p;
  if (Mode == 0)
    p = kvmalloc_node(Count, 0x500, -1);
  else if (Mode == 1)
    p = kvmalloc_node_noprof(Count, 0xdc0, -1);
  else if (Mode == 2)
    p = kvmalloc_node(Count, 0x100, -1);
  else if (Mode == 3)
    p = __kmalloc_node(Count, 0xdc0, -1);
  else if (Mode == 4) {
    void *hold = kvmalloc_node(8, 0, -1);
    if (!hold || is_vmalloc_addr(hold))
      return 1;
    p = kvmalloc_node(Page, 0xdc0, -1);
    kvfree(hold);
  } else if (Mode == 5) {
    void *hold = vmalloc(2 * Page);
    p = kv_both(2 * Page, 0, 2 * Page, 0xdc0, -1);
    if (!hold || !p || (Word)p != (Word)hold + 3 * Page || (Word)p % (2 * Page))
      return 2;
    vfree(hold);
  } else if (Mode == 6) {
    p = kv_plain(Count, 0xcc0, -1);
    if (!p || *p != 165 || p[Page] != 165 || !is_vmalloc_addr(p))
      return 3;
    kvfree_sensitive(p, Count);
    return 42;
  } else {
    p = kvmalloc_node(6 * Page, 0xdc0, -1);
  }
  if (!p)
    return 17;
  if (!is_vmalloc_addr(p) || *p || p[Page])
    return 4;
  kvfree(p);
  return 42;
}

Word guest_heap_nodes(Word mode) {
  void *p;
  if (mode == 0)
    p = __kmalloc_node(23, 0x100, -1);
  else if (mode == 1)
    p = kvmalloc_node(23, 0x100, -1);
  else if (mode == 2)
    p = kvmalloc_node_noprof(23, 0x100, -1);
  else if (mode == 3)
    p = kv_plain(23, 0x100, -1);
  else if (mode == 4)
    p = kv_bucket(23, 0, 0x100, -1);
  else if (mode == 5)
    p = kv_align(23, 8, 0x100, -1);
  else if (mode == 7)
    p = km_plain(23, 0x100, -1);
  else if (mode == 8)
    p = km_bucket(23, 0, 0x100, -1);
  else
    p = kv_both(23, mode == 9 ? &descriptor : 0, mode == 10 ? 3 : 16,
                mode == 12 ? 0x200100 : 0x100, mode == 11 ? 1 : -1);
  if (!p || ((Word)p & 15))
    return 1;
  volatile unsigned char *bytes = p;
  for (unsigned i = 0; i < 23; ++i) {
    if (bytes[i])
      return 2;
    bytes[i] = 0x83;
  }
  kvfree_sensitive(p, mode == 13 ? 24 : 7);
  return 42;
}

Word guest_heap_edges(void) {
  kvfree(0);
  kvfree_sensitive((void *)16, 4);
  if ((Word)kvmalloc_node(0, 0, -1) != 16 || __kmalloc_node(65536, 0, -1))
    return 1;
  void *p = kvmalloc_node(23, 0, -1);
  if (!p || *(volatile unsigned char *)p != 0xa5)
    return 2;
  kvfree(p);
  return 42;
}

extern void *kmalloc_order(Word, unsigned, unsigned);
extern void *kmalloc_order_trace(Word, unsigned, unsigned);
extern void *kmalloc_large(Word, unsigned);
extern void *__kmalloc_large_noprof(Word, unsigned);
extern void *kmalloc_large_node(Word, unsigned, int);
extern void *__kmalloc_large_node_noprof(Word, unsigned, int);
extern void kfree(void *);

extern Word ksize(const void *);
extern void *krealloc(const void *, Word, unsigned);
extern void *krealloc_noprof(const void *, Word, unsigned);
extern void *krealloc_node_align_noprof(const void *, Word, Word, unsigned,
                                        int);
extern void *devm_kmalloc(void *, Word, unsigned);

Word guest_resize(Word mode) {
  if (mode == 2)
    return ksize(vmalloc(65));
  if (mode == 3)
    return (Word)krealloc(devm_kmalloc((void *)0x1000, 27, 0), 100, 0);
  if (mode == 4)
    return (Word)krealloc_node_align_noprof(0, 32, 3, 0, -1);
  if (mode == 5)
    return (Word)krealloc_node_align_noprof(0, 32, 8, 0, 0);

  void *empty = krealloc(0, 0, 0);
  if ((Word)empty != 16 || ksize(0) || ksize(empty))
    return 1;
  unsigned char *a = krealloc(empty, 19, 0x100);
  if (!a || ksize(a) != 32 || a[18])
    return 2;
  if (mode == 6)
    return ksize(a + 1);
  if (mode == 7) {
    kfree(a);
    return (Word)krealloc(a, 19, 0);
  }
  if (mode == 8)
    return (Word)krealloc(a, 67, 0x8000);
  a[0] = 71;
  a[18] = 55;
  a[31] = 13;
  if (krealloc_noprof(a, 17, 0x100) != a || a[0] != 71 ||
      a[18] != (mode == 1 ? 55 : 0) || a[31] != (mode == 1 ? 13 : 0))
    return 3;
  if (mode == 9) {
    kvfree_sensitive(a, 18);
    return 4;
  }
  if (krealloc(a, 21, 0) != a || ksize(a) != 32)
    return 5;
  a[31] = 37;
  if (krealloc_noprof(a, ~(Word)0, 0) || ksize(a) != 32 || a[31] != 37)
    return 6;
  unsigned char *b = krealloc_node_align_noprof(a, 65, 64, 0x100, -1);
  if (!b || b == a || ((Word)b & 63) || ksize(b) != 128 || b[0] != 71 ||
      b[31] != 37 || b[32] || b[64])
    return 7;
  if ((Word)krealloc(b, 0, 0) != 16)
    return 8;
  a = krealloc(0, 19, 0);
  if (!a || a[0] != 165)
    return 9;
  kvfree_sensitive(a, 19);
  return 42;
}

extern Word *bitmap_alloc(unsigned, unsigned);
extern Word *bitmap_zalloc(unsigned, unsigned);
extern Word *bitmap_alloc_node(unsigned, unsigned, int);
extern Word *bitmap_zalloc_node(unsigned, unsigned, int);
extern void bitmap_free(const Word *);

Word guest_bitmap_alloc(Word mode) {
  if (mode == 1)
    return (Word)bitmap_alloc_node(16, 0, 0);
  if (mode == 2)
    return (Word)bitmap_zalloc_node(16, 0x200000, -1);
  if (mode == 3)
    return (Word)bitmap_zalloc(16, 1);
  if (mode == 4) {
    Word *p = bitmap_alloc(1, 0);
    bitmap_free(p);
    bitmap_free(p);
    return 4;
  }

  const Word width = sizeof(Word) * 8;
  Word *a = bitmap_alloc(129, 0);
  Word *b = bitmap_zalloc(257, 0);
  if (!a || !b)
    return 1;
  for (unsigned i = 0; i <= 128 / width; ++i)
    if (a[i] != ~0UL / 255 * 165)
      return 2;
  for (unsigned i = 0; i <= 256 / width; ++i)
    if (b[i])
      return 3;
  bitmap_free(a);
  kfree(b);

  Word *c = bitmap_alloc_node(129, 0x100, -1);
  Word *d = bitmap_zalloc_node(257, 0, -1);
  if (a != c || b != d || c[128 / width] || d[256 / width])
    return 5;
  bitmap_free(c);
  bitmap_free(d);

  Word *full = bitmap_zalloc(32768, 0);
  if (!full || full[4096 / sizeof(Word) - 1] || bitmap_alloc(1, 0))
    return 6;
  bitmap_free(full);
  if (bitmap_zalloc(32769, 0))
    return 7;
  Word *empty = bitmap_alloc(0, 0);
  if ((Word)empty != 16 ||
      (Word)bitmap_zalloc(~0U, 0) != (sizeof(Word) == 4 ? 16 : 0))
    return 8;
  bitmap_free(empty);
  bitmap_free(0);
  return 42;
}

Word guest_large_alloc(Word page, Word mode) {
  unsigned char *p;
  Word bytes = page * 3;
  unsigned flags = mode & 1 ? 0 : 0x100;
  if (mode == 0)
    p = kmalloc_order(bytes, flags, 2);
  else if (mode == 1) {
    bytes = page * 2;
    p = kmalloc_order_trace(bytes, flags, 1);
  } else if (mode == 2)
    p = kmalloc_large(bytes, flags);
  else if (mode == 3) {
    bytes = 17;
    p = __kmalloc_large_noprof(bytes, flags);
  } else if (mode == 4)
    p = kmalloc_large_node(bytes, flags, -1);
  else if (mode == 5)
    p = __kmalloc_large_node_noprof(bytes, flags, -1);
  else if (mode == 6)
    p = kmalloc_order_trace(bytes, 0, 1);
  else if (mode == 7)
    p = kmalloc_order(page, 0, ~0U);
  else if (mode == 8)
    p = kmalloc_large(0, 0);
  else if (mode == 9)
    p = kmalloc_large_node(bytes, 0, 0);
  else if (mode == 10)
    p = __kmalloc_large_node_noprof(bytes, 0x200000, -1);
  else if (mode == 11) {
    p = kmalloc_large_node(17, 0, -1);
    kvfree_sensitive(p, 18);
    return 1;
  } else if (mode == 12) {
    if (kmalloc_large(~0UL, 0) || __kmalloc_large_noprof(page * 4 + 1, 0))
      return 2;
    return 42;
  } else {
    bytes = page + 1;
    p = kmalloc_order_trace(bytes, flags, 1);
  }
  unsigned char initial = flags ? 0 : 0xa5;
  if (!p || (Word)p % page || p[0] != initial || p[bytes - 1] != initial)
    return 3;
  p[0] = 42;
  kfree(p);
  return 42;
}

Word guest_memory_pages(Word page, Word destination) {
  if (destination) {
    si_meminfo((struct sysinfo *)destination);
    return 1;
  }
  static struct sysinfo s;
  volatile unsigned char *bytes = (volatile unsigned char *)&s;
  for (unsigned i = 0; i < sizeof(s); ++i)
    bytes[i] = 0xa5;
  si_meminfo(&s);
  if (s.totalram != 1024 || s.freeram != 512 || s.sharedram != 6 ||
      s.bufferram != 12 || s.totalhigh != 128 || s.freehigh != 64 ||
      s.mem_unit != page)
    return 2;
  // The syscall fills more fields than this internal kernel helper.
  for (unsigned i = 0; i < sizeof(s); ++i) {
    if (i >= __builtin_offsetof(struct sysinfo, totalram) &&
        i < __builtin_offsetof(struct sysinfo, totalswap))
      continue;
    if (i >= __builtin_offsetof(struct sysinfo, totalhigh) &&
        i < __builtin_offsetof(struct sysinfo, tail))
      continue;
    if (bytes[i] != 0xa5)
      return 3;
  }
  return 42;
}
