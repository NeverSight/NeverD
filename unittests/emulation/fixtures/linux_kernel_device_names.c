//===- linux_kernel_device_names.c - Driver and bus name queries ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_device_names\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct owner {
  const char *name;
};
struct device {
  Word reserved;
  const struct owner *bus, *driver, *class;
};
extern const char *dev_driver_string(const struct device *);

Word guest_driver_name(Word mode) {
  const struct owner driver = {"uart"}, bus = {"pci"}, class = {"tty"};
  const struct owner unnamed = {0};
  const struct owner *bad = (const struct owner *)1;
  struct device dev = {0, bad, &driver, bad};
  if (mode == 1)
    return (Word)dev_driver_string(0);
  if (mode == 2) {
    dev.driver = bad;
    return (Word)dev_driver_string(&dev);
  }
  if (mode == 3) {
    dev.driver = (const struct owner *)(Word)-4096;
    return (Word)dev_driver_string(&dev);
  }
  if (mode == 4)
    return (Word)dev_driver_string((const struct device *)(Word) -
                                   sizeof(Word));
  if (dev_driver_string(&dev) != driver.name)
    return 1;
  dev.driver = &unnamed;
  if (dev_driver_string(&dev))
    return 2;
  dev.driver = 0;
  dev.bus = &bus;
  if (dev_driver_string(&dev) != bus.name)
    return 3;
  dev.bus = 0;
  dev.class = &class;
  if (dev_driver_string(&dev) != class.name)
    return 4;
  dev.class = 0;
  const char *empty = dev_driver_string(&dev);
  if (!empty || *empty || dev_driver_string(&dev) != empty)
    return 5;
  if (mode == 5)
    *(volatile char *)empty = 'x';
  return 42;
}
