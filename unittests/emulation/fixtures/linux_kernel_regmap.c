//===- linux_kernel_regmap.c - Kernel register map transactions -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_registers\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct regmap;
extern int regmap_read(struct regmap *, unsigned, unsigned *);
extern int regmap_write(struct regmap *, unsigned, unsigned);
extern int regmap_update_bits_base(struct regmap *, unsigned, unsigned,
                                   unsigned, _Bool *, _Bool, _Bool);
extern int regmap_bulk_read(struct regmap *, unsigned, void *, Word);
extern int regmap_bulk_write(struct regmap *, unsigned, const void *, Word);
extern int regmap_raw_read(struct regmap *, unsigned, void *, Word);
extern int regmap_raw_write(struct regmap *, unsigned, const void *, Word);

Word guest_read(struct regmap *Map, unsigned Register, unsigned *Output) {
  return regmap_read(Map, Register, Output);
}

Word guest_async(struct regmap *Map) {
  return regmap_update_bits_base(Map, 4, 255, 42, 0, 1, 0);
}

Word guest_registers(struct regmap *Map) {
  unsigned Values[2] = {0, 0xdeadcafe};
  if (regmap_read(Map, 0, Values) || Values[0] != 0x8000002a ||
      Values[1] != 0xdeadcafe)
    return 1;
  if (regmap_write(Map, 2, Values[0] & 255))
    return 2;
  _Bool Changed = 0;
  if (regmap_update_bits_base(Map, 4, 255, 42, &Changed, 0, 1) || !Changed)
    return 3;
  if (regmap_update_bits_base(Map, 4, 255, 42, &Changed, 0, 0) || Changed)
    return 4;
  if (regmap_update_bits_base(Map, 6, 255, 42, 0, 0, 0))
    return 5;
  unsigned short Buffer[3] = {0, 0, 0xface};
  if (regmap_bulk_read(Map, 8, Buffer, 2) || Buffer[0] != 0x3040 ||
      Buffer[1] != 0x5060 || Buffer[2] != 0xface)
    return 6;
  if (regmap_bulk_write(Map, 16, Buffer, 2))
    return 7;
  if (regmap_raw_read(Map, 20, Buffer, 3) || Buffer[0] != 0xaa55 ||
      Buffer[1] != 0x5077)
    return 8;
  if (regmap_raw_write(Map, 24, Buffer, 3))
    return 9;
  if (regmap_read(Map, 0, Values) != -5 || Values[0] != 0x8000002a)
    return 10;
  if (regmap_write(Map, 2, 42) != -22)
    return 11;
  Changed = 1;
  if (regmap_update_bits_base(Map, 4, 255, 42, &Changed, 0, 0) != -5 || Changed)
    return 12;
  return 42;
}
