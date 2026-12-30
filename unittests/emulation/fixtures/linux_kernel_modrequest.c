//===- linux_kernel_modrequest.c - Module request and format probes -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_request\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern int __request_module(_Bool, const char *, ...);
extern void *__symbol_get(const char *);

Word guest_optional_symbol(Word mode) {
  if (__symbol_get(mode == 1 ? "other" : "optional_read"))
    return 1;
  if (__request_module(1, "symbol:%s", "optional_read") != -2)
    return 2;
  if (__symbol_get(mode == 2 ? "other" : "optional_read"))
    return 3;
  return 42;
}
extern int printk(const char *, ...);
extern int snprintf(char *, Word, const char *, ...);
extern int scnprintf(char *, Word, const char *, ...);

struct notifier_block {
  int (*notifier_call)(struct notifier_block *, Word, void *);
  struct notifier_block *next;
  int priority;
};
extern int register_netdevice_notifier(struct notifier_block *);
extern int unregister_netdevice_notifier(struct notifier_block *);
static int network_event(struct notifier_block *nb, Word event, void *data) {
  return 0;
}
// A nonzero priority must stay distinct from the 32-bit next pointer.
struct notifier_block net_observer = {network_event, 0, 17};

extern int register_pm_notifier(struct notifier_block *);
extern int unregister_pm_notifier(struct notifier_block *);
extern int cpu_pm_register_notifier(struct notifier_block *);
extern int cpu_pm_unregister_notifier(struct notifier_block *);
extern int __amba_driver_register(void *, void *);
extern void amba_driver_unregister(void *);
static int power_event(struct notifier_block *nb, Word event, void *data) {
  return 1;
}
struct notifier_block suspend_nb = {power_event, 0, 5};
struct notifier_block cpu_nb = {power_event, 0, -3};
static Word monitor[4];

Word guest_power_notifiers(Word mode) {
  int error = register_pm_notifier(&suspend_nb);
  if (error)
    return -error;
  if (mode == 1)
    cpu_nb.notifier_call = network_event;
  if (mode == 2)
    cpu_nb.next = &suspend_nb;
  error = cpu_pm_register_notifier(&cpu_nb);
  if (!error) {
    error = __amba_driver_register(monitor, &__this_module);
    if (!error)
      amba_driver_unregister(monitor);
    if (mode == 3)
      cpu_nb.notifier_call = 0;
    if (cpu_pm_unregister_notifier(mode == 4 ? &suspend_nb : &cpu_nb))
      return 1;
  }
  if (unregister_pm_notifier(&suspend_nb))
    return 2;
  return error ? -error : 42;
}

extern void rcu_barrier(void);
extern void mmu_notifier_synchronize(void);
extern void vga_switcheroo_unregister_handler(void);

Word guest_quiet_teardown(Word step) {
  if (step == 0 || step == 1)
    rcu_barrier();
  if (step == 0 || step == 2)
    mmu_notifier_synchronize();
  if (step == 0 || step == 3)
    vga_switcheroo_unregister_handler();
  return 42;
}

Word guest_netdev_notifier(Word mode) {
  if (mode == 2)
    net_observer.next = &net_observer;
  if (mode == 3)
    net_observer.notifier_call = 0;
  int error = register_netdevice_notifier(&net_observer);
  if (error)
    return error == -16 ? 16 : 1;
  if (mode == 4)
    net_observer.next = &net_observer;
  return unregister_netdevice_notifier(&net_observer) ? 2 : 42;
}

extern int register_inetaddr_notifier(struct notifier_block *);
extern int unregister_inetaddr_notifier(struct notifier_block *);
extern int register_inet6addr_notifier(struct notifier_block *);
extern int unregister_inet6addr_notifier(struct notifier_block *);
struct notifier_block ipv4_observer = {network_event, 0, -2};
struct notifier_block ipv6_observer = {network_event, 0, 3};

Word guest_address_notifiers(Word mode) {
  int devices = mode != 7;
  if (devices && register_netdevice_notifier(&net_observer))
    return 1;
  if (mode == 3)
    ipv4_observer.next = &ipv6_observer;
  int error = register_inetaddr_notifier(&ipv4_observer);
  if (error)
    goto release_devices;
  if (mode == 4)
    ipv6_observer.notifier_call = 0;
  if (mode == 6)
    return register_inetaddr_notifier(&ipv6_observer);
  if (mode == 8)
    return register_inet6addr_notifier(&ipv4_observer);
  error = register_inet6addr_notifier(&ipv6_observer);
  if (!error) {
    if (mode == 5)
      ipv6_observer.next = &ipv4_observer;
    if (unregister_inet6addr_notifier(&ipv6_observer))
      return 2;
  }
  if (unregister_inetaddr_notifier(&ipv4_observer))
    return 3;
release_devices:
  if (devices && unregister_netdevice_notifier(&net_observer))
    return 4;
  return error ? (Word)-error : 42;
}

static volatile unsigned selector = 7;

Word guest_requests(void) {
  int a = __request_module(0, "nhc_%s", "udp");
  if (a != -2)
    return 1;
  int b = __request_module(1, "%s-%u-%*.*s-%02x-%llu-%u", "demo", selector, 3,
                           3, "netdev", 15, 0x100000001ULL, 13);
  if (b != 256)
    return 2;
  return __request_module(0, "nhc_udp") ? 3 : 42;
}

struct va_format {
  const char *fmt;
  __builtin_va_list *va;
};

__attribute__((noinline)) static Word log_words(Word mode, const char *format,
                                                ...) {
  __builtin_va_list args;
  __builtin_va_start(args, format);
  struct va_format v = {format, &args};
  if (mode == 3)
    v.va = 0;
  if (mode == 4)
    v.fmt = 0;
  if (mode == 6) {
#if defined(__i386__)
    args = (void *)1;
#elif defined(__x86_64__)
    args[0].gp_offset = 3;
#else
    args.__gr_offs = -1;
#endif
  }
  Word n;
  if (mode == 7)
    n = printk("%pV/%pV/%pV/%pV", &v, &v, &v, &v);
  else
    n = printk("\0015[%pV] %d [%pV]\n", mode == 2 ? 0 : &v, -9, &v);
  // va_format operates on a copy of the caller's cursor.
  if (mode == 0 && __builtin_va_arg(args, int) != 7)
    n = 0;
  __builtin_va_end(args);
  return n ? 42 : 0;
}

__attribute__((noinline)) static Word recursive_log(struct va_format *v,
                                                    const char *fmt, ...) {
  __builtin_va_list args;
  __builtin_va_start(args, fmt);
  v->fmt = fmt;
  v->va = &args;
  Word n = printk("%pV", v);
  __builtin_va_end(args);
  return n;
}

Word guest_pointer_ids(Word mode) {
  if (mode == 1)
    return printk("%pT", &selector);
  return printk("\0016device=%p empty=%p error=%p\n", &selector, (void *)0,
                (void *)-19L);
}

Word guest_va_format(Word mode) {
  struct va_format v;
  if (mode == 1)
    return log_words(mode, "ready");
  if (mode == 5)
    return recursive_log(&v, "%pV", &v);
  if (mode == 7)
    return log_words(mode, "%u%u%u%u%u%u%u%u%u%u%u%u%u%u%u%u%u", 0u, 1u, 2u, 3u,
                     4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u);
  return log_words(mode, "%d %s %*.*x %lld %lu %s %u %%", 7, "slot", 6, 4,
                   0xabu, -4294967297LL, (Word)85001, "stack", 123u);
}

Word guest_variadic(void) {
  char buf[9];
  int n = snprintf(buf, sizeof(buf), "%lu/%lld/%u", (Word)selector,
                   -4294967297LL, 99u);
  if (n != 16 || buf[0] != '7' || buf[2] != '-' || buf[7] != '9' || buf[8])
    return 1;
  if (scnprintf(buf, 4, "%s", "abcdef") != 3 || buf[2] != 'c' || buf[3])
    return 2;
  return printk("\0015%s %lu %ld %zu %td %lld %llx %pe %pe %u\n", buf,
                (Word)selector, -5L, (Word)123, -41L, -4294967297LL,
                0x1020304050607080ULL, (void *)-16L, (void *)-4000L, 19u);
}

extern void bt_info(const char *, ...);
extern void bt_warn(const char *, ...);
extern void bt_err(const char *, ...);
Word guest_bluetooth_log(void) {
  bt_info("ready %u\n", selector);
  bt_warn("%s %llu", "timeout", 4294967297ULL);
  bt_err("%s failed %d\n", "registration", -19);
  return 42;
}

Word guest_unsupported_format(void) {
  return __request_module(0, "%ls", (void *)1);
}
