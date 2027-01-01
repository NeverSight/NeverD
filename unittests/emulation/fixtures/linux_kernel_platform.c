//===- linux_kernel_platform.c - Platform device ownership ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_platform\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

struct Resource {
  Word start, end;
  const char *name;
  Word flags, desc;
  struct Resource *parent, *sibling, *child;
};
static const struct Resource guest_resources[] = {
    {0x100, 0x107, "control", 0x100}, {0x110, 0x111, "status", 0x100}};
struct WideResource {
  unsigned long long start, end;
  const char *name;
  Word flags, desc;
  struct WideResource *parent, *sibling, *child;
#if __SIZEOF_LONG__ == 8
  unsigned long long reserved[4];
#endif
};
static const struct WideResource wide_resources[] = {
    {0x200, 0x207, "control", 0x100}, {0x210, 0x211, "status", 0x100}};
struct Device;
extern struct Device *platform_device_alloc(const char *, int);
extern int platform_device_add_resources(struct Device *,
                                         const struct Resource *, unsigned);
extern int platform_device_add(struct Device *);
extern void platform_device_put(struct Device *);
extern void platform_device_del(struct Device *);
extern void platform_device_unregister(struct Device *);
extern int __platform_driver_register(void *, void *);
extern void platform_driver_unregister(void *);
static Word sensor[8];
static struct Device *device;

static int install(unsigned mode, const struct Resource *resources) {
  device =
      platform_device_alloc(mode == 2 ? "test" : "sensor", mode == 1 ? 7 : -1);
  if (!device)
    return -12;
  if (mode == 7)
    platform_device_put((struct Device *)((Word)device + 8));
  if (mode == 8)
    platform_device_unregister(device);
  if (mode == 11)
    return *(volatile int *)device;

  int err = 0;
  if (mode != 3 && mode != 12)
    err = platform_device_add_resources(device, resources + (mode == 5),
                                        mode == 4 ? 1 : 2);
  if (mode == 6)
    err = platform_device_add_resources(device, resources, 2);
  if (!err)
    err = platform_device_add(device);
  if (mode == 14)
    err = platform_device_add(device);
  if (err || mode == 9) {
    platform_device_put(device);
    device = 0;
  }
  return err;
}

Word guest_added_view(Word mode) {
  struct Device *p = platform_device_alloc("sensor", 1);
  if (!p)
    return 1;
  volatile unsigned *fields = (volatile unsigned *)p;
  if (mode == 1)
    return fields[0];
  if (platform_device_add(p))
    return 2;
  if (fields[0] != 161 || fields[1] != 43)
    return 3;
  if (mode == 2)
    fields[0] = 0;
  if (mode == 3)
    return fields[2];
  if (mode == 7)
    return 42;
  if (mode == 4 || mode == 6) {
    platform_device_del(p);
    if (mode == 4)
      return fields[1];
    platform_device_put(p);
  } else {
    platform_device_unregister(p);
    if (mode == 5)
      return fields[1];
  }
  return 42;
}

Word guest_delete_platform(Word mode) {
  struct Device *p = platform_device_alloc("sensor", 1);
  if (!p)
    return 1;
  if (mode == 1)
    platform_device_del(p);
  if (platform_device_add(p)) {
    platform_device_put(p);
    return 2;
  }
  platform_device_del(p);
  if (mode == 2)
    platform_device_del(p);
  if (mode == 3)
    platform_device_unregister(p);
  if (mode == 4)
    platform_device_add(p);
  platform_device_put(p);
  return 42;
}

Word guest_platform(Word mode) {
  if (mode == 13) {
    platform_device_put(0);
    platform_device_unregister(0);
  }
  const struct Resource *resources =
      mode == 15 ? (const struct Resource *)wide_resources : guest_resources;
  int err = install(mode, resources);
  if (err)
    return -err;
  platform_device_unregister(device);
  if (mode == 10)
    platform_device_unregister(device);
  return 42;
}

struct Info {
  void *parent, *fwnode;
  _Bool reused;
  const char *name;
  int id;
  const struct Resource *res;
  unsigned count;
  const void *data;
  Word size;
  unsigned long long dma_mask;
  const void *properties;
};
_Static_assert(sizeof(struct Info) == 10 * sizeof(Word) + 8,
               "platform_device_info");
extern struct Device *platform_device_register_full(const struct Info *);

Word guest_platform_full(Word mode) {
  struct Info info = {
      .name = "sensor", .id = -1, .res = guest_resources, .count = 2};
  if (mode == 2)
    info.id = -2;
  if (mode == 3)
    info.res++;
  if (mode == 4)
    info.parent = &sensor;
  if (mode == 5)
    info.dma_mask = 1ULL << 40;
  if (mode == 6)
    info.properties = &sensor;
  if (mode == 7)
    info.reused = 1;
  if (mode == 8)
    info.data = sensor;
  if (mode == 9)
    info.count = 1;
  if (mode == 10) {
    info.res = 0;
    info.count = 0;
  }
  struct Device *d = platform_device_register_full(&info);
  if ((Word)d >= (Word)-4095)
    return 0 - (Word)d;
  if (mode == 11)
    platform_device_put(d);
  platform_device_unregister(d);
  return 42;
}

struct Device {
  Word fields[12];
};
extern int platform_device_register(struct Device *);
extern int platform_add_devices(struct Device **, int);
extern int __platform_register_drivers(void *const *, unsigned, void *);
extern void platform_unregister_drivers(void *const *, unsigned);
static struct Device standalone, left, right;
static struct Device *panels[] = {&left, &right};
static Word hub[8];
static void *drivers[3] = {sensor, hub};

Word guest_platform_groups(Word mode) {
  int err = platform_device_register(&standalone);
  if (err)
    return -err;
  if (mode == 4)
    panels[0] = &right;
  err = platform_add_devices(panels, mode == 5 ? 1 : 2);
  if (!err) {
    if (mode == 6)
      drivers[1] = sensor;
    err = __platform_register_drivers(drivers, 2,
                                      mode == 7 ? sensor : &__this_module);
    if (!err) {
      if (mode == 8)
        drivers[0] = hub;
      platform_unregister_drivers(drivers, mode == 9 ? 1 : 2);
      if (mode == 10)
        platform_unregister_drivers(drivers, 2);
    }
    platform_device_unregister(&right);
    if (mode == 11)
      platform_device_unregister(&right);
    if (mode != 12)
      platform_device_unregister(&left);
  }
  platform_device_unregister(&standalone);
  return err ? -err : 42;
}

extern int timer_delete_sync(void *);
extern int del_timer_sync(void *);
static struct {
  Word tag;
  Word words[7];
} timeout;

Word guest_idle_timer(Word mode) {
  timeout.tag = 42;
  if (mode == 1)
    timeout.words[4] = 1;
  if (mode == 3)
    timeout.words[6] = 1;
  if (timer_delete_sync(timeout.words + (mode == 2)))
    return 0;
  if (mode == 4)
    timeout.words[0] = 1;
  return del_timer_sync(timeout.words) ? 0 : timeout.tag;
}

struct ID {
  int (*callback)(const struct ID *);
  const char *name;
  struct {
    unsigned char slot;
    char text[79];
  } matches[4];
  const struct Resource *data;
};
extern int dmi_check_system(const struct ID *);
static int found(const struct ID *entry) { return install(0, entry->data); }
static const struct ID systems[] = {
    {found, "guest", {{6, "NeverD"}}, guest_resources}, {0}};

int init_module(void) {
  if (!dmi_check_system(systems) || !device)
    return -19;
  int err = __platform_driver_register(sensor, &__this_module);
  if (err)
    platform_device_unregister(device);
  return err;
}

void cleanup_module(void) {
  platform_driver_unregister(sensor);
  platform_device_unregister(device);
}
