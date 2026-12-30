//===- linux_kernel_netdevice.c - Idle guest network interface ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_netdevice\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct ops {
  Word init, other[3];
  int (*xmit)(void *, void *);
  Word unused[4];
  int (*set)(void *, void *);
  int (*validate)(void *);
  Word end;
};
struct netdev {
  char name[16];
  unsigned flags, mtu;
  Word priv_flags;
  const struct ops *ops;
  int ifindex;
  unsigned short hard, type;
  unsigned min_mtu, max_mtu;
  unsigned char min_header, assignment, length, state, auto_free;
  Word header;
  const unsigned char *address;
  unsigned char broadcast[32];
  unsigned tx, real_tx, rx, real_rx, queue_length;
  Word destructor;
  void *net;
  unsigned char shadow[32], padding[328];
};
_Static_assert(sizeof(struct netdev) == 512, "net_device fixture");
_Static_assert(sizeof(struct ops) == 96, "net_device_ops fixture");

extern Word init_net;
extern int eth_mac_addr(void *, void *);
extern int eth_validate_addr(void *);
extern struct netdev *alloc_netdev_mqs(int, const char *, unsigned char,
                                       void (*)(struct netdev *), unsigned,
                                       unsigned);
extern void ether_setup(struct netdev *);
extern void dev_addr_mod(struct netdev *, unsigned, const void *, Word);
extern void rtnl_lock(void);
extern void rtnl_unlock(void);
extern int dev_alloc_name(struct netdev *, const char *);
extern int register_netdevice(struct netdev *);
extern int register_netdev(struct netdev *);
extern void unregister_netdev(struct netdev *);
extern void free_netdev(struct netdev *);
extern void kfree(const void *);

unsigned mode, prepared;
int transmit(void *skb, void *netdev) { return 0; }
struct ops methods = {
    .xmit = transmit, .set = eth_mac_addr, .validate = eth_validate_addr};

void configure(struct netdev *d) {
  unsigned char addr[6] = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc};
  if (!d->address || d->net != &init_net || d->name[0] || d->tx || d->rx ||
      d->priv_flags != 0x20020 || d->address[0] || d->shadow[0])
    return;
  d->ops = &methods;
  d->auto_free = mode != 5;
  if (mode == 22)
    dev_addr_mod(d, 0, addr, 6);
  ether_setup(d);
  if (mode == 6)
    ether_setup(d);
  if (d->header != 0x4d00e000 || d->type != 1 || d->hard != 14 ||
      d->min_header != 14 || d->length != 6 || d->mtu != 1500 ||
      d->min_mtu != 68 || d->max_mtu != 1500 || d->queue_length != 1000 ||
      d->flags != 0x1002 || d->priv_flags != 0x20820)
    return;
  if (mode == 8)
    addr[0] |= 1;
  d->type = 803;
  d->priv_flags |= 1UL << 19;
  dev_addr_mod(d, 0, addr, mode == 7 ? 5 : 6);
  for (unsigned i = 0; i < 6; ++i)
    if (d->address[i] != addr[i] || d->shadow[i] != addr[i] ||
        d->broadcast[i] != 255)
      return;
  if (mode == 9)
    d->shadow[2]++;
  if (mode == 20)
    kfree(d->address);
  ++prepared;
}

int guest_interface(unsigned choice) {
  mode = choice;
  if (choice == 4)
    methods.init = (Word)&configure;
  struct netdev *d =
      alloc_netdev_mqs(0, "nd%d", 0, configure, choice == 3 ? 2 : 1, 1);
  if (!d || !prepared || d->name[2] != '%' || d->name[3] != 'd' || d->ifindex ||
      d->state || d->tx != 1 || d->real_tx != 1 || d->rx != 1 ||
      d->real_rx != 1 || d->assignment)
    return 1;
  if (choice == 17)
    kfree(d);
  if (choice == 21) {
    free_netdev(d);
    return 42;
  }
  int rc;
  if (choice == 1)
    rc = register_netdev(d);
  else {
    if (choice != 10)
      rtnl_lock();
    if (choice == 19)
      rtnl_lock();
    if (dev_alloc_name(d, choice == 18 ? "wrong%d" : d->name) != 3)
      return 2;
    if (choice == 11)
      rtnl_unlock();
    if (choice == 15)
      ++d->name[0];
    rc = choice == 12 ? register_netdev(d) : register_netdevice(d);
    rtnl_unlock();
  }
  if (d->name[0] != 'n' || d->name[1] != 'd' || d->name[2] != '3' || d->name[3])
    return 3;
  if (choice == 2) {
    int ok = rc == -19 && !d->ifindex && !d->state;
    free_netdev(d);
    return ok ? 42 : 4;
  }
  if (rc || d->state != 1 || d->ifindex != 7)
    return 5;
  if (choice == 13)
    free_netdev(d);
  if (choice == 16)
    ((unsigned char *)d->address)[0] = 0;
  unregister_netdev(d);
  if (choice == 14)
    unregister_netdev(d);
  return 42;
}
