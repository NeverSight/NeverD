//===- linux_kernel_data.c - External module input pages -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_data\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

extern volatile unsigned flags[1025];
extern const volatile unsigned limits[2];
__asm__(".type flags, %object\n");
volatile unsigned *volatile limit_slot = &flags[1];

Word guest_data(Word mode) {
  if (mode == 1)
    flags[0] = 1;
  if (mode == 2)
    return limit_slot[1023];
  if (mode == 3)
    return (Word)limit_slot;
  if (flags[0] != 0x12345678 || flags[1023] || limits[1])
    return 0;
  return *limit_slot + limits[0];
}
