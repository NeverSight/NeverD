//===- linux_kernel_lifecycle.c - Module dependency startup and exit ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
extern volatile unsigned life_events[];
static unsigned ready;

#if ROLE == 1
#define NAME "life_base"
#define DEPENDS ""
#define EXPORT life_base_ready
#define PREREQUISITE() 1
#elif ROLE == 2
#define NAME "life_bridge"
#define DEPENDS "life-base"
#define EXPORT life_bridge_ready
extern unsigned life_base_ready(void);
#define PREREQUISITE() life_base_ready()
#else
#define NAME "life_main"
#define DEPENDS "life-bridge"
extern unsigned life_bridge_ready(void);
#define PREREQUISITE() life_bridge_ready()
#endif
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=" NAME "\0depends=" DEPENDS;

#ifdef EXPORT
#define STR1(v) #v
#define STR(v) STR1(v)
unsigned EXPORT(void) { return ready && PREREQUISITE(); }
section("__ksymtab_strings") const char export_name[] = STR(EXPORT);
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#if defined(__i386__)
        ".long " STR(EXPORT) ", export_name, 0\n"
#else
        ".long " STR(EXPORT) " - ., export_name - ., 0\n"
#endif
                             ".popsection\n");
#endif

// The linked images deliberately contain same-named objects. Managed
// registrations must match the object and owner in the selected image.
extern int (*__this_module)(void);
static unsigned long life_bus __attribute__((used));
static unsigned long life_platform __attribute__((used));
static unsigned long life_misc __attribute__((used));
static unsigned long life_led __attribute__((used));
struct child {
  unsigned long tag;
  const char *name;
  void *bus, *owner;
};
static struct child life_child
    __attribute__((used)) = {42, "life", &life_bus, &__this_module};

#if ROLE == 1
extern int __platform_driver_register(void *, void *);
extern void platform_driver_unregister(void *);
extern int misc_register(void *);
extern void misc_deregister(void *);
extern int led_trigger_register(void *);
extern void led_trigger_unregister(void *);
#elif ROLE == 2
extern int bus_register(void *);
extern void bus_unregister(void *);
extern int driver_register(void *);
extern void driver_unregister(void *);
extern _Bool einj_cxl_is_initialized(void);
extern void debugfs_create_bool(const char *, unsigned short, void *, _Bool *);
static _Bool option;
struct item {
  unsigned long data;
  void *next, *prev;
  void (*function)(struct item *);
};
static void idle(struct item *ignored) { (void)ignored; }
static struct item life_work = {0x7fffffffUL << 5, &life_work.next,
                                &life_work.next, idle};
extern int cxl_cper_register_prot_err_work(struct item *);
extern int cxl_cper_unregister_prot_err_work(struct item *);
extern _Bool cancel_work_sync(struct item *);

static int attach(unsigned mode) {
  if (einj_cxl_is_initialized())
    return -22;
  debugfs_create_bool("option", 0600, 0, &option);
  int rc = bus_register(&life_bus);
  if (rc)
    return rc;
  if (mode == 7)
    life_child.owner = &life_bus;
  rc = driver_register(&life_child.name);
  if (rc)
    goto release_bus;
  rc = cxl_cper_register_prot_err_work(&life_work);
  if (rc)
    goto release_child;
  if (cxl_cper_register_prot_err_work(&life_work) != -22)
    return -22;
  return 0;
release_child:
  driver_unregister(&life_child.name);
release_bus:
  bus_unregister(&life_bus);
  return rc;
}
#endif

// The low byte of the shared page selects an injected init failure.
// The following unsigned word records entries 1,2,3 and exits 6,5,4.
int init_module(void) {
  life_events[1] = life_events[1] * 10 + ROLE;
  if (!PREREQUISITE())
    return -22;
  if (life_events[0] == ROLE)
    return -19;
#if ROLE == 1
  if (life_events[0] >= 5) {
    int rc = __platform_driver_register(
        &life_platform, life_events[0] == 6 ? 0 : &__this_module);
    if (rc)
      return rc;
    if (life_events[0] == 9) {
      rc = misc_register(&life_misc);
      if (!rc) {
        rc = led_trigger_register(&life_led);
        if (rc)
          misc_deregister(&life_misc);
      }
      if (rc) {
        platform_driver_unregister(&life_platform);
        return rc;
      }
    }
  }
#elif ROLE == 2
  if (life_events[0] >= 5) {
    int rc = attach(life_events[0]);
    if (rc)
      return rc;
  }
#endif
  ready = 1;
  return ROLE == 2 && life_events[0] == 4 ? 7 : 0;
}

void cleanup_module(void) {
#if ROLE == 1
  if (life_events[0] == 9) {
    led_trigger_unregister(&life_led);
    misc_deregister(&life_misc);
  }
  if (life_events[0] >= 5)
    platform_driver_unregister(&life_platform);
#elif ROLE == 2
  if (life_events[0] >= 5) {
    if (life_events[0] == 8)
      bus_unregister(&life_bus);
    if (cxl_cper_unregister_prot_err_work(&life_work) ||
        cxl_cper_unregister_prot_err_work(&life_work) != -22 ||
        cancel_work_sync(&life_work))
      ready = 0;
    driver_unregister(&life_child.name);
    bus_unregister(&life_bus);
  }
#endif
  life_events[1] =
      life_events[1] * 10 + (ready && PREREQUISITE() ? ROLE + 3 : 9);
  ready = 0;
}
section(".gnu.linkonce.this_module") int (*__this_module)(void) = init_module;
