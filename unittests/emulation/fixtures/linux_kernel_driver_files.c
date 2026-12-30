//===- linux_kernel_driver_files.c - PCI driver attributes ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_files\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

struct Driver {
  Word fields[8];
};
struct PCI {
  Word prefix[4];
  struct Driver driver;
};
struct File {
  const char *name;
  unsigned short mode;
  long (*show)(struct Driver *, char *);
  long (*store)(struct Driver *, const char *, Word);
};
_Static_assert(sizeof(struct File) == 4 * sizeof(Word), "driver_attribute");

extern int __pci_register_driver(struct PCI *, Word *, const char *);
extern void pci_unregister_driver(struct PCI *);
extern int driver_create_file(struct Driver *, const struct File *);
extern void driver_remove_file(struct Driver *, const struct File *);

static struct PCI controller;
static Word value;
static long show_status(struct Driver *driver, char *output) {
  output[0] = '1';
  return 1;
}
static long show_level(struct Driver *driver, char *output) {
  output[0] = '0' + value;
  return 1;
}
static long store_level(struct Driver *driver, const char *input, Word count) {
  if (count)
    value = input[0] - '0';
  return count;
}
static struct File status = {"status", 0444, show_status};
static struct File level = {"level", 0644, show_level, store_level};

Word guest_driver_files(Word mode) {
  int err = 0;
  struct Driver *parent = &controller.driver;
  struct Driver *wrong = (struct Driver *)&controller;
  if (mode != 11)
    err = __pci_register_driver(&controller, &__this_module, "guest_files");
  if (err)
    return -err;
  err = driver_create_file(mode == 4 ? wrong : parent,
                           mode == 5 ? &level : &status);
  if (err)
    goto drop_driver;
  if (mode == 6)
    level.show = show_status;
  if (mode == 7)
    level.mode = 0444;
  if (mode == 8 || mode == 12)
    level.name = mode == 8 ? "x" : status.name;
  err = driver_create_file(parent, &level);
  if (!err) {
    if (mode == 10)
      pci_unregister_driver(&controller);
    if (mode == 14)
      level.store = 0;
    driver_remove_file(mode == 9 ? wrong : parent, &level);
    if (mode == 13)
      driver_remove_file(parent, &level);
  }
  driver_remove_file(parent, &status);
drop_driver:
  pci_unregister_driver(&controller);
  return err ? -err : 42;
}

extern void *proc_mkdir(const char *, void *);
extern void remove_proc_entry(const char *, void *);
extern int remove_proc_subtree(const char *, void *);
extern void proc_remove(void *);
extern void *kobject_create_and_add(const char *, void *);
extern void *kobject_get(void *);
extern void *kobject_get_unless_zero(void *);
extern void kobject_del(void *);
extern void kobject_put(void *);

Word guest_proc_directories(Word mode) {
  void *parent = mode == 2    ? (void *)0x4a001000UL
                 : mode == 12 ? (void *)0x60000000UL
                 : mode == 13 ? 0
                              : (void *)0x4a000000UL;
  void *root = proc_mkdir("driver", parent);
  if (!root) {
    proc_remove(0);
    return 12;
  }
  if (mode == 11)
    kobject_put(root);
  if (mode >= 5 && mode <= 10) {
    if (mode == 8)
      proc_remove(root);
    if (!proc_mkdir("stats", root)) {
      remove_proc_entry("driver", parent);
      return 12;
    }
    if (mode == 7)
      remove_proc_entry("driver", parent);
    if (mode == 9)
      proc_mkdir("stats", root);
    if (mode == 5 || mode == 6) {
      if (!proc_mkdir(mode == 5 ? "z" : "a", root) ||
          !proc_mkdir(mode == 5 ? "a" : "z", root))
        return 1;
      if (mode == 5)
        return remove_proc_subtree("driver", parent) ? 2 : 42;
    }
    proc_remove(root);
  } else {
    remove_proc_entry(mode == 3 ? "other" : "driver", mode == 14 ? 0 : parent);
    if (mode == 4)
      proc_remove(root);
  }
  return 42;
}

Word guest_sysfs_objects(Word mode) {
  void *parent = (void *)0x4a000000UL;
  void *root = kobject_create_and_add("driver", parent);
  if (!root) {
    kobject_del(0);
    kobject_put(0);
    return kobject_get(0) || kobject_get_unless_zero(0) ? 1 : 12;
  }
  if (mode == 13)
    proc_remove(root);
  if (mode == 0) {
    if (kobject_get(root) != root || kobject_get_unless_zero(root) != root)
      return 2;
    kobject_put(root);
    kobject_put(root);
  }
  if (mode == 8 || mode == 11)
    kobject_del(root);
  if ((mode >= 5 && mode <= 9) || mode == 11 || mode == 12) {
    void *child = mode == 11 ? kobject_create_and_add("driver", parent)
                             : kobject_create_and_add("stats", root);
    if (!child) {
      kobject_put(root);
      return 12;
    }
    if (mode == 7)
      kobject_del(root);
    kobject_put(root);
    if (mode == 9)
      kobject_put(root);
    if (mode == 6)
      kobject_del(child);
    kobject_put(child);
    return 42;
  }
  if (mode != 1 && mode != 4)
    kobject_del(root);
  if (mode == 3)
    kobject_del(root);
  if (mode != 10)
    kobject_put(root);
  if (mode == 4)
    kobject_put(root);
  return 42;
}
