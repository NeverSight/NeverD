//===- linux_kernel_rhashtable.c - Empty module hash tables --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_hash_table\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct parameters {
  unsigned short hint, len, offset, head;
  unsigned maximum;
  unsigned short minimum;
  _Bool shrink;
  Word hash, object_hash, compare;
};
struct buckets {
  unsigned size, nest, seed, reserved;
  Word next, prev, rcu[2], future, pad;
  Word bucket[];
};
struct header {
  struct buckets *table;
  unsigned key_len, max_elems;
  struct parameters p;
  Word list, data, next, prev, work;
};
struct normal {
  struct header h;
  Word mutex[4];
  unsigned lock, nelems;
};
struct extended {
  struct header h;
  Word mutex[6];
  unsigned lock, nelems;
};
struct legacy {
  struct header h;
  Word padding[2], mutex[6];
  unsigned lock, nelems;
};
struct normal cells;
struct extended extra;
struct legacy legacy_table;
const struct parameters fixed = {8, 8, 4, 16, 75, 3, 1, 0, 0, 0};
struct parameters unsupported = {2, 6, 8, 16, 0, 0, 1, 0, 1, 0};

extern int rhashtable_init(void *, const struct parameters *);
extern void rhashtable_destroy(void *);
extern void kfree(const void *);

int guest_table(unsigned mode) {
  struct header *h = mode == 6   ? &extra.h
                     : mode == 7 ? &legacy_table.h
                                 : &cells.h;
  const struct parameters *p = mode == 3 ? &unsupported : &fixed;
  if (rhashtable_init(h, p))
    return -1;
  struct buckets *b = h->table;
  if (!b || b->size != 16 || b->nest || b->seed != 0x44332211 ||
      b->next != (Word)&b->next || b->prev != b->next || b->future ||
      h->key_len != 2 || h->max_elems != 128 || h->p.minimum != 4 ||
      h->p.maximum != 64 || h->p.hash != 0x4d003000 || h->work != 0x4d004000 ||
      h->next != (Word)&h->next || h->prev != h->next ||
      h->data != (0x7fffffffUL << (mode == 6 ? 21 : 5)))
    return -2;
  Word *mutex = mode == 6   ? extra.mutex
                : mode == 7 ? legacy_table.mutex
                            : cells.mutex;
  if (mutex[0] || mutex[1] || mutex[2] != (Word)&mutex[2] ||
      mutex[2] != mutex[3])
    return -3;
  for (unsigned i = 0; i < b->size; ++i)
    if (b->bucket[i])
      return -4;

  if (mode == 1)
    b->bucket[0] = (Word)h;
  if (mode == 2)
    cells.nelems = 1;
  if (mode == 5)
    kfree(b);
  rhashtable_destroy(h);
  if (mode == 4)
    rhashtable_destroy(h);
  return 42;
}
