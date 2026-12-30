//===- linux_kernel_i386_page.c - Direct map address forms ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
__attribute__((used, section(".modinfo"))) static const char version[] =
    "vermagic=6.12.0-neverd\0name=guest_page\0depends=";
__attribute__((used, section(".gnu.linkonce.this_module"))) Word __this_module;
extern volatile unsigned char empty_zero_page[];
#ifndef PAGE_OFFSET
#define PAGE_OFFSET 0xc0000000U
#endif

#ifdef PAGE_POINTER
volatile Word data_pointer = (Word)empty_zero_page - PAGE_OFFSET;
#endif

Word page_address(void) {
  Word value;
#ifdef PAGE_LOAD
  // 8b b8 disp32: the ModRM byte resembles a MOV EAX, imm32 opcode.
  __asm__("movl empty_zero_page-%c1(%%eax), %0"
          : "=D"(value)
          : "i"(PAGE_OFFSET), "a"(0));
#else
  __asm__("movl $empty_zero_page-%c1, %0" : "=r"(value) : "i"(PAGE_OFFSET));
#endif
  return value;
}

Word page_byte(void) { return *empty_zero_page; }
