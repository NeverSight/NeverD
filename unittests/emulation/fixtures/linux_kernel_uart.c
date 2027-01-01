//===- linux_kernel_uart.c - Standalone serial driver ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_uart\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

struct serial {
  Word *owner;
  const char *driver_name, *dev_name;
  int major, minor, nr;
  void *console, *state, *tty;
};
extern int uart_register_driver(struct serial *);
extern void uart_unregister_driver(struct serial *);
struct serial sample = {&__this_module, "uart-demo", "ttyTest", 0, 0, 32};
Word guest_serial(unsigned mode) {
  if (mode == 1)
    sample.owner = 0;
  if (mode == 2)
    sample.nr = 0;
  if (mode == 3)
    sample.state = &mode;
  if (mode == 4)
    sample.console = &mode;
  if (uart_register_driver(&sample))
    return sample.tty || sample.state ? 1 : 7;
  if (!sample.tty || !sample.state || sample.state == sample.tty)
    return 2;
  if (mode == 5)
    sample.tty = sample.state;
  if (mode == 6)
    sample.driver_name = "changed";
  uart_unregister_driver(&sample);
  if (mode == 7)
    uart_unregister_driver(&sample);
  return sample.tty || sample.state ? 3 : 42;
}
