//===- linux_kernel_parameters.c - Imported Linux parameter helpers ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

__attribute__((used, section(".modinfo"))) static const char version[] =
    "vermagic=6.12.0-neverd\0name=guest_parameters\0depends=";
__attribute__((used, section(".init.text"))) int init_module(void) { return 0; }
__attribute__((used, section(".gnu.linkonce.this_module"))) int (
    *__this_module)(void) = init_module;

#define PARSER(symbol, type)                                                   \
  extern int symbol(const char *, unsigned, type *);                           \
  int parse_##symbol(const char *s, unsigned base, type *value) {              \
    return symbol(s, base, value);                                             \
  }
PARSER(kstrtoull, unsigned long long)
PARSER(kstrtoll, long long)
PARSER(_kstrtoul, unsigned long)
PARSER(_kstrtol, long)
PARSER(kstrtouint, unsigned)
PARSER(kstrtoint, int)
PARSER(kstrtou16, unsigned short)
PARSER(kstrtos16, short)
PARSER(kstrtou8, unsigned char)
PARSER(kstrtos8, signed char)
#undef PARSER

extern int kstrtobool(const char *, _Bool *);
int parse_kstrtobool(const char *s, _Bool *value) {
  return kstrtobool(s, value);
}

extern void *kmemdup_noprof(const void *, unsigned long, unsigned);
extern void kfree(const void *);
int check_duplicate(void) {
  const unsigned char source[] = {3, 9, 17, 0};
  unsigned char *p = kmemdup_noprof(source, sizeof(source), 0);
  if (!p)
    return -12;
  int value = 0;
  for (unsigned i = 0; i < sizeof(source); ++i)
    value += p[i];
  kfree(p);
  return value;
}
