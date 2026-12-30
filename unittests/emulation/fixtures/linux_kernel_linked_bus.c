//===- linux_kernel_linked_bus.c - Kernel provider and bus client --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))

#ifdef PROVIDER
section("__ex_table") static const Word exceptions[] = {0};
section(".altinstructions") static const Word alternatives[] = {0};
section(".init.text") void boot_only(void) { __builtin_trap(); }

volatile Word calls;
void prepare_sensor(Word *value) {
  ++calls;
  *value += 25;
}
int __platform_driver_register(Word *driver, Word *owner) {
  calls += 10;
  return driver && owner ? -11 : -22;
}
void platform_driver_unregister(Word *driver) { calls += 100; }

section("__ksymtab_strings") const char names[] =
    "__platform_driver_register\0platform_driver_unregister\0prepare_sensor";
section("__kcrctab") const
    unsigned crcs[] = {0x12345678, 0x235689ab, 0x56127890};
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#if defined(__i386__)
        ".long __platform_driver_register, names, 0\n"
        ".long platform_driver_unregister, names + 27, 0\n"
        ".long prepare_sensor, names + 54, 0\n"
#else
        ".long __platform_driver_register - ., names - ., 0\n"
        ".long platform_driver_unregister - ., names + 27 - ., 0\n"
        ".long prepare_sensor - ., names + 54 - ., 0\n"
#endif
        ".popsection\n");
#else
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=linked_bus\0depends=";
section(".gnu.linkonce.this_module") Word __this_module;
section("__versions") static const struct {
  Word crc;
  char symbol[64 - sizeof(Word)];
} expected[] = {
#ifdef MISMATCH
    {0x12345679, "__platform_driver_register"},
#else
    {0x12345678, "__platform_driver_register"},
#endif
    {0x235689ab, "platform_driver_unregister"},
    {0x56127890, "prepare_sensor"}};

extern void prepare_sensor(Word *);
extern int __platform_driver_register(Word *, Word *);
extern void platform_driver_unregister(Word *);
#ifdef STORE_ADDRESS
int (*stored)(Word *, Word *) = __platform_driver_register;
#endif
Word sensor = 17;
section(".init.text") int init_module(void) {
  prepare_sensor(&sensor);
  return __platform_driver_register(&sensor, &__this_module);
}
void cleanup_module(void) { platform_driver_unregister(&sensor); }
#endif
