//===- linux_kernel_port.c - Ordered guest port transactions ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char info[] =
    "vermagic=6.12.0-neverd\0name=guest_port\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;

#ifdef __aarch64__
extern unsigned char logic_inb(Word);
extern unsigned short logic_inw(Word);
extern unsigned logic_inl(Word);
extern void logic_outb(unsigned char, Word);
extern void logic_outw(unsigned short, Word);
extern void logic_outl(unsigned, Word);

Word guest_port(Word port) {
  logic_outb(0x20, 0x2e);
  if (logic_inb(0x2f) != 0xe9)
    return 1;
  logic_outw(0xabcd, port);
  if (logic_inw(port) != 0x1234)
    return 2;
  logic_outl(0xa5a5b6b6, 0x80);
  return logic_inl(port) == 0xfedcba98 ? 42 : 3;
}

Word guest_port_byte(Word port) { return logic_inb(port); }
#else
Word guest_port(Word port) {
  Word v = (Word)0x89abcdef76543220ULL;
  unsigned char carry;
  __asm__ volatile("stc\n\toutb %%al, $0x2e\n\tinb $0x2f, %%al\n\tsetc %1"
                   : "+a"(v), "=qm"(carry)
                   :
                   : "cc");
  if (!carry || v != (Word)0x89abcdef765432e9ULL)
    return 1;
  v = (Word)0x123456789abcabcdULL;
  __asm__ volatile("outw %%ax, %%dx\n\tinw %%dx, %%ax" : "+a"(v) : "d"(port));
  if (v != (Word)0x123456789abc1234ULL)
    return 2;
  v = (Word)0x12345678a5a5b6b6ULL;
  __asm__ volatile("outl %%eax, $0x80\n\tinl %%dx, %%eax"
                   : "+a"(v)
                   : "d"(port));
  return v == 0xfedcba98 ? 42 : 3;
}

Word guest_port_byte(Word port) {
  unsigned char v;
  __asm__ volatile("inb %%dx, %%al" : "=a"(v) : "d"(port));
  return v;
}

Word guest_port_immediate(Word v) {
  __asm__ volatile("outw %%ax, $0x88\n\tinw $0x88, %%ax" : "+a"(v));
  return v;
}

Word guest_port_invalid(Word mode) {
  if (mode)
    __asm__ volatile(".byte 0xf3, 0x6c" : : "c"(0), "d"(0x2e));
  else
    __asm__ volatile(".byte 0x66, 0xec" : : "d"(0x2e) : "eax");
  return 1;
}
#endif
