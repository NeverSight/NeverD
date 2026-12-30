//===- linux_kernel_pernet.c - Single guest network namespace -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") const
    char info[] = "vermagic=6.1.0-neverd\0name=guest_pernet\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct net {
  Word prefix[12];
  Word **gen;
};
extern struct net init_net;
extern int register_pernet_device(void *);
extern void unregister_pernet_device(void *);
extern int register_pernet_subsys(void *);
extern void unregister_pernet_subsys(void *);
extern void kfree(void *);
extern int ida_alloc_range(void *, unsigned, unsigned, unsigned);
extern void ida_free(void *, unsigned);

struct pernet {
  Word next, prev;
  int (*init)(struct net *);
  Word pre_exit;
  void (*exit)(struct net *);
  Word batch;
};
struct current {
  struct pernet ops;
  Word batch_rtnl;
  unsigned *id;
  Word size;
};
struct legacy {
  struct pernet ops;
  unsigned *id;
  Word size;
};

unsigned net_id, mode, entered, left;
struct {
  unsigned lock, flags;
  Word head;
} groups = {0, (1u << 27) | 5, 0};

int start_net(struct net *net);
void stop_net(struct net *net);
struct current devices = {{0, 0, start_net, 0, stop_net, 0}, 0, &net_id, 32};
struct legacy subsystems = {{0, 0, start_net, 0, stop_net, 0}, &net_id, 32};

int start_net(struct net *net) {
  struct pernet *ops = mode == 10 ? &subsystems.ops : &devices.ops;
  if (net != &init_net || !net->gen || net_id != (mode == 10 ? 17 : 3) ||
      *(unsigned *)net->gen != (mode == 10 ? 18 : 13) || !ops->next ||
      ops->next != ops->prev || *(Word *)ops->next != (Word)ops ||
      *((Word *)ops->next + 1) != (Word)ops)
    return -22;
  Word *data = net->gen[net_id];
  if (!data || data[0] || data[1] || data[2] || data[3])
    return -1;
  ++entered;
  if (mode == 1)
    return -12;
  if (mode == 4)
    net->gen[net_id] = 0;
  if (mode == 5)
    kfree(data);
  if (mode == 8)
    return 1;
  data[0] = 42;
  data[3] = ida_alloc_range(&groups, 0, ~0u, 0);
  return data[3] ? -2 : 0;
}

void stop_net(struct net *net) {
  struct pernet *ops = mode == 10 ? &subsystems.ops : &devices.ops;
  if (net != &init_net || ops->next != 0xdead000000000100UL ||
      ops->prev != 0xdead000000000122UL || !net->gen)
    return;
  Word *data = net->gen[net_id];
  if (!data || data[0] != 42 || data[3] || groups.head != 3)
    return;
  ida_free(&groups, (unsigned)data[3]);
  if (mode == 11)
    ++net_id;
  ++left;
}

int guest_pernet(unsigned choice) {
  mode = choice;
  if (choice == 2)
    devices.batch_rtnl = 1;
  if (choice == 3)
    devices.ops.init = 0;
  if (choice == 9)
    net_id = 4;
  if (choice == 12)
    init_net.gen = (Word **)&net_id;
  if (choice == 13)
    devices.size = 8192;
  int result = choice == 10 ? register_pernet_subsys(&subsystems)
                            : register_pernet_device(&devices);
  if (choice == 1)
    return result == -12 && entered == 1 && !left && !init_net.gen &&
                   devices.ops.next == 0xdead000000000100UL
               ? 42
               : 1;
  if (result || !init_net.gen || !entered || left)
    return 2;
  if (choice == 10 || choice == 7)
    unregister_pernet_subsys(&subsystems);
  else
    unregister_pernet_device(&devices);
  if (choice == 6)
    unregister_pernet_device(&devices);
  return init_net.gen || entered != 1 || left != 1 || groups.head ? 3 : 42;
}

static int start_shared(struct net *net) {
  ++entered;
  if (net != &init_net || net->gen || net_id || net->prefix[0])
    return -22;
  net->prefix[0] = 42;
  return mode ? -12 : 0;
}

static void stop_shared(struct net *net) {
  if (net == &init_net && !net->gen && !net_id && net->prefix[0] == 42)
    ++left;
}

static struct legacy shared = {{0, 0, start_shared, 0, stop_shared, 0}, 0, 0};

int guest_shared_net(unsigned choice) {
  mode = choice;
  int rc = register_pernet_device(&shared);
  if (!rc)
    unregister_pernet_device(&shared);
  if (rc != (choice ? -12 : 0) || entered != 1 || left != !choice ||
      shared.ops.next != 0xdead000000000100UL ||
      shared.ops.prev != 0xdead000000000122UL)
    return 1;
  return init_net.prefix[0];
}
