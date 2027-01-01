//===- linux_kernel_notifier.c - PCI enumeration and bus observers ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.18.0-neverd\0name=guest_notifier\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern const Word pci_bus_type;
extern void sysfs_remove_link(const void *, const char *);

Word guest_link_removal(Word which) {
  const void *parent = which == 1 ? &__this_module : &pci_bus_type;
  const char *name = which == 2 ? "other" : "sample";
  sysfs_remove_link(parent, name);
  sysfs_remove_link(parent, name);
  return 42;
}

extern void *pci_get_device(unsigned, unsigned, void *);
extern void *pci_get_class(unsigned, void *);
extern void *pci_get_base_class(unsigned, void *);
extern void *pci_get_subsys(unsigned, unsigned, unsigned, unsigned, void *);
extern void *pci_get_domain_bus_and_slot(int, unsigned, unsigned);
extern void *pci_dev_get(void *);
extern void pci_dev_put(void *);

extern _Bool wmi_has_guid(const char *);
Word guest_wmi_search(Word mode) {
  if (mode == 2)
    return wmi_has_guid((const char *)0x22000000);
  if (wmi_has_guid("00000000-0000-0000-0000-000000000000") ||
      wmi_has_guid("invalid") ||
      wmi_has_guid("10203040-0000-0000-0000-00000000000x"))
    return 1;
  if (wmi_has_guid("1A2B3C4D-5e6f-4123-9ABc-defabcdefab1") != (mode == 0) ||
      wmi_has_guid("1a2b3c4d-5e6f-4123-9abc-defabcdefab1") != (mode == 0))
    return 2;
  return 42;
}

Word guest_pci_search(Word mode) {
  if (mode == 7)
    return (Word)pci_get_domain_bus_and_slot(1, 0, 8);
  if (mode == 9)
    return (Word)pci_get_base_class(3, 0);
  if (pci_get_device(~0U, ~0U, mode == 1 ? &__this_module : 0))
    return 1;
  if (pci_get_class(0x010000, mode == 2 ? &__this_module : 0))
    return 2;
  if (pci_get_base_class(3, mode == 8 ? &__this_module : 0))
    return 8;
  if (pci_get_subsys(1, 2, 3, 4, mode == 3 ? &__this_module : 0))
    return 3;
  void *dev = pci_get_domain_bus_and_slot(1, 0, 8);
  if (dev || pci_dev_get(mode == 5 ? &__this_module : dev))
    return 4;
  pci_dev_put(mode == 6 ? &__this_module : dev);
  return 42;
}

struct notifier_block {
  int (*call)(struct notifier_block *, Word, void *);
  struct notifier_block *next;
  int priority;
};

extern int bus_register_notifier(const Word *, struct notifier_block *);
extern int bus_unregister_notifier(const Word *, struct notifier_block *);
static int changed(struct notifier_block *n, Word event, void *dev) {
  return 1;
}
static int ignored(struct notifier_block *n, Word event, void *dev) {
  return 0;
}
static struct notifier_block observer = {changed, 0, 7};
static struct notifier_block other = {ignored, 0, 8};

extern int netlink_register_notifier(struct notifier_block *);
extern int netlink_unregister_notifier(struct notifier_block *);

Word guest_netlink(Word mode) {
  if (mode == 1)
    observer.call = ignored;
  if (mode == 2)
    observer.next = &other;
  int error = netlink_register_notifier(&observer);
  if (error)
    return -error;
  if (mode == 3)
    observer.call = ignored;
  error = netlink_unregister_notifier(&observer);
  if (mode == 4)
    netlink_unregister_notifier(&observer);
  return error || observer.next || observer.priority != 7 ? 0 : 42;
}

Word guest_observer(Word mode) {
  if (mode == 1)
    observer.call = ignored;
  if (mode == 2)
    observer.next = &other;
  int error = bus_register_notifier(mode == 3 ? &__this_module : &pci_bus_type,
                                    &observer);
  if (error)
    return -error;
  if (mode == 4)
    observer.call = ignored;
  if (mode == 5)
    bus_register_notifier(&pci_bus_type, &other);
  if (mode == 6)
    return 42;
  error = bus_unregister_notifier(mode == 7 ? &__this_module : &pci_bus_type,
                                  mode == 8 ? &other : &observer);
  if (mode == 9)
    bus_unregister_notifier(&pci_bus_type, &observer);
  return error || observer.next || observer.priority != 7 ? 0 : 42;
}
