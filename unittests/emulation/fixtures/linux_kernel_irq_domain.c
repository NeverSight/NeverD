//===- linux_kernel_irq_domain.c - IRQ resource ownership -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_irq_domain\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;

struct ops {
  void *first[5];
  int (*alloc)(void *, unsigned, unsigned, void *);
  void (*release)(void *, unsigned, unsigned);
  int (*activate)(void *, void *, _Bool);
  void *deactivate, *translate;
};
static volatile unsigned called;
static int give_irq(void *domain, unsigned irq, unsigned count, void *arg) {
  ++called;
  return -1;
}
static void drop_irq(void *domain, unsigned irq, unsigned count) { ++called; }
static int enable_irq_line(void *domain, void *data, _Bool reserve) {
  ++called;
  return 1;
}
static const struct ops vector_ops = {{0}, give_irq, drop_irq, enable_irq_line,
                                      0,   0};
static const struct {
  struct ops ops;
  void *get_fwspec_info;
} extended_ops = {{{0}, give_irq, drop_irq, enable_irq_line, 0, 0}, 0};

extern void *__kmalloc(Word, unsigned);
extern void kfree(void *);
extern void *__irq_domain_alloc_fwnode(unsigned, int, const char *, void *);
extern void irq_domain_free_fwnode(void *);
extern void *acpi_irq_create_hierarchy(unsigned, unsigned, void *,
                                       const struct ops *, void *);
extern void irq_domain_remove(void *);

Word guest_irq_domain(Word mode) {
  void *host = __kmalloc(64, 0x100);
  if (!host)
    return 1;
  void *node = __irq_domain_alloc_fwnode(mode == 1 ? 2 : 1, 0,
                                         mode == 2 ? "wrong" : "vector", 0);
  if (!node) {
    kfree(host);
    return 3;
  }
  const struct ops *table =
      mode == 4 || mode == 8 ? &extended_ops.ops : &vector_ops;
  void *domain = acpi_irq_create_hierarchy(0, 96, node, table,
                                           mode == 3 ? (void *)&called : host);
  if (!domain) {
    kfree(host);
    irq_domain_free_fwnode(node);
    return 5;
  }
  if (mode == 5)
    irq_domain_free_fwnode(node);
  if (mode == 6)
    kfree(host);
  irq_domain_remove(domain);
  if (mode == 7)
    irq_domain_remove(domain);
  kfree(host);
  irq_domain_free_fwnode(node);
  return called ? 17 : 42;
}
