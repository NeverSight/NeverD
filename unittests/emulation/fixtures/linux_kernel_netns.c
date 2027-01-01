//===- linux_kernel_netns.c - Exit-only namespace and module ownership
//-----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") static const
    char info[] = "vermagic=6.1.0-neverd\0name=net_support\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern volatile Word init_net[];
extern int register_pernet_device(void *);
extern void unregister_pernet_device(void *);
extern void rtnl_lock(void);
extern void rtnl_unlock(void);
extern int class_register(const void *);
extern void class_unregister(const void *);
extern int register_netdevice_notifier(void *);
extern int unregister_netdevice_notifier(void *);
extern int genl_register_family(void *);
extern int genl_unregister_family(void *);

static unsigned mode;
static void depart(volatile Word *);
static struct {
  Word next, prev, init, pre_exit;
  void (*exit)(volatile Word *);
  Word batch, batch_rtnl, id, size;
} namespaces = {.exit = depart};

static void depart(volatile Word *net) {
  if (net != init_net || namespaces.next != 0xdead000000000100UL ||
      namespaces.prev != 0xdead000000000122UL || net[12] != 0x1234)
    return;
  if (mode == 2)
    rtnl_unlock();
  if (mode != 1) {
    rtnl_lock();
    if (mode == 3)
      rtnl_lock();
    if (mode != 4)
      rtnl_unlock();
  }
  ++net[0];
}

// Exercise the exit-only form without a dependency. The word at offset
// 96 is unrelated input and must remain untouched throughout the call.
int guest_exit_only(unsigned choice) {
  mode = choice;
  init_net[12] = 0x1234;
  if (choice == 5)
    namespaces.pre_exit = 8;
  if (choice == 6)
    namespaces.size = 8;
  if (register_pernet_device(&namespaces) || init_net[0] || !namespaces.next ||
      namespaces.prev != namespaces.next)
    return 1;
  if (choice == 7)
    ++*(Word *)namespaces.next;
  unregister_pernet_device(&namespaces);
  if (choice == 8)
    unregister_pernet_device(&namespaces);
  return init_net[0] == 1 && init_net[12] == 0x1234 ? 42 : 2;
}

static unsigned long device_class;
static int observe(void *block, unsigned long event, void *data) {
  return block && event && data;
}
static struct {
  int (*notify)(void *, unsigned long, void *);
  void *next;
  int priority;
} listener = {observe, 0, 0};
static struct {
  unsigned id, hdrsize;
  char name[16];
  unsigned version;
  unsigned char reserved[68];
  void *owner;
} family = {.name = "net_sample", .version = 1, .owner = &__this_module};
_Static_assert(sizeof(family) == 104, "LP64 family layout");

int init_module(void) {
  init_net[12] = 0x1234;
  int rc = register_pernet_device(&namespaces);
  if (rc)
    return rc;
  rc = class_register(&device_class);
  if (rc)
    goto leave;
  rc = register_netdevice_notifier(&listener);
  if (rc)
    goto drop_class;
  rc = genl_register_family(&family);
  if (!rc)
    return 0;
  unregister_netdevice_notifier(&listener);
drop_class:
  class_unregister(&device_class);
leave:
  unregister_pernet_device(&namespaces);
  return rc;
}

void cleanup_module(void) {
  genl_unregister_family(&family);
  unregister_netdevice_notifier(&listener);
  class_unregister(&device_class);
  unregister_pernet_device(&namespaces);
}

unsigned net_ready(void) { return family.id; }
section("__ksymtab_strings") const char ready_name[] = "net_ready";
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
        ".long net_ready - ., ready_name - ., 0\n"
        ".popsection\n");
