//===- linux_kernel_x86_cpu.c - Guest CPU identity and match tables ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_cpu\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct ID {
  unsigned short vendor, family, model, steppings, feature, flags;
  Word data;
};
struct TypedID {
  unsigned short vendor, family, model, steppings, feature, flags;
  unsigned char extra, type;
  Word data;
};
extern const void *x86_match_cpu(const void *);
Word guest_cpu_probe(const void *table) { return (Word)x86_match_cpu(table); }

Word guest_cpu_ids(Word flags) {
  static const struct ID ids[] = {
      {0, 6, 15, 0, 0, 1, 1},    {5, 7, 15, 0, 0, 1, 2},
      {5, 6, 14, 0, 0, 1, 3},    {5, 6, 15, 2, 0, 1, 4},
      {5, 6, 15, 4, 18, 1, 5},   {5, 6, 15, 4, 17, 3, 6},
      {65535, 0, 0, 0, 0, 1, 7}, {0}};
  static const struct ID wild[] = {{65535, 0, 0, 0, 63, 1, 8}, {0}};
  static const struct ID end[] = {
      {5, 6, 15, 0, 0, 2, 9}, {65535, 0, 0, 0, 0, 1, 10}, {0}};
  static const struct ID wrong[] = {{5, 6, 15, 0, 19, 1, 11}, {0}};
  if (x86_match_cpu(ids) != ids + 5 || x86_match_cpu(wild) != wild)
    return 1;
  if (x86_match_cpu(end) != (flags ? (const void *)0 : end))
    return 2;
  if (x86_match_cpu(wrong))
    return 3;
  return 42;
}

Word guest_typed_ids(Word platform, Word expected) {
  // A typed ID without a platform mask stores the type in extra.
  static const struct TypedID typed[] = {{65535, 0, 0, 0, 0, 1, 3, 0, 8},
                                         {65535, 0, 0, 0, 0, 1, 2, 0, 9},
                                         {65535, 0, 0, 0, 0, 1, 0, 0, 10},
                                         {0}};
  static const struct TypedID masked[] = {{65535, 0, 0, 0, 0, 1, 2, 2, 11},
                                          {65535, 0, 0, 0, 0, 1, 8, 3, 12},
                                          {65535, 0, 0, 0, 0, 1, 8, 2, 13},
                                          {65535, 0, 0, 0, 0, 1, 0, 0, 14},
                                          {0}};
  const struct TypedID *table = platform ? masked : typed;
  const struct TypedID *found = x86_match_cpu(table);
  return found == table + expected &&
                 found->data == expected + (platform ? 11 : 8)
             ? 42
             : 1;
}
