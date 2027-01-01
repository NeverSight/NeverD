//===- linux_kernel_character.c - Character device lifetimes -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_character\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern int alloc_chrdev_region(unsigned *, unsigned, unsigned, const char *);
extern int register_chrdev_region(unsigned, unsigned, const char *);
extern void unregister_chrdev_region(unsigned, unsigned);
extern int __register_chrdev(unsigned, unsigned, unsigned, const char *,
                             const void *);
extern void __unregister_chrdev(unsigned, unsigned, unsigned, const char *);
extern Word *class_create(const char *);
extern Word *__class_create(Word *, const char *, Word *);
extern void class_destroy(Word *);
extern void kfree(const void *);

static unsigned first = 0x11223344, other;
static Word operations[33] = {(Word)&__this_module};
static Word key, custom;

extern int class_register(const void *);
extern void class_unregister(const void *);
extern void *device_create(const void *, void *, unsigned, void *, const char *,
                           ...);
extern void device_destroy(const void *, unsigned);
static const Word port_class[12] = {(Word) "ports"};

// dev_t is 32 bits even in a 64-bit guest. device_create is variadic,
// whereas device_destroy uses the normal integer calling convention.
Word guest_class_devices(Word mode) {
  const unsigned id = (240u << 20) | 7;
  const Word *group = port_class;
  if (mode == 9 || mode == 10) {
    group = class_create("ports");
    if ((Word)group >= -4095UL)
      return -(Word)group;
  } else {
    int err = class_register(group);
    if (err)
      return (unsigned)-err;
  }
  void *p = device_create(mode == 1 ? group + 1 : group, mode == 2 ? &key : 0,
                          mode == 3 ? id + 1 : id, mode == 4 ? &key : 0,
                          "tty%s%u", "N", mode == 5 ? 1u : 7u);
  Word result = 42;
  if ((Word)p >= -4095UL)
    result = -(Word)p;
  else {
    if ((Word)p != 0x4b100000)
      return 99;
    if (mode == 6)
      class_unregister(group);
    if (mode == 10)
      class_destroy((void *)group);
    if (mode == 11)
      device_create(group, 0, id, 0, "other");
    if (mode == 12)
      device_create(group, 0, id + 1, 0, "ttyN7");
    device_destroy(group, mode == 7 ? id + 1 : id);
    if (mode == 8)
      device_destroy(group, id);
  }
  if (mode == 9 || mode == 10)
    class_destroy((void *)group);
  else
    class_unregister(group);
  return result;
}

Word guest_characters(Word mode) {
  if (mode == 8 || mode == 12)
    operations[0] = 0;
  unsigned *out = mode == 1 ? &other : mode == 2 ? (unsigned *)4 : &first;
  int error = alloc_chrdev_region(out, mode == 3 ? 6 : 7, 5, "demo");
  if (error)
    return first == 0x11223344 ? (unsigned)-error : 99;
  if (first != ((240u << 20) | 7))
    return 98;
  if (mode == 4) {
    unregister_chrdev_region(first, 6);
    return 97;
  }
  if (mode == 5) {
    __unregister_chrdev(240, 7, 5, "demo");
    return 96;
  }
  int assigned = __register_chrdev(0, 3, 16, mode == 6 ? "bad" : "ports",
                                   mode == 7 ? &custom : operations);
  if (assigned < 0) {
    unregister_chrdev_region(first, 5);
    return (unsigned)-assigned;
  }
  if (assigned != 511)
    return 95;
  if (mode == 9) {
    __unregister_chrdev(assigned, 3, 16, "bad");
    return 94;
  }
  unsigned fixed = (240u << 20) + (mode == 10 ? 11 : 12);
  error = register_chrdev_region(fixed, 2, "fixed");
  if (!error) {
    error = __register_chrdev(240, 14, 1, "aux", operations);
    if (!error)
      __unregister_chrdev(240, 14, 1, "aux");
    unregister_chrdev_region(fixed, 2);
  }
  __unregister_chrdev(assigned, 3, 16, "ports");
  unregister_chrdev_region(first, 5);
  if (mode == 11)
    unregister_chrdev_region(first, 5);
  return error ? (unsigned)-error : 42;
}

Word guest_device_class(Word mode, Word legacy) {
  const char *name = "demo";
  Word *p = legacy ? __class_create(mode == 1 ? &custom : &__this_module, name,
                                    mode == 2 ? 0 : &key)
                   : class_create(name);
  if ((Word)p >= (Word)-4095) {
    class_destroy(p);
    return -(Word)p;
  }
  Word callback = legacy ? 7 : 5;
  if (p[0] != (Word)name || p[callback] != 0x38100000 || p[legacy ? 3 : 2] ||
      (legacy && (p[1] != (Word)&__this_module || p[4] != 0x38300000 ||
                  p[14] != 0x38200000)))
    return 99;
  p[legacy ? 3 : 2] = (Word)&custom;
  if (mode == 3)
    p[callback] = 1;
  if (mode == 4)
    p[0] = 0;
  if (mode == 5)
    kfree(p);
  if (mode == 6)
    class_destroy(p + 1);
  if (mode == 7)
    p[14] = 0;
  if (mode == 8)
    class_create(name);
  if (mode == 9)
    return 42;
  class_destroy(p);
  if (mode == 10)
    class_destroy(p);
  class_destroy(0);
  return 42;
}
