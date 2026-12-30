//===- linux_kernel_netns_user.c - Follow a managed network module --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#define section(name) __attribute__((used, section(name)))
typedef unsigned long Word;
section(".modinfo") static const
    char info[] = "vermagic=6.1.0-neverd\0name=net_user\0depends=net-support";
section(".gnu.linkonce.this_module") Word __this_module;

extern unsigned net_ready(void);
extern volatile Word init_net[];

// Local names also occur in the dependency. Neither function should run.
__attribute__((used)) static int observe(void *block, Word event, void *data) {
  return -1;
}
__attribute__((used)) static void depart(volatile Word *net) { net[0] = 77; }

int init_module(void) { return !init_net[0] && net_ready() == 37 ? 0 : -22; }

void cleanup_module(void) {
  if (net_ready() == 37)
    init_net[0] = 41;
}
