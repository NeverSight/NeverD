//===- linux_kernel_bitmap.c - Kernel word and bitmap search ABIs --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
typedef unsigned long Word;
#define section(name) __attribute__((used, section(name)))
section(".modinfo") static const
    char info[] = "vermagic=6.12.0-neverd\0name=guest_bitmap\0depends=";
section(".gnu.linkonce.this_module") Word descriptor;

enum { n = sizeof(Word) * 8 };
extern Word find_first_bit(const Word *, Word);
extern Word find_first_zero_bit(const Word *, Word);
extern Word find_next_bit(const Word *, Word, Word);
extern Word find_next_zero_bit(const Word *, Word, Word);
extern Word find_next_and_bit(const Word *, const Word *, Word, Word);
extern Word _find_next_bit(const Word *, const Word *, Word, Word, Word, Word);
extern Word _find_first_and_bit(const Word *, const Word *, Word);
extern Word _find_next_and_bit(const Word *, const Word *, Word, Word);
extern Word _find_next_andnot_bit(const Word *, const Word *, Word, Word);
extern Word __find_nth_bit(const Word *, Word, Word);
extern Word __find_nth_and_bit(const Word *, const Word *, Word, Word);
extern Word __find_nth_andnot_bit(const Word *, const Word *, Word, Word);
extern void __bitmap_set(Word *, unsigned, int);
extern void __bitmap_clear(Word *, unsigned, int);

extern int bitmap_parse(const char *, unsigned, Word *, int);

unsigned guest_bitmap_parse(const char *text, unsigned length, Word *out,
                            int bits) {
  return bitmap_parse(text, length, out, bits);
}

Word guest_bitmap_text(Word mode, char *end) {
  union {
    Word aligned[16 / sizeof(Word)];
    unsigned part[4];
  } mask;
  for (unsigned i = 0; i < 4; ++i)
    mask.part[i] = 0xa5a5a5a5;
  if (mode == 1 || mode == 2) {
    end[-2] = 'B';
    end[-1] = mode == 1 ? '\n' : 0;
    return bitmap_parse(end - 2, 256, mask.aligned, 13) || mask.part[0] != 11 ||
                   mask.part[1] != 0xa5a5a5a5
               ? 1
               : 42;
  }
  if (mode == 3)
    return bitmap_parse("1", 1, mask.aligned, -1);
  if (mode == 4)
    return bitmap_parse("1", 1, (Word *)1, 32);
  if (mode == 5)
    return bitmap_parse(end, 1, mask.aligned, 32);
  if (mode == 6) {
    mask.part[0] = '1';
    return bitmap_parse((char *)mask.part, 1, mask.aligned, 32);
  }
  if (bitmap_parse(" 7,\t00b\xA0"
                   "CAfe,\nignored",
                   23, mask.aligned, 96) ||
      mask.part[0] != 0xcafe || mask.part[1] != 11 || mask.part[2] != 7 ||
      mask.part[3] != 0xa5a5a5a5)
    return 1;
  if (bitmap_parse("1X1,2", 5, mask.aligned, 96) != -22 || mask.part[0] != 2 ||
      mask.part[1] != 11 || mask.part[2] != 7)
    return 2;
  if (bitmap_parse("FFFF,3", 6, mask.aligned, 35) != -75 || mask.part[0] != 3 ||
      mask.part[1] != 0xffff)
    return 3;
  if (bitmap_parse("123456789", 9, mask.aligned, 64) != -75 ||
      mask.part[0] != 3 || bitmap_parse("0,4", 3, mask.aligned, 32) != -75 ||
      mask.part[0] != 4)
    return 4;
  if (bitmap_parse("1", 1, mask.aligned, 35) || mask.part[0] != 1 ||
      mask.part[1] != 0xfff8 || mask.part[2] != 7)
    return 5;
  if (bitmap_parse("abcd", 2, mask.aligned, 64) || mask.part[0] != 0xab ||
      mask.part[1] || bitmap_parse("3", 1, mask.aligned, 0) != -75)
    return 6;
  return 42;
}

static const Word a[] = {13, 3, 4};
static const Word b[] = {10, 2, 0};

Word guest_bitmap_legacy(void) {
  if (find_first_bit(b, n) != 1 || find_first_zero_bit(a, n) != 1)
    return 1;
  if (find_next_bit(a, 2 * n, 5) != n || find_next_zero_bit(a, n, 2) != 4)
    return 2;
  return find_next_and_bit(a, b, 2 * n, 4) == n + 1 ? 42 : 3;
}

Word guest_bitmap_combined(void) {
  if (_find_next_bit(a, b, n, 0, 0, 0) != 3 ||
      _find_next_bit(a, b, 2 * n, 4, 0, 0) != n + 1)
    return 1;
  if (_find_next_bit(a, 0, n, 2, ~0UL, 0) != 4 ||
      _find_next_bit(a, b, n, 0, 1, 0) != 0)
    return 2;
  if (_find_next_bit(a, 0, n, n - 7, 0, 1) != n - 6 ||
      _find_next_bit(0, 0, n, n, 0, 1) != n)
    return 3;
  return 42;
}

Word guest_bitmap_nth(Word clamp) {
  static const Word single[] = {2, 0, 4};
  if (__find_nth_bit(single, 2 * n + 3, 1) != 2 * n + 2 ||
      __find_nth_bit(single, 2 * n, n + 1) != 2 * n)
    return 1;
  if (__find_nth_bit(single, 7, 1) != (clamp ? 7 : n) ||
      __find_nth_bit(single, n, 1) != (clamp ? n : n + 1) ||
      __find_nth_bit(single, 2 * n, 3) != (clamp ? 2 * n : 3 * n))
    return 2;
  if (_find_first_and_bit(a, b, n) != 3 ||
      _find_next_and_bit(a, b, 2 * n, 4) != n + 1 ||
      _find_next_andnot_bit(a, b, 2 * n, 3) != n)
    return 3;
  if (__find_nth_and_bit(a, b, 2 * n, 1) != n + 1 ||
      __find_nth_andnot_bit(a, b, 2 * n, 2) != n)
    return 4;
  return 42;
}

Word guest_bitmap_edit(void) {
  static Word data[] = {5, 0, 8, ~0UL};
  static Word large[4096 / sizeof(Word) + 2];
  __bitmap_clear(0, 17, 0);
  __bitmap_set(0, ~0U, 0);
  __bitmap_set(data, n - 1, n + 3);
  if (data[0] != (5UL | (1UL << (n - 1))) || data[1] != ~0UL || data[2] != 11)
    return 1;
  __bitmap_clear(data, n + 1, n);
  if (data[1] != 1 || data[2] != 10 || data[3] != ~0UL)
    return 2;
  __bitmap_set(large, 3, 4096 * 8 - 1);
  if (large[0] != ~7UL || large[4096 / sizeof(Word) - 1] != ~0UL ||
      large[4096 / sizeof(Word)] != 3 || large[4096 / sizeof(Word) + 1])
    return 3;
  return 42;
}

Word guest_bitmap_invalid(Word *p, Word mode) {
  switch (mode) {
  case 0:
    __bitmap_set(p, 0, n + 1);
    break;
  case 1:
    __bitmap_clear((Word *)a, 0, 1);
    break;
  case 2:
    __bitmap_clear(p, 2, -1);
    break;
  case 3:
    __bitmap_set(p, ~0U, 8);
    break;
  case 4:
    __bitmap_set((Word *)(~0UL - sizeof(Word) + 1), n, 1);
    break;
  case 5:
    __bitmap_clear(p, 0, 0x7fffffff);
    break;
  case 6:
    return _find_next_and_bit(a, p, 2 * n, n);
  default:
    return 0;
  }
  return 1;
}
