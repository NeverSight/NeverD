//===- linux_kernel_procnet.c - Per-network proc directory callbacks -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.18.0-neverd\0name=guest_procnet\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

extern int register_pernet_subsys(void *);
extern void unregister_pernet_subsys(void *);
extern void *_proc_mkdir(const char *, unsigned short, void *, void *, _Bool);
extern void remove_proc_entry(const char *, void *);
typedef int (*show_fn)(void *, void *);
extern void *proc_create_net_single(const char *, unsigned short, void *,
                                    show_fn, void *);

struct timer {
  void *next, *prev;
  Word expires;
  void (*function)(struct timer *);
  unsigned flags;
};
extern void init_timer_key(struct timer *, void (*)(struct timer *), unsigned,
                           const char *, void *);
extern int mod_timer(struct timer *, Word);
extern int timer_delete_sync(struct timer *);
extern Word round_jiffies(Word);

struct net {
  Word prefix[31];
  void *parent;
  Word before[509];
  struct timer timer;
  Word tail[2];
  void *stats, *reset;
  Word reserved[9];
  void *directory;
};

static Word mode, entered, left;
static struct net *seen;

static volatile Word called;
static void update(struct timer *timer) { ++called; }
static int show_stats(void *seq, void *data) { return ++called; }
static int show_reset(void *seq, void *data) { return --called; }

static void remove_stats(struct net *net) {
  if (mode == 16)
    remove_proc_entry("demo", net->parent);
  if (net->reset)
    remove_proc_entry("reset", net->directory);
  if (net->stats)
    remove_proc_entry("stats", net->directory);
  remove_proc_entry("demo", net->parent);
  if (mode != 17 && (!timer_delete_sync(&net->timer) || net->timer.prev))
    ++called;
  if (mode == 21)
    net->timer.flags ^= 1;
}

static int start(struct net *net) {
  seen = net;
  ++entered;
  if (net->prefix[0] || net->directory || net->parent != (void *)0x48001000)
    return -22;
  if (mode == 2)
    return -12;
  net->directory =
      _proc_mkdir(mode == 7 ? "wrong" : "demo", mode == 6 ? 0755 : 0,
                  mode == 8 ? 0 : net->parent, mode == 4 ? 0 : net, mode != 5);
  if (mode == 3 || mode == 11) {
    if (mode == 3)
      remove_proc_entry("demo", net->parent);
    return -12;
  }
  if (mode == 9)
    net->parent = 0;
  if (mode >= 13) {
    init_timer_key(&net->timer, update, 0, "stats", 0);
    if (mod_timer(&net->timer, round_jiffies(1253)) ||
        net->timer.expires != 1250 || !net->timer.prev)
      ++called;
    net->stats = proc_create_net_single(
        "stats", mode == 19 ? 0600 : 0644, net->directory,
        mode == 18 ? show_reset : show_stats, 0);
    net->reset =
        proc_create_net_single("reset", 0444, net->directory, show_reset,
                               (void *)(mode == 20 ? 1UL : 3UL));
    if (net->stats != (mode == 14 ? 0 : (void *)0x48003000) ||
        net->reset != (void *)0x48004000)
      ++called;
    if (mode == 15) {
      remove_stats(net);
      return -12;
    }
  }
  return 0;
}

static void stop(struct net *net) {
  if (net == seen && net->directory == (mode == 1 ? 0 : (void *)0x48002000))
    ++left;
  if (mode >= 13)
    return remove_stats(net);
  if (net->directory && mode != 10)
    remove_proc_entry("demo", net->parent);
  if (mode == 12)
    remove_proc_entry("demo", net->parent);
}

static struct {
  Word next, prev;
  int (*init)(struct net *);
  Word pre_exit;
  void (*exit)(struct net *);
  Word batch, rtnl, id, size;
} spaces = {.init = start, .exit = stop};

Word guest_procnet(Word choice) {
  mode = choice;
  int rc = register_pernet_subsys(&spaces);
  if (!rc)
    unregister_pernet_subsys(&spaces);
  if (called || entered != 1 || spaces.next != 0xdead000000000100UL ||
      spaces.prev != 0xdead000000000122UL)
    return 1;
  if (choice == 2 || choice == 3 || choice == 15)
    return rc == -12 && !left ? 42 : 2;
  return !rc && left == 1 ? 42 : 3;
}
