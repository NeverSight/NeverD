//===- linux_kernel_device.c - Managed buffers and device logs -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_device\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Device;
extern void *devm_kmalloc(struct Device *, Word, unsigned);
extern void *devm_kmemdup(struct Device *, const void *, Word, unsigned);
extern char *devm_kstrdup(struct Device *, const char *, unsigned);
extern char *devm_kasprintf(struct Device *, unsigned, const char *, ...);
extern void devm_kfree(struct Device *, void *);
extern char *kasprintf(unsigned, const char *, ...);
extern void kfree(void *);
extern int sprintf(char *, const char *, ...);
extern int strcmp(const char *, const char *);
extern int memcmp(const void *, const void *, Word);
extern void _dev_err(struct Device *, const char *, ...);
extern void _dev_info(struct Device *, const char *, ...);
extern void _dev_printk(const char *, struct Device *, const char *, ...);
extern void _dev_emerg(struct Device *, const char *, ...);

extern void __dynamic_pr_debug(void *, const char *, ...);
extern void __dynamic_dev_dbg(void *, struct Device *, const char *, ...);

int guest_debug(void *Site, struct Device *Dev) {
  __dynamic_pr_debug(Site, "\0012trace %s %d\n", "in", -3);
  __dynamic_dev_dbg(Site, Dev, "dev %d:%d:%d:%d:%d:%d:%d %x\n", 1, 2, 3, 4, 5,
                    6, 7, 42);
  __dynamic_dev_dbg(Site, 0, "no device");
  return 42;
}

int guest_device(struct Device *Dev) {
  unsigned char source[] = {0xff, 0x00, 0x01};
  if ((Word)devm_kmalloc(Dev, 0, 0) != 16 || devm_kstrdup(Dev, 0, 0))
    return 1;
  devm_kfree(Dev, (void *)16);
  devm_kfree(Dev, 0);
  if (devm_kmalloc(Dev, 4097, 0))
    return 2;
  unsigned char *buffer = devm_kmalloc(Dev, 31, 0x100);
  unsigned char *copy = devm_kmemdup(Dev, source, sizeof(source), 0);
  char *label = devm_kstrdup(Dev, "sensor", 0);
  if (!buffer || buffer[0] || buffer[30] || !copy || !label)
    return 3;
  if (memcmp(copy, source, sizeof(source)) || strcmp(label, "sensor"))
    return 4;
  source[0] = 0;
  char *name = devm_kasprintf(Dev, 0, "%s-%u", label, copy[0]);
  char *value = kasprintf(0, "%s=%d", name, -3);
  if (!name || !value || strcmp(value, "sensor-255=-3"))
    return 5;
  if (sprintf((char *)buffer, "%s/%02x", name, 9) != 13 ||
      strcmp((char *)buffer, "sensor-255/09"))
    return 6;
  _dev_info(Dev, "%s\n", value);
  _dev_err(Dev, "%s %d %u %u %u %u %u %u\n", buffer, -5, 1, 2, 3, 4, 5, 6);
  _dev_printk("\0014", Dev, "\0016%s", label);
  _dev_emerg(0, "missing\n");
  kfree(value);
  devm_kfree(Dev, buffer);
  devm_kfree(Dev, copy);
  devm_kfree(Dev, label);
  devm_kfree(Dev, name);
  return 0;
}

int guest_device_copy(struct Device *Dev, unsigned flags) {
  const unsigned value = 0x12345678;
  unsigned *copy = devm_kmemdup(Dev, &value, sizeof(value), flags);
  if (!copy || *copy != value)
    return 1;
  devm_kfree(Dev, copy);
  return 0;
}

int guest_bad_device(struct Device *Dev, Word Mode) {
  char *p = Mode == 2 ? kasprintf(0, "plain") : devm_kmalloc(Dev, 8, 0);
  if (!p)
    return 1;
  if (Mode == 0)
    kfree(p);
  else if (Mode == 1)
    devm_kfree((struct Device *)0x4560, p);
  else if (Mode == 2)
    devm_kfree(Dev, p);
  else if (Mode == 3)
    _dev_printk("bad", Dev, "unreachable");
  else if (Mode == 4)
    _dev_err(Dev, "%p", p);
  return 0;
}

extern int dev_printk_emit(int, const struct Device *, const char *, ...);

Word guest_emit(struct Device *dev, unsigned mode) {
  if (mode == 1)
    return dev_printk_emit(-1, dev, "default");
  if (mode == 2)
    return dev_printk_emit(8, dev, "invalid");
  if (mode == 3)
    return dev_printk_emit(6, 0, "no device");
  if (mode == 4)
    return dev_printk_emit(1, (void *)-1L, "error");
  if (mode == 5)
    return dev_printk_emit(7, dev, "%0513u", 0U);
  if (mode == 6)
    return dev_printk_emit(3, dev, "incomplete %q");
  if (dev_printk_emit(0, dev, "\0014\001c%s %u %d %llx %ld %u\n", "bus", 12U,
                      -7, 0x12345678deadbeefULL, -3L, 98U) != 32 ||
      dev_printk_emit(7, dev, "\n") != 0 ||
      dev_printk_emit(5, dev, "ready") != 5)
    return 1;
  return 42;
}

extern int dev_err_probe(const struct Device *, int, const char *, ...);
extern int dev_warn_probe(const struct Device *, int, const char *, ...);

Word guest_probe(struct Device *dev, unsigned mode) {
  if (mode == 1)
    return dev_err_probe(dev, 0, "not an error");
  if (mode == 2)
    return dev_err_probe(dev, -4096, "out of range");
  if (mode == 3)
    return dev_err_probe(0, -517, "missing device");
  if (mode == 4)
    return dev_err_probe(dev, -12, (const char *)1) == -12 ? 42 : 1;
  if (mode == 5)
    return dev_err_probe(dev, -517, "bad%q");
  if (mode == 6)
    return dev_err_probe(dev, -517, "%0512d", 1);
  if (mode == 7)
    return dev_err_probe(dev, -1, "denied") == -1 ? 42 : 1;
  if (dev_err_probe(dev, -22, "sensor %u/%s/%d %llx %d %ld\n", 7U, "v1", -9,
                    0x12345678deadbeefULL, 4, -2L) != -22)
    return 1;
  if (dev_warn_probe(dev, -4095, "code %u", 8U) != -4095)
    return 2;
  if (dev_err_probe(dev, -12, "allocation\n") != -12)
    return 3;
  if (dev_err_probe(dev, -517, "clock %s\n", "slow") != -517 ||
      dev_warn_probe(dev, -517, "bus %d", 9) != -517)
    return 4;
  return 42;
}

struct NetDevice;
#define DECLARE_LOG(level)                                                     \
  extern void netdev_##level(struct NetDevice *, const char *, ...)
DECLARE_LOG(emerg);
DECLARE_LOG(alert);
DECLARE_LOG(crit);
DECLARE_LOG(err);
DECLARE_LOG(warn);
DECLARE_LOG(notice);
DECLARE_LOG(info);
extern void netdev_printk(const char *, struct NetDevice *, const char *, ...);
extern void __dynamic_netdev_dbg(void *, struct NetDevice *, const char *, ...);

Word guest_net_log(struct NetDevice *Dev, Word Mode) {
  if (Mode == 1)
    netdev_printk("bad", Dev, "invalid");
  else if (Mode == 2)
    netdev_warn((struct NetDevice *)-22, "invalid");
  else if (Mode == 3)
    __dynamic_netdev_dbg(0, Dev, "invalid");
  else {
    netdev_emerg(Dev, "power");
    netdev_alert(Dev, "alert\n");
    netdev_crit(Dev, "link %d", -1);
    netdev_err(Dev, "termination: %pe\n", (void *)-22);
    netdev_warn(Dev, "channel %d %llx", 2, 0x12345678deadbeefULL);
    netdev_notice(Dev, "state:%s", "up");
    netdev_info(Dev, "ids %d %d %d %d %d %d %d %d\n", 1, 2, 3, 4, 5, 6, 7, -8);
    netdev_printk("\0015", 0, "\0013no interface");
    __dynamic_netdev_dbg((void *)0x4350, Dev, "queue %u\n", 16U);
  }
  return 42;
}
