//===- linux_kernel_percpu_user.c - Import through another module ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.1.0-neverd\0name=tick_user\0depends=ticks";

extern unsigned long add_ticks(unsigned long amount);

// Only the dependency references the per-CPU symbol. The second call
// observes the write through the same instance of the kernel template.
int init_module(void) {
  if (add_ticks(7) != 42)
    return -1;
  return add_ticks(1) == 43 ? 0 : -2;
}
section(".gnu.linkonce.this_module") int (*__this_module)(void) = init_module;
