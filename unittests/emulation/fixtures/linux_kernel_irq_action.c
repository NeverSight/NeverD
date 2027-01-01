//===- linux_kernel_irq_action.c - IRQ registration and release ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef int (*Handler)(int, void *);
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_irq_action\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;
extern int request_threaded_irq(unsigned, Handler, Handler, Word, const char *,
                                void *);
extern int devm_request_threaded_irq(void *, unsigned, Handler, Handler, Word,
                                     const char *, void *);
extern const void *free_irq(unsigned, void *);
extern void devm_free_irq(void *, unsigned, void *);

static Word cookie;
static volatile unsigned calls;
static const char primary_name[] = "sensor";
static int status_irq(int irq, void *arg) {
  ++calls;
  return 2;
}
static int sample_irq(int irq, void *arg) {
  ++calls;
  return 1;
}

Word guest_irq_action(unsigned mode) {
  void *device = (void *)0x41000400;
  void *other = (void *)0x42000400;
  Word flags = 0x2081;
  int r = request_threaded_irq(17, mode == 1 ? sample_irq : status_irq,
                               sample_irq, mode == 2 ? flags + 1 : flags,
                               mode == 3 ? "wrong" : primary_name, &cookie);
  if (r)
    return r == -16 ? 3 : 1;
  if (mode == 4)
    return free_irq(17, other) != 0;
  r = devm_request_threaded_irq(device, 17, 0, sample_irq,
                                mode == 8 ? 0x2082 : flags, "second",
                                mode == 5 || mode == 9 ? &cookie : other);
  if (!r) {
    devm_free_irq(mode == 6 ? other : device, 17, other);
    if (mode == 7)
      devm_free_irq(device, 17, other);
  }
  if (free_irq(17, &cookie) != primary_name || calls)
    return 2;
  return r == -12 ? 5 : r ? 6 : 42;
}
