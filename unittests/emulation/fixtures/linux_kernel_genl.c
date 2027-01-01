//===- linux_kernel_genl.c - Generic netlink family lifetimes ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.1.0-neverd\0name=guest_genl\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

extern int genl_register_family(void *);
extern int genl_unregister_family(void *);

struct Group {
  char name[16];
  unsigned char flags;
};
static const struct Group groups[] = {{"sample", 0}, {"change", 0}};

struct Family {
  int id;
  unsigned hdrsize;
  char name[16];
  unsigned version, maxattr, first;
  unsigned char flags, n_ops, n_small, n_groups, reserved;
  void *policy, *pre, *post, *ops, *small_ops;
  const struct Group *groups;
  Word *owner;
};
_Static_assert(sizeof(struct Family) == (sizeof(Word) == 4 ? 72 : 104),
               "family");

struct Family first_family = {.name = "sensor",
                              .version = 1,
                              .n_groups = 2,
                              .groups = groups,
                              .owner = &__this_module};
struct Family next_family = {
    .name = "other", .version = 2, .owner = &__this_module};

Word guest_genl(Word mode) {
  struct Family *f = &first_family;
  if (mode == 1)
    f->owner = 0;
  if (mode == 2)
    f->name[0] = 'x';
  if (mode == 3)
    f->n_groups = 1;
  if (mode == 4)
    f->groups = 0;
  if (mode == 5)
    f->id = 11;
  if (mode == 11)
    f->version = 3;
  if (mode == 12)
    f->first = 30;
  int err = genl_register_family(f);
  if (err)
    return f->id || f->first ? 1 : -err;
  if (f->id != 33 || f->first != 40)
    return 2;
  if (mode == 6)
    ++f->id;
  if (mode == 7)
    ++f->first;
  if (mode == 9)
    return 42;
  if (mode == 10 || mode == 13) {
    if (genl_register_family(&next_family) || next_family.id != 34)
      return 3;
    if (genl_unregister_family(&next_family))
      return 4;
  }
  if (genl_unregister_family(f))
    return 5;
  if (mode == 14)
    genl_unregister_family(f);
  return 42;
}

#if __SIZEOF_LONG__ == 8
// Layouts with private ID and multicast offset at the end.
struct Modern {
  unsigned hdrsize;
  char name[16];
  unsigned version, maxattr;
  unsigned char flags, n_ops, n_small, n_split, n_groups, reserved;
  void *ops[8];
  const struct Group *groups;
  Word *owner;
  Word private_size, init, destroy;
  int id;
  unsigned first;
  void *private_data;
};
_Static_assert(sizeof(struct Modern) == 160, "modern family");
struct Modern modern_family = {.name = "modern",
                               .version = 3,
                               .n_groups = 2,
                               .groups = groups,
                               .owner = &__this_module};
Word guest_modern_genl(Word mode) {
  struct Modern *f = &modern_family;
  if (mode)
    f->private_size = 8;
  if (genl_register_family(f))
    return 1;
  if (f->id != 35 || f->first != 50)
    return 2;
  return genl_unregister_family(f) ? 3 : 42;
}
#endif
