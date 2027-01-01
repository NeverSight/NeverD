//===- linux_kernel_shared.c - Imports across two guest modules ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
extern volatile Word shared_data;
extern Word strlen(const char *);
extern const Word common_marker;

struct references {
  volatile Word *counter;
  Word (*length)(const char *);
  const Word *common;
  const Word *local;
};

#ifdef PROVIDER
section(".modinfo") static const
    char version[] = "vermagic=6.12.0-neverd\0name=guest_provider\0depends=";
extern const Word provider_marker;
static volatile struct references refs = {&shared_data, strlen, &common_marker,
                                          &provider_marker};

Word shared_update(volatile struct references *user) {
  if (refs.counter != user->counter || refs.length != user->length ||
      refs.common != user->common || refs.local == user->local)
    return 0;
  *refs.counter += refs.length("ab");
  return *refs.counter;
}
section("__ksymtab_strings") const char entry_name[] = "shared_update";
section("__ksymtab_strings") const char entry_space[] = "GUEST_SHARED";
#if defined(__i386__)
section("__kcrctab") const unsigned crc = 0x13579bdf;
#else
__asm__(".pushsection __kcrctab,\"a\"\n"
        ".balign 4\n"
        ".long __crc_shared_update\n"
        ".popsection\n");
#endif
#if defined(__aarch64__)
__asm__(".pushsection .rodata.small,\"a\"\n"
        ".balign 2\n"
        ".short small_field + 2\n"
        ".popsection\n");
#endif
__asm__(".pushsection __ksymtab,\"a\"\n"
        ".balign 4\n"
#if defined(__i386__)
        ".long shared_update, entry_name, entry_space\n"
#else
        ".long shared_update - ., entry_name - ., entry_space - .\n"
#endif
        ".popsection\n");
int init_module(void) { return -1; }
#else
section(".modinfo") static const char version[] =
    "vermagic=6.12.0-neverd\0name=guest_user\0depends=guest-provider\0"
    "import_ns=GUEST_SHARED";
section("__versions") static const struct {
  Word version;
  char name[64 - sizeof(Word)];
} expected[] = {{0x13579bdf, "shared_update"}};
extern const Word user_marker;
extern Word shared_update(volatile struct references *);
static volatile struct references refs = {&shared_data, strlen, &common_marker,
                                          &user_marker};

int init_module(void) {
  if (shared_update(&refs) != 42 || *refs.counter != 42)
    return -1;
  return refs.length("abc") == 3 ? 0 : -2;
}
#endif
section(".gnu.linkonce.this_module") int (*__this_module)(void) = init_module;
