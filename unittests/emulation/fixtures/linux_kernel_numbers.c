//===- linux_kernel_numbers.c - Linux numeric parameter conversions ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
typedef unsigned long long Wide;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_numbers\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

#define integer(symbol, user, type)                                            \
  extern int symbol(const char *, unsigned, type *);                           \
  extern int user(const char *, Word, unsigned, type *);                       \
  int guest_##symbol(const char *s, unsigned base, type *out) {                \
    return symbol(s, base, out);                                               \
  }                                                                            \
  int guest_##user(const char *s, Word count, unsigned base, type *out) {      \
    return user(s, count, base, out);                                          \
  }

integer(kstrtoull, kstrtoull_from_user,
        Wide) integer(kstrtoll, kstrtoll_from_user,
                      long long) integer(_kstrtoul, kstrtoul_from_user, Word)
    integer(_kstrtol, kstrtol_from_user, long)
        integer(kstrtouint, kstrtouint_from_user, unsigned)
            integer(kstrtoint, kstrtoint_from_user, int)
                integer(kstrtou16, kstrtou16_from_user, unsigned short)
                    integer(kstrtos16, kstrtos16_from_user, short)
                        integer(kstrtou8, kstrtou8_from_user, unsigned char)
                            integer(kstrtos8, kstrtos8_from_user, signed char)
#undef integer

                                extern int kstrtobool(const char *, _Bool *);
extern int kstrtobool_from_user(const char *, Word, _Bool *);
int guest_kstrtobool(const char *s, _Bool *out) { return kstrtobool(s, out); }
int guest_kstrtobool_from_user(const char *s, Word count, _Bool *out) {
  return kstrtobool_from_user(s, count, out);
}

#define prefix(symbol, type)                                                   \
  extern type symbol(const char *, char **, unsigned);                         \
  Word guest_##symbol(const char *s, char **end, unsigned base, Wide *value) { \
    *value = symbol(s, end, base);                                             \
    return *value;                                                             \
  }
prefix(simple_strtoul, Word) prefix(simple_strtol, long)
    prefix(simple_strtoull, Wide) prefix(simple_strtoll, long long)
#undef prefix

        extern Wide memparse(const char *, char **);
Word guest_memparse(const char *s, char **end, Wide *value) {
  *value = memparse(s, end);
  return *value;
}

Word guest_prefix(void) {
  const char *text = "0x10GiB";
  char *end;
  if (memparse(text, &end) != (16ULL << 30) || end != text + 5)
    return 1;
  if (memparse("16E", 0) || memparse("012kB", 0) != 10240)
    return 2;
  text = "0x!";
  if (simple_strtoul(text, &end, 0) || end != text + 1 ||
      simple_strtoul(text, &end, 16) || end != text + 2)
    return 3;
  if (simple_strtoll("-4294967297", 0, 10) != -4294967297LL ||
      simple_strtol("-0Xff", 0, 0) != -255 ||
      simple_strtoull("18446744073709551617", 0, 10) != 1)
    return 4;
  Word result = 17;
  int status = _kstrtoul("4294967296", 10, &result);
  if (sizeof(Word) == 4 ? (status != -34 || result != 17)
                        : (status || result != (Word)4294967296ULL))
    return 5;
  return 42;
}

// The user area begins with "0x1f\n\0on\0-128\n\0En". Test the fourth
// argument, narrow writes, a clipped bool and a fault on the last byte.
Word guest_user_numbers(const char *user, Word size) {
  Word word = 0;
  if (kstrtoul_from_user(user, 5, 0, &word) || word != 31)
    return 1;
  _Bool flag = 0;
  if (kstrtobool_from_user(user + 6, size, &flag) || !flag)
    return 2;
  signed char byte = 0;
  if (kstrtos8_from_user(user + 9, 5, 10, &byte) || byte != -128)
    return 3;
  unsigned char positive = 33;
  if (kstrtou8_from_user(user + 9, 5, 10, &positive) != -22 || positive != 33)
    return 4;
  flag = 0;
  if (kstrtobool_from_user(user + 15, 2, &flag) || !flag)
    return 5;
  Wide wide = 55;
  if (kstrtoull_from_user(user + size - 1, 2, 10, &wide) != -14 || wide != 55)
    return 6;
  if (kstrtos8_from_user(user + 10, 3, 10, &byte) != -34 || byte != -128)
    return 7;
  return 42;
}
