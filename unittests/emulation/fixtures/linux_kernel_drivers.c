//===- linux_kernel_drivers.c - Driver registration and unwind -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_drivers\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

// The guest treats these as opaque objects. The SPI exit passes the
// address of its embedded device_driver, unlike the other four buses.
static Word platform[4], sensor[4], controller[4], bridge[4], spi[8];
static const char name[] = "guest_drivers";
extern int __platform_driver_register(void *, void *);
extern int i2c_register_driver(void *, void *);
extern int __pci_register_driver(void *, void *, const char *);
extern int usb_register_driver(void *, void *, const char *);
extern int __spi_register_driver(void *, void *);
extern void platform_driver_unregister(void *);
extern void i2c_del_driver(void *);
extern void pci_unregister_driver(void *);
extern void usb_deregister(void *);
extern void driver_unregister(void *);

extern void add_taint(unsigned flag, unsigned lockdep);
extern int test_taint(unsigned flag);
extern unsigned long get_taint(void);

Word guest_taint(Word mode) {
  if (mode == 1) {
    add_taint(2, 1);
    return 0;
  }
  if (mode == 2)
    return test_taint(19);
  if (test_taint(2) || !test_taint(12) || get_taint() != 0x1000)
    return 1;
  add_taint(2, 0);
  add_taint(2, 0);
  return test_taint(2) == 1 && get_taint() == 0x1004 ? 42 : 2;
}

struct Fabric {
  void *owner;
  const char *alias;
  const char *name;
};
static const struct Fabric fabric = {&__this_module, 0, "demo"};
static const struct Fabric alt_fabric = {&__this_module, "virt", "demo_v"};
static const struct Fabric bad_fabric = {0, 0, "demo"};
static const struct Fabric copy_fabric = {&__this_module, 0, "demo"};
extern int target_register_template(const struct Fabric *);
extern void target_unregister_template(const struct Fabric *);

Word guest_target_fabrics(Word mode) {
  if (target_register_template(mode == 2 ? &bad_fabric : &fabric))
    return 1;
  const struct Fabric *other = mode == 3 ? &copy_fabric : &alt_fabric;
  int result = target_register_template(other);
  if (!result)
    target_unregister_template(other);
  target_unregister_template(&fabric);
  return result == (mode == 1 ? -12 : 0) ? 42 : 2;
}

typedef int (*DeviceVisitor)(void *, void *);
extern int driver_for_each_device(void *, void *, void *, DeviceVisitor);

static int visit_device(void *device, void *context) {
  return device == context ? 5 : 7;
}
static int other_visitor(void *device, void *context) { return 9; }

Word guest_driver_walk(Word mode) {
  if (mode == 11)
    pci_unregister_driver(controller);
  if (mode == 12) {
    if (__platform_driver_register(platform, &__this_module) != -19)
      return 1;
    platform_driver_unregister(platform);
    return 42;
  }
  int error = __pci_register_driver(controller, &__this_module, name);
  if (error) {
    pci_unregister_driver(mode == 8 ? bridge : controller);
    if (mode == 7)
      pci_unregister_driver(controller);
    return error == -19 ? 42 : 2;
  }
  if (mode == 4)
    pci_unregister_driver(controller);
  if (driver_for_each_device(controller + (mode == 1 ? 0 : 1),
                             mode == 2 ? bridge : (void *)0, controller,
                             mode == 3 ? other_visitor : visit_device))
    return 3;
  if (mode == 5 && driver_for_each_device(controller + 1, 0, 0, visit_device))
    return 4;
  pci_unregister_driver(controller);
  return 42;
}

int init_module(void) {
  int error = __platform_driver_register(platform, &__this_module);
  if (error)
    return error;
  error = i2c_register_driver(&__this_module, sensor);
  if (error)
    goto remove_platform;
  error = __pci_register_driver(controller, &__this_module, name);
  if (error)
    goto remove_sensor;
  error = usb_register_driver(bridge, &__this_module, name);
  if (error)
    goto remove_controller;
  error = __spi_register_driver(&__this_module, spi);
  if (!error)
    return 0;
  usb_deregister(bridge);
remove_controller:
  pci_unregister_driver(controller);
remove_sensor:
  i2c_del_driver(sensor);
remove_platform:
  platform_driver_unregister(platform);
  return error;
}

void cleanup_module(void) {
  driver_unregister(spi + 4);
  usb_deregister(bridge);
  pci_unregister_driver(controller);
  i2c_del_driver(sensor);
  platform_driver_unregister(platform);
}

// The modern entry accepts a const class. The legacy macro also passes
// its lock class key and needs a writable class.
static const Word device_class[4] = {7};
static Word old_class[4], class_key;
extern int class_register(const void *);
extern int __class_register(void *, void *);
extern void class_unregister(const void *);

Word guest_class_driver(Word mode) {
  const void *cls = mode == 1 || mode == 2 ? old_class : device_class;
  int error;
  if (mode >= 1 && mode <= 3)
    error = __class_register((void *)cls, mode == 2 ? 0 : &class_key);
  else
    error = class_register(cls);
  if (error)
    return (unsigned)-error;
  if (mode == 4) {
    class_unregister(old_class);
    return 1;
  }
  error = __platform_driver_register(platform, &__this_module);
  if (!error)
    platform_driver_unregister(platform);
  class_unregister(cls);
  return (unsigned)-error;
}

// These APIs receive only an object. An LED registration failure has
// to unwind the earlier trigger before releasing the misc device.
static Word misc_device[8], led_a[8], led_b[8];
extern int misc_register(void *);
extern void misc_deregister(void *);
extern int led_trigger_register(void *);
extern void led_trigger_unregister(void *);
extern void led_trigger_register_simple(const char *, void **);
extern void led_trigger_unregister_simple(void *);

void *trigger_slot = (void *)1;
void *other_slot;
Word guest_led(Word mode) {
  led_trigger_register_simple(mode == 1 ? "other" : "test-tx",
                              mode == 2 ? &other_slot : &trigger_slot);
  void *handle = trigger_slot;
  if (mode == 3)
    led_trigger_register_simple("test-tx", &other_slot);
  led_trigger_unregister_simple(mode == 4 ? (void *)&other_slot : handle);
  if (mode == 5)
    led_trigger_unregister_simple(handle);
  return trigger_slot == handle ? (Word)handle : 1;
}

Word guest_accessories(Word mode) {
  int error = misc_register(mode == 1 ? (void *)device_class : misc_device);
  if (error)
    return (unsigned)-error;
  error = led_trigger_register(led_a);
  if (error)
    goto out_misc;
  error = led_trigger_register(led_b);
  if (!error)
    led_trigger_unregister(mode == 2 ? misc_device : led_b);
  led_trigger_unregister(led_a);
out_misc:
  misc_deregister(misc_device);
  return (unsigned)-error;
}

struct work {
  volatile Word data;
  void *next, *prev;
  void (*function)(struct work *);
};

static struct work task, other_task;
extern _Bool queue_work_on(int, void *, struct work *);
extern _Bool cancel_work_sync(struct work *);
extern _Bool flush_work(struct work *);
static void worker(struct work *w) { w->data = 42; }

// Mirror DECLARE_WORK with a static self-linked entry and a real function
// relocation. Flushing the idle item must leave all four words unchanged.
static struct work preset = {(Word)0x7fffffff << 5, &preset.next, &preset.next,
                             worker};
Word guest_static_work(void) {
  if (flush_work(&preset) || preset.data != ((Word)0x7fffffff << 5) ||
      preset.next != &preset.next || preset.prev != &preset.next ||
      preset.function != worker)
    return 1;
  return 42;
}

Word guest_flush(Word mode) {
  Word idle = (Word)0x7fffffff << 21;
  task.data = idle;
  task.next = task.prev = &task.next;
  task.function = worker;
  if (mode == 1 || mode == 2) {
    if (!queue_work_on(32, (void *)0x4b000000UL, &task))
      return 1;
    if (mode == 2 && !cancel_work_sync(&task))
      return 2;
  }
  if (mode == 3)
    task.function = 0;
  if (mode == 4)
    return flush_work(&other_task);
  if (flush_work(&task) || task.data != idle)
    return 3;
  return 42;
}

// The supervisor must never run worker. An ordinary idle work item
// stays pending until an explicit cancellation, even across a duplicate.
Word guest_deferred(Word mode) {
  Word idle = (Word)0x7fffffff << (mode == 1 ? 5 : 21);
  void *queue = (void *)0x4b000000UL;
  task.data = idle;
  task.next = task.prev = &task.next;
  task.function = worker;
  if (mode == 3)
    return queue_work_on(8, queue, &task);
  if (mode == 4)
    return queue_work_on(32, &other_task, &task);
  if (mode == 5)
    return queue_work_on(32, queue, &other_task);
  if (mode == 6)
    task.data |= 0x20;
  if (mode == 7)
    task.prev = &other_task;
  if (mode == 8)
    task.function = 0;
  if (mode == 9)
    task.data |= 1;
  if (mode >= 6 && mode <= 9)
    return queue_work_on(32, queue, &task);
  if (cancel_work_sync(&task) || !queue_work_on(32, queue, &task) ||
      task.data != (idle | 1))
    return 1;
  if (mode == 2)
    return 42;
  if (mode == 10) {
    task.data = idle;
    return cancel_work_sync(&task);
  }
  if (mode == 11) {
    task.function = 0;
    return cancel_work_sync(&task);
  }
  if (queue_work_on(32, queue, &task) || !cancel_work_sync(&task) ||
      task.data != idle || cancel_work_sync(&task))
    return 2;
  if (!queue_work_on(32, queue, &task) || !cancel_work_sync(&task) ||
      task.data != idle)
    return 3;
  return 42;
}

int guest_register_platform(Word mode) {
  return __platform_driver_register(mode == 1 ? sensor : platform,
                                    mode == 2 ? sensor : &__this_module);
}

void guest_release_platform(Word mode) {
  if (mode == 1)
    platform_driver_unregister(sensor);
  else if (mode == 2)
    i2c_del_driver(platform);
  else
    platform_driver_unregister(platform);
}

// Reuse the same storage after each unregister. HDA takes the module
// name before the owner. serdev passes the address of its first member.
extern int __hid_register_driver(void *, void *, const char *);
extern void hid_unregister_driver(void *);
extern int __serio_register_driver(void *, void *, const char *);
extern void serio_unregister_driver(void *);
extern int __auxiliary_driver_register(void *, void *, const char *);
extern void auxiliary_driver_unregister(void *);
extern int __vmbus_driver_register(void *, void *, const char *);
extern void vmbus_driver_unregister(void *);
extern int __hda_codec_driver_register(void *, const char *, void *);
extern void hda_codec_driver_unregister(void *);
extern int mipi_dsi_driver_register_full(void *, void *);
extern void mipi_dsi_driver_unregister(void *);
extern int __wmi_driver_register(void *, void *);
extern void wmi_driver_unregister(void *);
extern int __sdw_register_driver(void *, void *);
extern void sdw_unregister_driver(void *);
extern int __serdev_device_driver_register(void *, void *);
extern int __register_virtio_driver(void *, void *);
extern void unregister_virtio_driver(void *);
extern int __sdio_register_driver(void *, void *);
extern void sdio_unregister_driver(void *);
extern int __acpi_bus_register_driver(void *, void *);
extern void acpi_bus_unregister_driver(void *);

extern _Bool hv_is_hyperv_initialized(void);
int guest_vmbus_init(void) {
  if (!hv_is_hyperv_initialized())
    return -19;
  int error = __vmbus_driver_register(sensor, &__this_module, name);
  if (!error)
    vmbus_driver_unregister(sensor);
  return error;
}

int guest_register_devices(void) {
  int error;
  error = __hid_register_driver(sensor, &__this_module, name);
  if (error)
    return error;
  hid_unregister_driver(sensor);
  error = __serio_register_driver(sensor, &__this_module, name);
  if (error)
    return error;
  serio_unregister_driver(sensor);
  error = __auxiliary_driver_register(sensor, &__this_module, name);
  if (error)
    return error;
  auxiliary_driver_unregister(sensor);
  error = __vmbus_driver_register(sensor, &__this_module, name);
  if (error)
    return error;
  vmbus_driver_unregister(sensor);
  error = __hda_codec_driver_register(sensor, name, &__this_module);
  if (error)
    return error;
  hda_codec_driver_unregister(sensor);
  error = mipi_dsi_driver_register_full(sensor, &__this_module);
  if (error)
    return error;
  mipi_dsi_driver_unregister(sensor);
  error = __wmi_driver_register(sensor, &__this_module);
  if (error)
    return error;
  wmi_driver_unregister(sensor);
  error = __sdw_register_driver(sensor, &__this_module);
  if (error)
    return error;
  sdw_unregister_driver(sensor);
  error = __serdev_device_driver_register(sensor, &__this_module);
  if (error)
    return error;
  driver_unregister(sensor);
  error = __register_virtio_driver(sensor, &__this_module);
  if (error)
    return error;
  unregister_virtio_driver(sensor);
  error = __sdio_register_driver(sensor, &__this_module);
  if (error)
    return error;
  sdio_unregister_driver(sensor);
  error = __acpi_bus_register_driver(sensor, &__this_module);
  if (error)
    return error;
  acpi_bus_unregister_driver(sensor);
  return 0;
}

extern int usb_disabled(void);
extern _Bool drm_firmware_drivers_only(void);
extern _Bool video_firmware_drivers_only(void);
extern void ___drm_dbg(void *, unsigned, const char *, ...);
extern void __drm_dev_dbg(void *, const void *, unsigned, const char *, ...);

Word guest_firmware_policy(void) {
  Word usb = usb_disabled();
  Word drm = drm_firmware_drivers_only();
  Word video = video_firmware_drivers_only();
  return usb | (drm << 1) | (video << 2);
}

Word guest_driver_policy(void) {
  Word usb = usb_disabled();
  Word drm = drm_firmware_drivers_only();
  Word video = video_firmware_drivers_only();
  ___drm_dbg(0, 0, "usb %u\n", (unsigned)usb);
  ___drm_dbg(0, 3, "video %u:%u", (unsigned)drm, (unsigned)video);
  return usb | (drm << 1) | (video << 2);
}

Word guest_drm_device(Word descriptor, Word device, unsigned category,
                      const char *format) {
  __drm_dev_dbg((void *)descriptor, (void *)device, category,
                format ? format : "gpu %u:%u:%u:%u:%u", 12U, 34U, 56U, 78U,
                90U);
  return 42;
}

Word guest_drm_debug(Word descriptor, unsigned category, const char *format) {
  ___drm_dbg((void *)descriptor, category, format);
  return 42;
}

// On older kernels an embedded owner is supplied by the module. A
// modern two-argument call must not silently accept the legacy layout.
// The i386 owner occupies the last four bytes and is not 8-byte aligned.
enum { owner_slot = sizeof(Word) == 4 ? 3 : 2 };
static Word legacy_driver[4] = {[owner_slot] = (Word)&__this_module};
extern int register_virtio_driver(void *);
extern int sdio_register_driver(void *);
extern int acpi_bus_register_driver(void *);

extern int amba_driver_register(void *);
extern void amba_driver_unregister(void *);
extern int pnp_register_driver(void *);
extern void pnp_unregister_driver(void *);
extern int __dp_aux_dp_driver_register(void *, void *);
extern void dp_aux_dp_driver_unregister(void *);
static Word panel_aux[4], pnp_driver[4];

Word guest_extra_buses(Word mode) {
  int error = amba_driver_register(legacy_driver);
  if (error)
    return -error;
  error = pnp_register_driver(pnp_driver);
  if (error)
    goto out_amba;
  error =
      __dp_aux_dp_driver_register(panel_aux, mode == 1 ? 0 : &__this_module);
  if (!error)
    dp_aux_dp_driver_unregister(mode == 2 ? pnp_driver : panel_aux);
  pnp_unregister_driver(pnp_driver);
out_amba:
  amba_driver_unregister(legacy_driver);
  return error ? -error : 42;
}

Word guest_legacy_buses(Word mode) {
  if (mode == 1)
    legacy_driver[owner_slot] = 0;
  int error = mode == 2
                  ? __register_virtio_driver(legacy_driver, &__this_module)
                  : register_virtio_driver(legacy_driver);
  if (error)
    return (unsigned)-error;
  unregister_virtio_driver(legacy_driver);
  error = sdio_register_driver(legacy_driver);
  if (error)
    return (unsigned)-error;
  sdio_unregister_driver(legacy_driver);
  error = acpi_bus_register_driver(legacy_driver);
  if (!error)
    acpi_bus_unregister_driver(legacy_driver);
  return (unsigned)-error;
}

extern void *alloc_workqueue(const char *, unsigned, int, ...);
extern void *alloc_workqueue_noprof(const char *, unsigned, int, ...);
extern void flush_workqueue(void *);
extern void __flush_workqueue(void *);
extern void drain_workqueue(void *);
extern void destroy_workqueue(void *);
extern int __register_blkdev(unsigned, const char *, void *);
extern void unregister_blkdev(unsigned, const char *);

Word guest_disk(Word mode) {
  void *queue;
  if (mode == 1)
    queue = alloc_workqueue_noprof("guest-storage-7", 4, 1);
  else if (mode == 7)
    queue = alloc_workqueue("guest-%llx-%u", 4, 1, 0x100000007ULL, 9u);
  else
    queue = alloc_workqueue("guest-%s-%u", 4, 1, "storage", 7u);
  if (!queue)
    return 12;
  drain_workqueue(queue);
  unsigned requested = mode == 1 ? 511 : 0;
  int major = __register_blkdev(requested, "guestblk", mode == 2 ? queue : 0);
  if (major < 0) {
    destroy_workqueue(queue);
    return (unsigned)-major;
  }
  if (requested) {
    if (major != 0)
      return 1;
    major = requested;
  }
  int error = __register_virtio_driver(sensor, &__this_module);
  if (!error)
    unregister_virtio_driver(sensor);
  unregister_blkdev(mode == 3 ? major + 1 : major,
                    mode == 4 ? "other" : "guestblk");
  destroy_workqueue(mode == 5 ? sensor : queue);
  if (mode == 6)
    destroy_workqueue(queue);
  if (mode == 8)
    drain_workqueue(queue);
  return error ? (Word)(unsigned)-error : (Word)major;
}

Word guest_owned_work(Word mode) {
  if (mode == 1)
    return guest_deferred(0);
  void *queue = alloc_workqueue("task", 0, 0);
  if (!queue)
    return 12;
  if (mode == 2)
    destroy_workqueue(queue);
  if (mode == 4)
    flush_workqueue(queue);
  Word value = guest_deferred(mode == 3 || mode == 5 || mode == 8 ? 2 : 0);
  if (mode == 8)
    drain_workqueue(queue);
  if (mode == 4 || mode == 5 || mode == 7)
    __flush_workqueue(mode == 7 ? sensor : queue);
  destroy_workqueue(queue);
  if (mode == 6)
    flush_workqueue(queue);
  return value;
}

static const Word guest_transport[4] = {10}, peer_transport[4] = {20};
static Word guest_filesystem[4];
extern int vsock_core_register(const void *, int);
extern void vsock_core_unregister(const void *);
extern int register_filesystem(void *);
extern int unregister_filesystem(void *);

Word guest_transports(Word mode) {
  int error = vsock_core_register(guest_transport, 2);
  if (error)
    return (unsigned)-error;
  if (mode == 4)
    vsock_core_unregister(guest_transport);
  error = vsock_core_register(peer_transport, mode == 1 || mode == 4 ? 3 : 9);
  if (error)
    goto done;
  error =
      register_filesystem(mode == 5 ? (void *)device_class : guest_filesystem);
  if (!error) {
    error = unregister_filesystem(mode == 2 ? sensor : guest_filesystem);
    if (mode == 3)
      error = unregister_filesystem(guest_filesystem);
  }
  vsock_core_unregister(peer_transport);
done:
  if (mode != 4)
    vsock_core_unregister(guest_transport);
  return (unsigned)-error;
}

typedef int (*CPUAction)(unsigned, void *);
extern int __cpuhp_setup_state(int, const char *, _Bool, CPUAction, CPUAction,
                               _Bool);
extern void __cpuhp_remove_state(int, _Bool);
static volatile unsigned callbacks;
static int cpu_online(unsigned cpu, void *node) {
  (void)node;
  callbacks++;
  return (int)cpu;
}
static int cpu_dead(unsigned cpu, void *node) {
  (void)node;
  callbacks++;
  return -(int)cpu;
}

static volatile Word hp_mode;
static int cpu_setup_device(unsigned cpu) {
  if (cpu || callbacks)
    return -22;
  ++callbacks;
  if (hp_mode == 3)
    return 1;
  if (hp_mode == 4)
    __cpuhp_remove_state(205, 1);
  return __register_virtio_driver(sensor, &__this_module);
}
static int cpu_remove_device(unsigned cpu) {
  if (cpu || callbacks != 1)
    return -22;
  ++callbacks;
  if (hp_mode == 5)
    return -16;
  unregister_virtio_driver(sensor);
  return 0;
}

Word guest_cpu_callbacks(Word mode) {
  hp_mode = mode;
  int state = __cpuhp_setup_state(mode == 6 ? 10 : 201, "guest:device", 1,
                                  (CPUAction)cpu_setup_device,
                                  (CPUAction)cpu_remove_device, 0);
  if (mode == 1)
    return state == -19 && callbacks == 1 ? 42 : 1;
  if (mode == 2)
    return state == -28 && !callbacks ? 42 : 2;
  if (state != (mode == 6 ? 0 : 205) || callbacks != 1)
    return 3;
  __cpuhp_remove_state(mode == 6 ? 10 : state, 1);
  return callbacks == 2 ? 42 : 4;
}

Word guest_cpu_states(Word mode) {
  int state = __cpuhp_setup_state(
      mode == 4 ? 203 : 201, mode == 5 ? "bad" : "guest:online", mode == 1,
      mode == 3 ? 0 : cpu_online, cpu_dead, mode != 2);
  if (state < 0)
    return (unsigned)-state;
  int error = __cpuhp_setup_state(mode == 9 ? state : 10, "guest:dead", 0, 0,
                                  cpu_dead, 1);
  if (!error) {
    error = __register_virtio_driver(sensor, &__this_module);
    if (!error)
      unregister_virtio_driver(sensor);
    __cpuhp_remove_state(10, 0);
  }
  __cpuhp_remove_state(mode == 6 ? 201 : state, mode == 7);
  if (mode == 8)
    __cpuhp_remove_state(state, 0);
  if (callbacks)
    return 1;
  return error ? (Word)(unsigned)-error : (Word)state;
}

extern int __cond_resched(void);
#if defined(__x86_64__) || defined(__i386__)
extern int __SCT__might_resched(void);
extern int __SCT__cond_resched(void);
#endif
Word guest_reschedule(void) {
  if (__cond_resched())
    return 1;
#if defined(__x86_64__) || defined(__i386__)
  if (__SCT__might_resched() || __SCT__cond_resched())
    return 2;
#endif
  return 42;
}

extern int usb_register_device_driver(void *, void *);
extern void usb_deregister_device_driver(void *);
Word guest_usb_selector(void) {
  int error = usb_register_device_driver(controller, &__this_module);
  if (!error) {
    error = usb_register_driver(bridge, &__this_module, name);
    if (!error) {
      usb_deregister(bridge);
      usb_deregister_device_driver(controller);
    }
  }
  return (unsigned)-error;
}

extern void *sas_attach_transport(void *);
extern void *sas_domain_attach_transport(void *);
extern void sas_release_transport(void *);
Word guest_sas(Word mode) {
  void *transport = sas_attach_transport(sensor);
  if (!transport)
    return 12;
  void *domain = sas_domain_attach_transport(controller);
  if (domain)
    sas_release_transport(mode == 1 ? controller : domain);
  sas_release_transport(transport);
  if (mode == 2)
    sas_release_transport(transport);
  return domain ? 42 : 12;
}

extern void *fc_attach_transport(void *);
extern void *spi_attach_transport(void *);
extern void fc_release_transport(void *);
extern void spi_release_transport(void *);
Word guest_fc_spi(Word mode) {
  void *fc = fc_attach_transport(sensor);
  if (!fc)
    return 12;
  void *parallel = spi_attach_transport(controller);
  if (parallel)
    spi_release_transport(mode == 1 ? fc : parallel);
  fc_release_transport(fc);
  if (mode == 2)
    fc_release_transport(fc);
  return parallel ? 42 : 12;
}

extern void *iscsi_register_transport(void *);
extern void iscsi_unregister_transport(void *);
Word guest_iscsi(Word mode) {
  void *handle = iscsi_register_transport(sensor);
  if (!handle)
    return 12;
  iscsi_unregister_transport(mode == 1 ? handle : sensor);
  return 42;
}

extern void _raw_spin_lock(unsigned *);
extern int _raw_spin_trylock(unsigned *);
extern void _raw_spin_unlock(unsigned *);

Word guest_plain_lock(Word mode) {
  unsigned lock = mode == 1 ? 1 : mode == 2 ? 0x100 : 0;
  if (mode == 3) {
    _raw_spin_unlock(&lock);
    return 1;
  }
  _raw_spin_lock(&lock);
  if (lock != 1 || _raw_spin_trylock(&lock))
    return 2;
  _raw_spin_unlock(&lock);
  if (lock || !_raw_spin_trylock(&lock) || lock != 1)
    return 3;
  _raw_spin_unlock(&lock);
  return lock ? 4 : 42;
}

struct guest_array {
  unsigned lock, flags;
  void *head;
};
extern void ida_destroy(void *);
extern void xa_destroy(void *);
static const struct guest_array readonly_array = {0, 0, 0};
extern void *xa_find(void *, Word *, Word, unsigned);
extern void *xa_find_after(void *, Word *, Word, unsigned);
Word guest_array_probe(Word after, void *root, Word *index, Word max,
                       unsigned mark) {
  return (Word)(after ? xa_find_after(root, index, max, mark)
                      : xa_find(root, index, max, mark));
}

Word guest_array_search(Word mode, Word shift) {
  unsigned alloc = (1u << (shift & 31)) | 4u;
  struct guest_array array = {mode == 1, mode == 2 ? 3u : alloc,
                              mode == 3 ? sensor : 0};
  void *p = mode == 4 ? (void *)&readonly_array : &array;
  Word index = 7;
  Word *where = mode == 5   ? (Word *)0
                : mode == 6 ? (Word *)((unsigned char *)&index + 1)
                : mode == 7 ? (Word *)0x22000000
                            : &index;
  if (xa_find(p, where, 20, mode == 8 ? 3u : 8u) || index != 7)
    return 1;
  if (xa_find_after(p, &index, 6, 0) || index != 7)
    return 2;
  index = ~(Word)0;
  if (xa_find_after(p, &index, index, 1) || index != ~(Word)0)
    return 3;
  if (xa_find(p, &index, index, 2) || index != ~(Word)0)
    return 4;
  return !array.lock && array.flags == alloc && !array.head ? 42 : 5;
}

Word guest_array_cleanup(Word mode, Word shift) {
  unsigned mark = 1u << (shift & 31);
  unsigned flags = mode == 1   ? mark | 4
                   : mode == 2 ? 0
                   : mode == 3 ? 12
                               : mark | 5;
  if (mode == 7)
    flags |= 2;
  if (mode == 8)
    flags &= ~mark;
  struct guest_array array = {mode == 4, flags, mode == 5 ? sensor : 0};
  if (mode == 6)
    xa_destroy((void *)&readonly_array);
  else if ((mode >= 1 && mode <= 3) || mode == 7)
    xa_destroy(&array);
  else
    ida_destroy(&array);
  return array.lock || array.head || array.flags != flags ? 1 : 42;
}

Word guest_major_collision(Word mode) {
  if (__register_blkdev(260, "disk1", 0))
    return 1;
  if (mode == 1)
    unregister_blkdev(260, "disk1");
  int major = __register_blkdev(mode == 2 ? 260 : 0, "disk2", 0);
  if (major > 0)
    unregister_blkdev(major, "disk2");
  if (mode != 1)
    unregister_blkdev(260, "disk1");
  return major < 0 ? (Word)(unsigned)-major : (Word)major;
}

// Only the disabled-debugfs ABI is exercised. Values remain opaque.
extern void debugfs_create_u8(const char *, unsigned short, void *, void *);
extern void debugfs_create_u16(const char *, unsigned short, void *, void *);
extern void debugfs_create_u32(const char *, unsigned short, void *, void *);
extern void debugfs_create_u64(const char *, unsigned short, void *, void *);
extern void debugfs_create_x8(const char *, unsigned short, void *, void *);
extern void debugfs_create_x16(const char *, unsigned short, void *, void *);
extern void debugfs_create_x32(const char *, unsigned short, void *, void *);
extern void debugfs_create_x64(const char *, unsigned short, void *, void *);
extern void debugfs_create_size_t(const char *, unsigned short, void *, void *);
extern void debugfs_create_atomic_t(const char *, unsigned short, void *,
                                    void *);
extern void debugfs_create_str(const char *, unsigned short, void *, void *);
extern void debugfs_create_regset32(const char *, unsigned short, void *,
                                    void *);
extern void debugfs_create_u32_array(const char *, unsigned short, void *,
                                     void *);
extern void *debugfs_create_blob(const char *, unsigned short, void *, void *);
extern _Bool debugfs_initialized(void);
extern void *debugfs_create_dir(const char *, void *);
extern void *debugfs_create_file(const char *, unsigned short, void *, void *,
                                 const void *);
extern void *debugfs_create_file_unsafe(const char *, unsigned short, void *,
                                        void *, const void *);
extern void *debugfs_create_file_full(const char *, unsigned short, void *,
                                      void *, const void *, const void *);
extern void *debugfs_create_file_short(const char *, unsigned short, void *,
                                       void *, const void *, const void *);
extern void debugfs_create_file_size(const char *, unsigned short, void *,
                                     void *, const void *, long long);
extern void *debugfs_lookup(const char *, void *);
extern void debugfs_lookup_and_remove(const char *, void *);
extern void debugfs_remove(void *);

extern void *old_bool(const char *, unsigned short, void *,
                      _Bool *) __asm__("debugfs_create_bool");
extern void *old_ulong(const char *, unsigned short, void *,
                       Word *) __asm__("debugfs_create_ulong");
extern void debugfs_create_bool(const char *, unsigned short, void *, _Bool *);
extern void debugfs_create_ulong(const char *, unsigned short, void *, Word *);

Word guest_debugfs_value_abi(Word legacy) {
  _Bool flag = 1;
  Word number = 0x1234;
  if (legacy) {
    if (old_bool("flag", 0444, 0, &flag) != (void *)-1L ||
        old_ulong("number", 0600, 0, &number) != (void *)-1L)
      return 1;
  } else {
    debugfs_create_bool("flag", 0444, 0, &flag);
    debugfs_create_ulong("number", 0600, 0, &number);
  }
  return flag && number == 0x1234 ? 42 : 2;
}

Word guest_debugfs_disabled(Word mode) {
  if (mode == 1) {
    debugfs_remove(platform);
    return 0;
  }
  if (mode == 2)
    return (Word)debugfs_create_file("dir", 0040700, 0, 0, 0);
  if (mode == 3 || mode == 4) {
    debugfs_create_u32_array("array", mode == 3 ? 0040700 : 0444, 0, 0);
    return 0;
  }
  if (debugfs_initialized() || debugfs_lookup(name, 0))
    return 1;
  void *denied = (void *)-1L;
  void *dir = debugfs_create_dir(name, 0);
  if (dir != denied || debugfs_create_file("old", 0600, dir, 0, 0) != denied ||
      debugfs_create_file_unsafe("raw", 0100400, dir, 0, 0) != denied ||
      debugfs_create_file_full("full", 0400, dir, 0, 0, 0) != denied ||
      debugfs_create_file_short("short", 0400, dir, 0, 0, 0) != denied)
    return 2;
  debugfs_create_file_size("sized", 0600, dir, 0, 0, 7);
  debugfs_create_u8("u8", 0400, dir, (void *)1);
  debugfs_create_u16("u16", 0200, dir, (void *)1);
  debugfs_create_u32("u32", 0600, dir, (void *)1);
  debugfs_create_u64("u64", 0100444, dir, (void *)1);
  debugfs_create_x8("x8", 0400, dir, (void *)1);
  debugfs_create_x16("x16", 0200, dir, (void *)1);
  debugfs_create_x32("x32", 0600, dir, (void *)1);
  debugfs_create_x64("x64", 0100444, dir, (void *)1);
  debugfs_create_size_t("size_t", 0400, dir, (void *)1);
  debugfs_create_atomic_t("atomic_t", 0200, dir, (void *)1);
  debugfs_create_str("str", 0600, dir, (void *)1);
  debugfs_create_regset32("regset32", 0100444, dir, (void *)1);
  debugfs_create_u32_array("u32_array", 0400, dir, (void *)1);
  if (debugfs_create_blob("blob", 0040700, dir, (void *)1) != denied)
    return 3;
  debugfs_lookup_and_remove(name, 0);
  debugfs_remove(0);
  debugfs_remove(dir);
  return 42;
}

extern unsigned char *__tty_alloc_driver(unsigned, void *, Word);
extern int tty_register_driver(void *);
extern int register_chrdev_region(unsigned, unsigned, const char *);
extern void tty_unregister_driver(void *);
extern void tty_driver_kref_put(void *);
extern void tty_termios_encode_baud_rate(void *, unsigned, unsigned);
extern int bus_register(const void *);
extern void bus_unregister(const void *);
extern void kfree(const void *);
extern void idr_destroy(void *);

static const Word serial_ops[4] = {7};
static const Word serial_bus[4] = {11};

Word guest_bus_type(void) {
  int error = bus_register(serial_bus);
  if (error)
    return -error;
  bus_unregister(serial_bus);
  return 42;
}

// Exercise both the legacy allocation wrapper (flags set by the caller)
// and the newer typed, dynamic-device allocation. Check the guest ABI
// before writing any fields, including the last slot of each array.
Word guest_serial(Word mode, Word layout) {
  const unsigned wide = layout == 2, legacy = layout == 0;
  const unsigned ilp32 = sizeof(Word) == 4;
  const unsigned cdevs = ilp32 && !legacy ? 4 : 8;
  const unsigned major = ilp32 ? (legacy ? 28 : 24) : 44;
  const unsigned settings =
      ilp32 ? (legacy || wide ? 44 : 40) : (wide ? 64 : 60);
  const unsigned flags =
      ilp32 ? (legacy || wide ? 88 : 84) : (wide ? 112 : 104);
  const unsigned arrays =
      ilp32 ? (legacy || wide ? 100 : 96) : (wide ? 136 : 128);
  const unsigned ops =
      ilp32 ? (legacy || wide ? 116 : 112) : (wide ? 168 : 160);
  const Word requested = mode == 16 ? 524 : 12;
  unsigned char *p = __tty_alloc_driver(4, mode == 1 ? sensor : &__this_module,
                                        legacy ? 0 : requested);
  if ((Word)p >= (Word)-4095)
    return 0 - (Word)p;
  if (!p || *(Word *)(p + cdevs + sizeof(Word)) != (Word)&__this_module ||
      *(unsigned *)(p + major + 8) != 4 || *(unsigned *)(p + 4 * legacy) != 1 ||
      (legacy && *(unsigned *)p != 0x5402) ||
      *(Word *)(p + flags) != (legacy ? 0 : requested) || *(Word *)(p + ops))
    return 101;
  for (unsigned i = 0; i < 4; ++i) {
    Word *array = *(Word **)(p + (i ? arrays + (i - 1) * sizeof(Word) : cdevs));
    if (!array || array[0] || array[3])
      return 102;
  }
  if (mode == 2)
    kfree(p);
  if (mode == 3)
    tty_unregister_driver(p);
  if (mode == 4)
    *(unsigned *)(p + 4 * legacy) = 2;
  if (mode == 5)
    *(Word *)(p + arrays + sizeof(Word)) = 0;
  if (mode == 6)
    *(Word *)(p + cdevs + sizeof(Word)) = (Word)sensor;
  int error = bus_register(serial_bus);
  if (error)
    goto put;
  *(const char **)(p + cdevs + 2 * sizeof(Word)) = "serial";
  *(const char **)(p + cdevs + 3 * sizeof(Word)) = mode == 7 ? "badS" : "ttyS";
  *(unsigned *)(p + major) = mode == 14 ? 0 : 4;
  *(unsigned *)(p + major + 4) = 64;
  if (wide) {
    *(unsigned *)(p + major + 12) = 2;
    *(unsigned *)(p + major + 16) = mode == 8 ? 2 : 1;
  } else {
    *(unsigned short *)(p + major + 12) = 3;
    *(unsigned short *)(p + major + 14) = mode == 8 ? 2 : 1;
  }
  *(Word *)(p + flags) = mode == 9 ? 4 : requested;
  unsigned *termios = (unsigned *)(p + settings);
  if (mode == 17)
    tty_termios_encode_baud_rate(termios + 1, 9600, 9600);
  if (mode == 16) {
    termios[2] = 0x4b0;
    termios[8] = 123;
    tty_termios_encode_baud_rate(termios, 115200, 115200);
    if (termios[2] != 0x14b2 || termios[9] != 115200 || termios[10] != 115200)
      return 105;
    tty_termios_encode_baud_rate(termios, 9650, 38400);
    if (termios[2] != 0xd04bf || termios[9] != 9650 || termios[10] != 38400)
      return 106;
    tty_termios_encode_baud_rate(termios, 9600, 9600);
    if (termios[2] != 0xd04bd)
      return 107;
    termios[2] = 0x14b0;
    tty_termios_encode_baud_rate(termios, 9620, 9620);
    if (termios[2] != 0x14b0 || termios[9] != 9620)
      return 108;
    tty_termios_encode_baud_rate(termios, 12345, 0);
    if (termios[2] != 0x4b0 || termios[9] || termios[10] || termios[8] != 123)
      return 109;
  }
  *(const Word **)(p + ops) = mode == 10 ? serial_bus : serial_ops;
  error = tty_register_driver(p);
  if (!error) {
    if (*(Word *)(p + flags) != (requested | 1) ||
        *(unsigned *)(p + major) != (mode == 14 ? 244 : 4))
      return 103;
    if (mode == 11)
      return 42;
    if (mode == 18)
      tty_termios_encode_baud_rate(termios, 9600, 9600);
    if (mode == 19)
      register_chrdev_region((4u << 20) | 67u, 2, "overlap");
    if (mode == 12)
      tty_driver_kref_put(p);
    tty_unregister_driver(p);
    if (mode == 13)
      tty_unregister_driver(p);
  } else if (*(Word *)(p + flags) != requested ||
             *(unsigned *)(p + major) != (mode == 14 ? 0 : 4))
    return 104;
  bus_unregister(serial_bus);
put:
  tty_driver_kref_put(p);
  if (mode == 15)
    tty_driver_kref_put(p);
  return error ? -error : 42;
}

extern int usb_serial_register_drivers(void *const *, const char *,
                                       const void *);
extern int __usb_serial_register_drivers(void *const *, void *, const char *,
                                         const void *);
extern void usb_serial_deregister_drivers(void *const *);

static void *const usb_group[] = {sensor, bridge, 0};
static void *changed_group[] = {sensor, bridge, 0};
static void *const unterminated_group[] = {sensor, bridge, controller};
// Two usb_device_id entries, including the terminator.
static const Word usb_ids[sizeof(Word) == 4 ? 12 : 8] = {0x1234};

Word guest_serial_array(Word mode) {
  void *const *table = mode == 4    ? unterminated_group
                       : mode == 12 ? changed_group
                                    : usb_group;
  if (mode == 13)
    __platform_driver_register(sensor, &__this_module);
  int error;
  if (mode == 1)
    error = usb_serial_register_drivers(table, "group", usb_ids);
  else
    error = __usb_serial_register_drivers(
        table, mode == 2 ? sensor : &__this_module,
        mode == 3 ? "other" : "group", mode == 5 ? serial_ops : usb_ids);
  if (error)
    return -error;
  if (mode == 6)
    __usb_serial_register_drivers(table, &__this_module, "group", usb_ids);
  if (mode == 12)
    changed_group[1] = controller;
  if (mode == 14)
    __platform_driver_register(sensor, &__this_module);
  usb_serial_deregister_drivers(mode == 7 ? unterminated_group : table);
  return 42;
}

extern void *__kmalloc(Word, unsigned);
extern int driver_register(void *);
extern int driver_attach(void *);
extern void driver_remove_file(void *, const void *);

static Word serial_child[12];
static const Word child_file[4] = {37};

// An embedded device_driver links to a registered bus and a parent allocated
// by the module. Both registrations must end before freeing the parent.
Word guest_serial_core(Word mode) {
  int error = bus_register(serial_bus);
  if (error)
    return -error;
  Word *parent = __kmalloc(mode == 1 ? 63 : 64, 0x100);
  if (!parent)
    return 101;
  parent[0] = (Word) "guest_usb";
  error = usb_register_driver(parent, &__this_module, name);
  if (error)
    goto free_parent;
  if (mode == 2)
    kfree(parent);
  if (mode == 3)
    driver_attach(parent + 2);
  // Put the i386 parent pointer in the final word and require only
  // four-byte alignment for the embedded driver.
  Word *child = serial_child + (sizeof(Word) == 4 ? 3 : 2);
  child[0] = (Word) "child";
  child[1] = (Word)(mode == 4 ? serial_ops : serial_bus);
  child[2] = (Word)(mode == 5 ? controller : &__this_module);
  serial_child[sizeof(Word) == 4 ? 11 : 8] =
      (Word)(mode == 6 ? controller : parent);
  error = driver_register(child);
  if (error)
    goto release_parent;
  if (mode == 7)
    bus_unregister(serial_bus);
  if (mode == 8)
    usb_deregister(parent);
  if (driver_attach(parent + (mode == 9 ? 1 : 2)))
    return 102;
  if (mode == 10)
    driver_attach(parent + 2);
  driver_remove_file(child, mode == 11 ? serial_ops : child_file);
  if (mode == 12)
    driver_remove_file(child, child_file);
  if (mode == 13 || mode == 14) {
    usb_deregister(parent);
    if (mode == 14)
      kfree(parent);
    driver_unregister(child);
    goto free_parent;
  }
  driver_unregister(child);
release_parent:
  usb_deregister(parent);
free_parent:
  kfree(parent);
  bus_unregister(serial_bus);
  return error ? -error : 42;
}

Word guest_idr_cleanup(Word mode, Word shift) {
  unsigned flags = (1U << shift) | 4;
  struct {
    struct guest_array root;
    unsigned base, next;
  } idr = {{0, flags, 0}, 7, 11};
  if (mode == 1)
    idr.root.lock = 1;
  if (mode == 2)
    idr.root.head = sensor;
  if (mode == 3)
    idr.root.flags |= 8;
  idr_destroy(&idr);
  return !idr.root.lock && idr.root.flags == flags && !idr.root.head &&
                 idr.base == 7 && idr.next == 11
             ? 42
             : 0;
}

extern int register_acpi_bus_type(void *);
extern int unregister_acpi_bus_type(void *);
static Word guest_acpi_bus[6];
Word guest_acpi_glue(Word mode) {
  int error = register_acpi_bus_type(guest_acpi_bus);
  if (error)
    return -error;
  if (mode == 1)
    return 42;
  return unregister_acpi_bus_type(mode == 2 ? sensor : guest_acpi_bus) ? 0 : 42;
}

extern unsigned char get_random_u8(void);
extern unsigned short get_random_u16(void);
extern unsigned get_random_u32(void);
typedef void (*Initializer)(void *);
extern void *kmem_cache_create(const char *, unsigned, unsigned, unsigned,
                               Initializer);
extern void *__kmem_cache_create(const char *, unsigned, unsigned, unsigned,
                                 Initializer);
extern void *kmem_cache_alloc(void *, unsigned);
extern void *kmem_cache_alloc_noprof(void *, unsigned);
extern void kmem_cache_free(void *, void *);
extern void kmem_cache_destroy(void *);

static void init_slot(void *p) { *(unsigned *)p = 42; }

Word guest_slab(Word mode) {
  unsigned flags = mode == 16   ? 0x2000
                   : mode == 17 ? 0x120000
                   : mode == 18 ? 0x10
                                : mode == 4;
  void *a =
      kmem_cache_create(mode == 6 ? "wrong" : "packets",
                        mode == 7    ? 63
                        : mode == 10 ? 4097
                                     : 62,
                        mode == 8 ? 8 : 4, flags, mode == 5 ? init_slot : 0);
  if (!a) {
    kmem_cache_destroy(0);
    return 12;
  }
  void *b = __kmem_cache_create("events", 56, 4, mode >= 16 ? 0x10 : 0, 0);
  if (!b) {
    kmem_cache_destroy(a);
    return 12;
  }
  unsigned char *p = kmem_cache_alloc(a, 0);
  if (!p) {
    kmem_cache_destroy(b);
    kmem_cache_destroy(a);
    return 12;
  }
  if (p[61] != 0xa5 || (Word)p % (mode == 16 ? 64 : 4))
    return 1;
  p[61] = 9;
  if (mode == 3)
    kmem_cache_destroy(a);
  if (mode == 11)
    kfree(p);
  kmem_cache_free(mode == 1 ? b : a, p);
  if (mode == 2)
    kmem_cache_free(a, p);
  unsigned char *q = kmem_cache_alloc_noprof(b, 0x100);
  if (!q || q[55] || q[0])
    return 2;
  kmem_cache_free(b, q);
  kmem_cache_destroy(b);
  kmem_cache_destroy(a);
  if (mode == 13)
    kmem_cache_destroy(a);
  if (mode == 15)
    return (Word)kmem_cache_alloc_noprof(a, 0);
  return 42;
}

#if __SIZEOF_LONG__ == 8
struct CacheArgs {
  unsigned align, useroffset, usersize, freeptr_offset;
  unsigned char use_freeptr, padding[7];
  Initializer ctor;
  unsigned sheaf_capacity, tail;
};
_Static_assert(sizeof(struct CacheArgs) == 40, "kmem_cache_args");
extern void *__kmem_cache_create_args(const char *, unsigned, const void *,
                                      unsigned);
Word guest_slab_args(Word mode) {
  struct CacheArgs args = {0};
  args.align = mode == 3 ? 4 : 8;
  args.usersize = mode == 4;
  args.ctor = mode == 5 ? init_slot : 0;
  // Mode 1 exposes only the original 32 bytes, with a canary just beyond.
  args.sheaf_capacity = mode == 1 || mode == 6;
  const void *p = &args;
  if (mode == 2 || mode == 7)
    p = 0;
  if (mode == 8)
    p = (const char *)p + 1;
  if (mode == 12)
    p = (const void *)8;
  void *cache =
      __kmem_cache_create_args("items", 24, p, mode == 9 ? 0x2000 : 0x10);
  if (!cache)
    return 12;
  kmem_cache_destroy(cache);
  return 42;
}
#endif

extern unsigned acpi_get_table(const char *, unsigned, void **);
extern unsigned acpi_get_table_by_index(unsigned, void **);
extern unsigned acpi_get_table_header(const char *, unsigned, void *);
extern void acpi_put_table(void *);
extern int acpi_resources_are_enforced(void);

Word guest_acpi_tables(Word mode) {
  const char *id = "CRAT";
  void *out[3] = {sensor, sensor, sensor};
  if (mode == 2)
    return acpi_get_table(id, 1, (void **)1);
  if (mode == 3) {
    acpi_put_table(sensor);
    return 1;
  }
  if (acpi_get_table(0, 0, &out[1]) != 0x1001 || out[1] != sensor ||
      acpi_get_table(id, 1, 0) != 0x1001 ||
      acpi_get_table_header(id, 0, &out[1]) != 5 || out[1] != sensor ||
      acpi_get_table_header(0, 1, &out[1]) != 0x1001)
    return 2;
  if (acpi_get_table(id, 1, &out[1]) != 5 || out[1])
    return 3;
  out[1] = sensor;
  if (acpi_get_table_by_index(0, &out[1]) != 0x1001 || out[1] ||
      acpi_get_table_by_index(0, 0) != 0x1001 || out[0] != sensor ||
      out[2] != sensor)
    return 4;
  acpi_put_table(0);
  return 42 + acpi_resources_are_enforced();
}

typedef unsigned (*Visitor)(void *, unsigned, void *, void **);
extern unsigned acpi_walk_namespace(unsigned, void *, unsigned, Visitor,
                                    Visitor, void *, void **);
static unsigned acpi_visit(void *obj, unsigned depth, void *context,
                           void **result) {
  *result = obj;
  *(unsigned *)context = depth;
  return 42;
}

Word guest_acpi_walk(Word mode) {
  unsigned context = 42;
  void *result = sensor;
  unsigned status = acpi_walk_namespace(
      mode == 2 ? 7 : 6, mode == 3 ? sensor : (void *)-1L, mode == 4 ? 0 : ~0U,
      mode == 1 || mode == 5 ? 0 : acpi_visit,
      mode == 1   ? acpi_visit
      : mode == 6 ? (Visitor)sensor
                  : 0,
      &context, &result);
  return status || result != sensor ? 1 : context;
}

extern _Bool acpi_dev_present(const char *, const char *, long long);
extern void *acpi_dev_get_first_match_dev(const char *, const char *,
                                          long long);
extern void *acpi_dev_get_next_match_dev(void *, const char *, const char *,
                                         long long);

Word guest_acpi_match(Word mode) {
  if (acpi_dev_present(mode == 5 ? 0 : "NVD0001", "one", -1))
    return 1;
  if (acpi_dev_get_first_match_dev(mode == 4 ? 0 : "NVD0001", 0, 4))
    return 2;
  // A UID is only compared by a match callback. There are no candidates.
  if (acpi_dev_get_next_match_dev(mode == 2 ? sensor : 0,
                                  mode == 1 ? 0 : "0123456789ABCDEFtail",
                                  (const char *)1, -1))
    return 3;
  return 42;
}

extern int acpi_video_get_backlight_type(void);
extern int __acpi_video_get_backlight_type(_Bool, _Bool *);

Word guest_backlight(Word mode) {
  _Bool result[3] = {1, mode == 1, 1};
  if (acpi_video_get_backlight_type() != 2)
    return 1;
  _Bool *out = mode == 4 ? 0 : mode == 5 ? (_Bool *)1 : &result[1];
  if (__acpi_video_get_backlight_type(mode == 3, out) != 2 || !result[0] ||
      !result[2] || (out && result[1] != (mode == 0)))
    return 2;
  return 42;
}

extern void cxl_bus_drain(void);

Word guest_idle_queue(Word mode) {
  void *queue = mode == 2   ? sensor
                : mode == 1 ? (void *)0x4b001000UL
                            : (void *)0x4b000000UL;
  if (mode == 3 || mode == 4 || mode == 5 || mode == 7 || mode == 8) {
    task.data = ((Word)0x7fffffff << 21);
    task.next = task.prev = &task.next;
    task.function = worker;
    if (!queue_work_on(32, queue, &task))
      return 1;
    if ((mode == 4 || mode == 8) && !cancel_work_sync(&task))
      return 2;
  }
  if (mode == 7 || mode == 8)
    cxl_bus_drain();
  else if (mode != 3)
    drain_workqueue(mode == 6 ? 0 : queue);
  __flush_workqueue(queue);
  flush_workqueue(queue);
  return 42;
}

extern unsigned long long get_random_u64(void);
extern void get_random_bytes(void *, Word);
static unsigned char random_output[4] = {9, 9, 9, 9};
Word guest_random_stream(Word mode) {
  if (get_random_u8() != 1 || get_random_u16() != 0x8302)
    return 1;
  get_random_bytes(0, 0);
  get_random_bytes(mode == 1 ? (void *)1 : random_output, mode == 2 ? ~0UL : 3);
  if (random_output[0] != 4 || random_output[1] != 5 || random_output[2] != 6 ||
      random_output[3] != 9)
    return 2;
  if (get_random_u32() != 0x8a090807U ||
      get_random_u64() != 0x9211100f0e0d0c0bUL)
    return 3;
  return 42;
}
