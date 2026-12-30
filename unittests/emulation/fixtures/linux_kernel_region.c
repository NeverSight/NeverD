//===- linux_kernel_region.c - I/O port reservations and platform data ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
typedef unsigned long long Wide;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_region\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

extern unsigned char ioport_resource;
extern void *request(void *, Word, Word, const char *,
                     int) __asm__("__request_region");
extern void *request_wide(void *, Wide, Wide, const char *,
                          int) __asm__("__request_region");
extern void release(void *, Word, Word) __asm__("__release_region");
extern void release_wide(void *, Wide, Wide) __asm__("__release_region");

Word guest_region(Word mode, Word wide) {
  void *root = &ioport_resource;
  if (mode == 1)
    root = &__this_module;
  const char *name = mode == 2 ? "other" : "sensor";
  const int flags = mode == 3 ? 0 : 0x400000;
  void *handle =
      wide ? request_wide(root, mode == 11 ? 0x10000002eULL : 0x2e,
                          mode == 12 ? 0x100000002ULL : 2, name, flags)
           : request(root, 0x2e, 2, name, flags);
  if (!handle)
    return 12;
  if (mode == 4)
    return *(volatile unsigned char *)handle;
  if (mode == 5)
    return (Word)handle;
  if (mode == 6)
    return (Word)request(root, 0x2f, 2, name, flags);
  if (mode == 7)
    root = &__this_module;
  if (wide)
    release_wide(root, 0x2e, mode == 8 ? 1 : 2);
  else
    release(root, 0x2e, mode == 8 ? 1 : 2);
  if (mode == 9)
    release(root, 0x2e, 2);
  if (mode == 10) {
    if (!request(root, 0x2e, 2, name, 0))
      return 19;
    release(root, 0x2e, 2);
  }
  return 42;
}

struct Resource {
  Word start, end;
  const char *name;
  Word flags, desc;
  struct Resource *parent, *sibling, *child;
};

struct WideResource {
  Wide start, end;
  const char *name;
  Word flags, desc;
  struct WideResource *parent, *sibling, *child;
#if __SIZEOF_LONG__ == 8
  Wide reserved[4];
#endif
};

extern void *platform_device_alloc(const char *, int);
extern int platform_device_add_resources(void *, const void *, unsigned);
extern int platform_device_add_data(void *, const void *, Word);
extern int platform_device_add(void *);
extern void platform_device_put(void *);
extern void platform_device_unregister(void *);
extern int acpi_check_resource_conflict(const void *);
extern int acpi_resources_are_enforced(void);

Word guest_platform_ports(Word mode, Word wide) {
  struct Resource r[] = {{0x300, 0x307, "ctrl", 0x100},
                         {0x308, 0x309, 0, 0x100}};
  struct WideResource x[] = {{0x300, 0x307, "ctrl", 0x100},
                             {0x308, 0x309, 0, 0x100}};
  unsigned char data[] = {0, 1, 0xff, 3};
  if (mode == 1)
    r[0].flags = 0x200;
  if (mode == 2)
    r[0].name = "name";
  if (mode == 3)
    r[1].parent = &r[0];
  if (mode == 4)
    data[3] = 4;
  if (mode == 5)
    x[1].end |= 1ULL << 32;
  const void *resources = wide ? (const void *)x : (const void *)r;
  if (acpi_resources_are_enforced() || acpi_check_resource_conflict(resources))
    return 16;
  void *device = platform_device_alloc("guest", 7);
  if (!device)
    return 12;
  int err = 0;
  if (mode != 6)
    err = platform_device_add_resources(device, resources, 2);
  if (!err && mode != 7)
    err = platform_device_add_data(device, data, mode == 8 ? 2 : sizeof(data));
  if (!err && mode == 9)
    err = platform_device_add_data(device, data, sizeof(data));
  if (!err)
    err = platform_device_add(device);
  if (err) {
    platform_device_put(device);
    return -err;
  }
  platform_device_unregister(device);
  return 42;
}

struct PlatformName {
  const volatile char *name;
};

Word guest_platform_name(Word mode) {
  struct PlatformName *device = platform_device_alloc("sensor", -1);
  if (!device)
    return 12;
  const volatile char *p = device->name;
  if (!p || p[0] != 's' || p[1] != 'e' || p[2] != 'n' || p[3] != 's' ||
      p[4] != 'o' || p[5] != 'r' || p[6] != 0)
    return 19;
  if (mode == 1) {
    platform_device_put(device);
    return 42;
  }
  if (mode == 3)
    return *(volatile unsigned char *)(device + 1);
  if (mode == 4)
    *(volatile char *)p = 'x';
  if (mode == 6)
    *(volatile Word *)device = 0;
  if (mode == 8)
    return 42;
  int error = platform_device_add(device);
  if (error) {
    platform_device_put(device);
    return -error;
  }
  platform_device_unregister(device);
  if (mode == 2)
    return *(volatile Word *)device;
  if (mode == 5)
    return p[0];
  return 42;
}
