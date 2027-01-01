//===- linux_kernel_ida.c - Small guest ID allocators ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_ida\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct ida {
  unsigned lock, flags;
  Word head;
};
extern int ida_alloc_range(struct ida *, unsigned, unsigned, unsigned);
extern void ida_free(struct ida *, unsigned);
extern void ida_destroy(struct ida *);

int guest_ids(unsigned mode) {
  const unsigned last = sizeof(Word) * 8 - 2;
  const unsigned flags = (1u << 27) | 5;
  struct ida a = {0, flags, 0}, other = {0, flags, 0};
  if (mode == 1)
    ida_free(&a, 0);
  if (mode == 2)
    return ida_alloc_range(&a, last + 1, ~0u, 0);
  if (mode == 3)
    a.head = 4;
  if (mode == 4)
    a.flags ^= 1;
  if (mode == 5)
    a.lock = 1;
  if (mode == 6)
    a.head = 1;
  if (ida_alloc_range(&a, 2, 3, 0) != 2 || a.head != 9 ||
      ida_alloc_range(&a, 2, 3, 0) != 3 || a.head != 25 ||
      ida_alloc_range(&a, 2, 3, 0) != -28 || a.head != 25)
    return 1;
  ida_free(&a, 2);
  if (mode == 7)
    ida_free(&a, 2);
  if (a.head != 17 || ida_alloc_range(&a, 2, 2, 0) != 2 ||
      ida_alloc_range(&a, 8, 7, 0) != -28 ||
      ida_alloc_range(&a, 0x80000000u, ~0u, 0) != -28)
    return 2;
  if (ida_alloc_range(&other, 0, ~0u, 0) != 0 || other.head != 3 ||
      ida_alloc_range(&other, last, ~0u, 0) != (int)last ||
      other.head != (3UL | (1UL << (last + 1))) ||
      ida_alloc_range(&other, last, last, 0) != -28)
    return 3;
  if (mode == 8)
    return ida_alloc_range(&other, last, ~0u, 0);
  ida_free(&other, ~0u);
  ida_free(&other, 0);
  ida_free(&other, last);
  if (other.head || other.lock || other.flags != flags || a.head != 25)
    return 4;
  ida_destroy(&a);
  return a.lock || a.head || a.flags != flags ? 5 : 42;
}
