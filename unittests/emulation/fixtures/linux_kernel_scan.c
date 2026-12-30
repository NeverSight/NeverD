//===- linux_kernel_scan.c - Linux kernel variadic text input ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_scan\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

extern int sscanf(const char *Text, const char *Format, ...);

Word guest_scan(void) {
  signed char Byte;
  unsigned short X;
  long L;
  unsigned long long Wide;
  Word Size;
  unsigned Octal;
  int Count = -1, Decimal;
  char WordText[8], Label[6], Tail[3];
  Tail[2] = '!';
  if (sscanf("-2 0x81fd 077 123456789abcdef0 23 712 90",
             "%hhd %hx %li %llX %zu %o %d%n", &Byte, &X, &L, &Wide, &Size,
             &Octal, &Decimal, &Count) != 7 ||
      Byte != -2 || X != 0x81fd || L != 63 || Wide != 0x123456789abcdef0ULL ||
      Size != 23 || Octal != 0712 || Decimal != 90 || Count != 40)
    return 1;
  if (sscanf("ack ready:beef%XZ", "%*s %5[^:]:%7[abcdef]%%%2c", Label, WordText,
             Tail) != 3 ||
      Label[0] != 'r' || Label[4] != 'y' || Label[5] || WordText[0] != 'b' ||
      WordText[3] != 'f' || WordText[4] || Tail[0] != 'X' || Tail[1] != 'Z' ||
      Tail[2] != '!')
    return 2;
  Count = -1;
  Decimal = 17;
  if (sscanf("12 rest +1", "%u %7s %d%n", &Octal, WordText, &Decimal, &Count) !=
          2 ||
      Octal != 12 || WordText[0] != 'r' || WordText[3] != 't' || WordText[4] ||
      Decimal != 17 || Count != -1)
    return 3;
  if (sscanf("13", "%2u%n", &Octal, &Count) != 1 || Count != 2 || Octal != 13)
    return 4;
  return 42;
}

Word guest_scan_input(const char *Text, const char *Format, char *Output) {
  return sscanf(Text, Format, Output, Output + 16, Output + 32, Output + 48,
                Output + 64, Output + 80, Output + 96, Output + 112,
                Output + 128, Output + 144);
}

unsigned scan_first = 0xface1357;
Word guest_scan_bad(Word Mode) {
  static const unsigned ReadOnly = 1;
  if (Mode == 0)
    return sscanf("31 8", "%u %u", &scan_first, &ReadOnly);
  if (Mode == 1)
    return sscanf("31 8", "%u %u", &scan_first, &scan_first);
  return sscanf("31 x", "%u %u", &scan_first, &ReadOnly);
}
