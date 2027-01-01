//===- linux_kernel_imports.c - Standalone module pointer references -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef Word (*Callback)(void);
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_imports\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

// One typed function, one typed object and two undefined symbols with
// no ELF kind. Pointer relocations alone do not tell these cases apart.
extern Word ktime_get(void);
extern Word deferred_callback(void);
extern const Word parameter_ops;
extern const Word other_ops;
__asm__(".type deferred_callback, %function\n"
        ".type parameter_ops, %object\n");
Callback volatile callbacks[] = {ktime_get, deferred_callback, ktime_get};
const Word *volatile tables[] = {&parameter_ops, &other_ops, &parameter_ops};

// A relative pointer in a data record is measured from its own field.
// Neither code relocations nor interior pointers can use this rule.
#if defined(RELATIVE_CODE)
__asm__(".pushsection .text.bad_reference,\"ax\",%progbits\n"
        ".long parameter_ops - .\n"
        ".popsection\n");
#elif defined(RELATIVE_OFFSET)
__asm__(".pushsection .rodata.bad_reference,\"a\",%progbits\n"
        ".long parameter_ops + 4096 - .\n"
        ".popsection\n");
#else
__asm__(".pushsection .rodata.relative,\"a\",%progbits\n"
        ".balign 8\n"
        ".global relative_table\n"
        ".type relative_table, %object\n"
        "relative_table:\n"
        ".long deferred_callback - .\n"
        ".long parameter_ops - .\n"
#ifdef __aarch64__
        ".quad parameter_ops - .\n"
#endif
        ".size relative_table, . - relative_table\n"
        ".popsection\n");
#endif

Word guest_imports(Word mode) {
  if (mode == 1)
    return *tables[0];
  if (mode == 2)
    return callbacks[1]();
  if (mode == 3)
    return (Word)tables[0];
  if (mode == 4)
    return (Word)callbacks[0];
  if (tables[0] == tables[1] || tables[0] != tables[2] || !tables[0] ||
      !tables[1] || tables[0] != &parameter_ops)
    return 1;
  if (!callbacks[0] || !callbacks[1] || callbacks[0] == callbacks[1] ||
      callbacks[0] != callbacks[2] || callbacks[0] != ktime_get)
    return 2;
  if (ktime_get() != 42)
    return 3;
  return callbacks[0]();
}
