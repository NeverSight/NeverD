//===- linux_kernel_consumer.c - Imports from a linked guest kernel -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
#ifdef LEAF
section(".modinfo") static const char version[] =
    "vermagic=6.12.0-neverd\0name=guest_leaf\0depends=guest-consumer\0"
    "parmtype=count:uint\0parm=count:items=42\0\0firmware=one\0firmware=two\0"
    "alias=platform:guest-*\0license=GPL\0custom=\0local=\xff";
section("__versions") static const struct {
  Word version;
  char name[56];
} expected[] = {{0x2468ace0, "update_counter"}};
extern Word update_counter(Word);
static Word (*volatile call_update)(Word) = update_counter;
section(".init.text") int init_module(void) {
  return call_update(7) == 59 ? 0 : -1;
}
#else
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=guest_consumer\0depends=";
extern volatile Word total;
extern Word accumulate(Word, Word);

#ifdef MISMATCH
section("__versions") static const struct {
  Word version;
  char name[64 - sizeof(Word)];
} expected[] = {{0x12345678, "accumulate"}, {0x89abcdee, "total"}};
#else
section("__version_ext_names") static const char names[] = "accumulate\0total";
section("__version_ext_crcs") static const
    unsigned expected[] = {0x12345678, 0x89abcdef};
#endif

Word update_counter(Word count) {
#ifdef BRIDGE
  extern Word ktime_get_ns(void);
  if (ktime_get_ns() != 37)
    return 0;
#endif
  Word before = total;
  return before + accumulate(count, 4);
}

#ifdef BRIDGE
section("__ksymtab_strings") const char bridge_name[] = "update_counter";
section("__kcrctab") const unsigned bridge_version = 0x2468ace0;
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
        ".long update_counter - ., bridge_name - ., 0\n"
        ".popsection\n");
#endif

section(".init.text") int init_module(void) {
  return update_counter(7) == 59 ? 0 : -1;
}
#endif
section(".gnu.linkonce.this_module") int (*__this_module)(void) = init_module;
