//===- linux_kernel_strings.c - Kernel byte and string helpers ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_strings\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

struct Attribute {
  unsigned short length, flags;
  unsigned char payload[8];
};
extern int nla_memcpy(void *, const struct Attribute *, int);
extern long nla_strscpy(void *, const struct Attribute *, Word);
extern Word nla_strlcpy(void *, const struct Attribute *, Word);

Word guest_read_attribute(Word op, void *dest, const struct Attribute *src,
                          Word size) {
  if (op == 0)
    return nla_memcpy(dest, src, (int)size);
  if (op == 1)
    return nla_strscpy(dest, src, size);
  return nla_strlcpy(dest, src, size);
}

Word guest_attribute_copies(Word mode) {
  struct Attribute attr = {10, 0xc123, {'a', 0, 'b', 0xfe, 'x', 0, 0x99}};
  unsigned char out[10];
  switch (mode) {
  case 1:
    attr.length = 3;
    return nla_memcpy(out, &attr, 4);
  case 2:
    return nla_memcpy(out, &attr, -1);
  case 3:
    return nla_strscpy(out, &attr, 65536);
  case 4:
    return nla_strlcpy(attr.payload + 1, &attr, 3);
  case 5:
    return nla_memcpy((void *)0, &attr, 1);
  }
  for (unsigned i = 0; i < sizeof(out); ++i)
    out[i] = 0xa5;
  if (nla_memcpy(out + 1, &attr, 8) != 6 || out[0] != 0xa5 || out[1] != 'a' ||
      out[2] || out[3] != 'b' || out[4] != 0xfe || out[5] != 'x' || out[6] ||
      out[7] || out[8] || out[9] != 0xa5)
    return 1;
  if (nla_strscpy(out + 1, &attr, 5) != -7 || out[5] || out[4] != 0xfe ||
      nla_strlcpy(out + 1, &attr, 4) != 5 || out[4] || out[3] != 'b')
    return 2;
  if (nla_strscpy((void *)0, &attr, 0) != -7 ||
      nla_strlcpy((void *)0, &attr, 0) != 5 || nla_memcpy((void *)0, &attr, 0))
    return 3;
  attr.length = 9;
  out[7] = out[8] = 0x56;
  if (nla_strscpy(out + 1, &attr, 8) != 5 || out[2] || out[3] != 'b' ||
      out[5] != 'x' || out[6] || out[7] || out[8] || out[9] != 0xa5)
    return 4;
  attr.length = 6;
  if (nla_memcpy(out + 1, &attr, 1) != 1 || out[1] != 'a' ||
      nla_strlcpy(out + 1, &attr, 1) != 1 || out[1])
    return 5;
  attr.length = 4;
  if (nla_strscpy(out + 1, &attr, 8) || out[5] || out[9] != 0xa5)
    return 6;
  return 42;
}

extern char *strchr(const char *, int);
extern char *strchrnul(const char *, int);
extern char *strrchr(const char *, int);
extern char *strnchr(const char *, Word, int);
extern char *strstr(const char *, const char *);
extern char *strnstr(const char *, const char *, Word);
extern char *strpbrk(const char *, const char *);
extern Word strspn(const char *, const char *);
extern Word strcspn(const char *, const char *);
extern char *strsep(char **, const char *);
extern char *skip_spaces(const char *);
extern char *strim(char *);
extern int strncasecmp(const char *, const char *, Word);
extern int strcasecmp(const char *, const char *);
extern char *strcpy(char *, const char *);
extern char *strncpy(char *, const char *, Word);
extern Word strlcpy(char *, const char *, Word);
extern Word strlcat(char *, const char *, Word);
extern int memcmp(const void *, const void *, Word);
extern int bcmp(const void *, const void *, Word);
extern void *memchr_inv(const void *, int, Word);
extern void *memscan(void *, int, Word);
extern void *__memcpy(void *, const void *, Word);
extern void *__memmove(void *, const void *, Word);
extern void *__memset(void *, int, Word);
extern char *kstrndup(const char *, Word, unsigned);
extern char *kmemdup_nul(const char *, Word, unsigned);
extern void kfree(const void *);

Word guest_bcmp(const void *a, const void *b, Word size) {
  return bcmp(a, b, size) != 0;
}

Word guest_strings(void) {
  char s[] = "aabaac\0bcd";
#if defined(__aarch64__)
  const char *last_nul = 0;
#else
  const char *last_nul = s + 6;
#endif
  if (strchr(s, 'a') != s || strrchr(s, 'a') != s + 4 ||
      strchr(s, 0) != s + 6 || strrchr(s, 0) != last_nul ||
      strchrnul(s, 'd') != s + 6 || strchr(s, 'd') || strnchr(s, 6, 0) ||
      strnchr(s, 7, 0) != s + 6 || strnchr(0, 0, 'c') ||
      strchr(s, 0x162) != s + 2)
    return 1;
  if (strstr(s, "aac") != s + 3 || strstr(s, "bcd") || strnstr(s, "bcd", 9) ||
      strnstr(s, "bcd", 10) != s + 7 || strnstr(s, "", 0) != s ||
      strnstr(s, "ba", 2))
    return 2;
  if (memchr_inv(s, 'a', 2) || memchr_inv(s, 'a', 9) != s + 2 ||
      memscan(s, 'b', 2) != s + 2 || memscan(s, 'd', 10) != s + 9)
    return 3;
  if (strpbrk(s, "bc") != s + 2 || strpbrk(s, "") || strspn(s, "ab") != 5 ||
      strcspn(s, "dc") != 5)
    return 4;
  char list[] = ",A::";
  char *cursor = list;
  if (strsep(&cursor, ",:") != list || cursor != list + 1 ||
      strsep(&cursor, ",:") != list + 1 || cursor != list + 3 ||
      strsep(&cursor, ",:") != list + 3 || cursor != list + 4 ||
      strsep(&cursor, ",:") != list + 4 || cursor || strsep(&cursor, 0) ||
      memcmp(list, "\0A\0\0", 5))
    return 5;
  char spaced[] = "\xa0\t x y \r\n";
  char blank[] = " \t";
  if (skip_spaces(spaced) != spaced + 3 || strim(spaced) != spaced + 3 ||
      memcmp(spaced, "\xa0\t x y\0\r\n", 10) || strim(blank) != blank || *blank)
    return 6;
  if (strcasecmp("Ne\xc0\xde", "nE\xe0\xfe") ||
      strcasecmp("\xd7", "\xf7") != -32 || strcasecmp("A", "") != 'a' ||
      strncasecmp("A", "", 1) != 'A' || strncasecmp("ab", "AX", 1) ||
      strncasecmp(0, 0, 0))
    return 7;
  return 42;
}

Word guest_string_copies(void) {
  char s[] = "ab\0cd";
  char dst[12];
  if (__memset(dst, 0x121, sizeof(dst)) != dst ||
      __memcpy(dst + 1, s, 5) != dst + 1 ||
      __memmove(dst + 2, dst + 1, 5) != dst + 2 ||
      memcmp(dst, "!aab\0cd!!!!!", sizeof(dst)))
    return 1;
  if (strncpy(dst + 1, s, 6) != dst + 1 || memcmp(dst, "!ab\0\0\0\0!", 8) ||
      strncpy(dst + 7, "123", 2) != dst + 7 || memcmp(dst + 7, "12!", 3) ||
      strcpy(dst + 2, "X") != dst + 2 || memcmp(dst, "!aX\0", 4) ||
      strncpy(dst, 0, 0) != dst)
    return 2;
  char *shortened = kstrndup(s, 1, 0);
  char *early = kstrndup(s, 5, 0);
  char *binary = kmemdup_nul(s, 5, 0);
  char *empty = kmemdup_nul(s, 0, 0);
  if (!shortened || !early || !binary || !empty || *empty ||
      memcmp(shortened, "a", 2) || memcmp(early, "ab", 3) ||
      memcmp(binary, "ab\0cd", 6) || kstrndup(0, 5, 0) || kmemdup_nul(0, 1, 0))
    return 3;
  kfree(shortened);
  kfree(early);
  kfree(binary);
  kfree(empty);
  return 42;
}

Word guest_memscan(void) {
  char bytes[] = "ab";
  if (memscan(bytes, 0x17a, 2) != bytes + 2 ||
      memscan(bytes, 0x161, 0) != bytes)
    return 0;
  return 40 + ((char *)memscan(bytes, 0x161, 2) - bytes);
}

extern unsigned __bitmap_weight(const Word *, unsigned);
extern unsigned __bitmap_weight_and(const Word *, const Word *, unsigned);
extern unsigned __bitmap_weight_andnot(const Word *, const Word *, unsigned);

Word guest_bitmap_weights(void) {
  const unsigned n = sizeof(Word) * 8;
  static const Word left[] = {~0UL, 0x35, ~0UL};
  static const Word right[] = {5, ~0UL, 0};
  static const Word large[] = {[0] = 1, [4096 / sizeof(Word)] = ~0UL};
  if (__bitmap_weight(0, 0) || __bitmap_weight_and(0, 0, 0) ||
      __bitmap_weight_andnot(0, 0, 0))
    return 1;
  if (__bitmap_weight(left, n) != n || __bitmap_weight(left, n + 5) != n + 3 ||
      __bitmap_weight(left, 2 * n + 1) != n + 5)
    return 2;
  if (__bitmap_weight_and(left, right, n + 5) != 5 ||
      __bitmap_weight_andnot(left, right, n + 5) != n - 2)
    return 3;
  if (__bitmap_weight(large, 4096 * 8 + 5) != 6)
    return 4;
  return 42;
}

extern Word _find_first_bit(const Word *, Word);
extern Word _find_first_zero_bit(const Word *, Word);
extern Word _find_next_bit(const Word *, Word, Word);
extern Word _find_next_zero_bit(const Word *, Word, Word);

Word guest_bitmap_find(void) {
  enum { n = sizeof(Word) * 8 };
  static const Word set[] = {0, 4UL | (1UL << (n - 1)), ~3UL};
  static const Word clear[] = {~0UL, ~(1UL << (n - 1)), 3};
  static const Word large[] = {[4096 / sizeof(Word)] = 8};
  if (_find_first_bit(0, 0) || _find_first_zero_bit(0, 0) ||
      _find_next_bit(0, n, n) != n || _find_next_zero_bit(0, n, ~0UL) != n)
    return 1;
  if (_find_first_bit(set, n + 3) != n + 2 ||
      _find_first_bit(set, n + 1) != n + 1 ||
      _find_next_bit(set, 3 * n, n + 2) != n + 2 ||
      _find_next_bit(set, 3 * n, n + 3) != 2 * n - 1 ||
      _find_next_bit(set, 2 * n + 1, 2 * n) != 2 * n + 1 ||
      _find_next_bit(set, 2 * n + 3, 2 * n) != 2 * n + 2)
    return 2;
  if (_find_first_zero_bit(clear, 2 * n) != 2 * n - 1 ||
      _find_first_zero_bit(clear, n + 5) != n + 5 ||
      _find_next_zero_bit(clear, 3 * n, n + 1) != 2 * n - 1 ||
      _find_next_zero_bit(clear, 2 * n + 1, 2 * n) != 2 * n + 1 ||
      _find_next_zero_bit(clear, 3 * n, 2 * n) != 2 * n + 2)
    return 3;
  if (_find_first_bit(large, 4096 * 8 + 5) != 4096 * 8 + 3)
    return 4;
  return 42;
}

Word guest_string_lengths(void) {
  char dst[8];
  __memset(dst, '!', sizeof(dst));
  if (strlcpy(0, "abcd", 0) != 4 || strlcpy(dst, "x", 1) != 1 ||
      memcmp(dst, "\0!", 2))
    return 1;
  if (strlcpy(dst, "ab", ~0UL) != 2 || memcmp(dst, "ab\0!", 4) ||
      strlcat(dst, "c", 4) != 3 || memcmp(dst, "abc\0!", 5))
    return 2;
  if (strlcat(dst, "defgh", 6) != 8 || memcmp(dst, "abcde\0!", 7) ||
      strlcat(dst, "X", 6) != 6 || memcmp(dst, "abcde\0!", 7))
    return 3;
  if (strlcpy(dst, "wxyz", 3) != 4 || memcmp(dst, "wx\0de\0!", 7) ||
      strlcpy(dst, "", 5) || memcmp(dst, "\0x\0", 3))
    return 4;
  return 42;
}

Word guest_scan_end(char *s, Word mode) {
  switch (mode) {
  case 0:
    return (Word)strchr(s, 'X');
  case 1:
    return (Word)strnstr(s, "ababac", 256);
  case 2:
    return (Word)strnchr(s, 1, 'Q');
  case 3:
    return (Word)strrchr(s, 'X');
  case 4:
    return (Word)strncpy(s, "x", 2);
  case 5:
    return (Word)strncpy(s, "x", ~0UL);
  case 6:
    return (Word)kmemdup_nul(s, ~0UL, 0);
  case 7:
    return (Word)strcpy(s, s + 1);
  case 9:
    return strlcpy(s, "abc", 2);
  case 10:
    return strlcat(s, "abc", 1);
  case 11:
    return strlcpy(0, s, 0);
  case 12:
    return strlcat(s, "abc", 0);
  case 13:
    return __bitmap_weight((Word *)s, 1);
  case 14:
    return __bitmap_weight_and((Word *)s, 0, ~0U);
  case 15:
    return __bitmap_weight_andnot((const Word *)"abcdefgh", (Word *)s, 1);
  case 16:
    return _find_first_bit((Word *)s, ~0UL);
  case 17:
    return _find_next_zero_bit((Word *)s, ~0UL, sizeof(Word) * 8);
  case 18:
    return _find_next_bit((const Word *)(~0UL - 3), ~0UL, sizeof(Word) * 8);
  default:
    return (Word)strsep((char **)s, ":");
  }
}
