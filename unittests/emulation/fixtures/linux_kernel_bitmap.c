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

extern _Bool __bitmap_and(Word *, const Word *, const Word *, unsigned);
extern _Bool __bitmap_andnot(Word *, const Word *, const Word *, unsigned);
extern void __bitmap_or(Word *, const Word *, const Word *, unsigned);
extern void __bitmap_xor(Word *, const Word *, const Word *, unsigned);
extern void __bitmap_complement(Word *, const Word *, unsigned);
extern void __bitmap_replace(Word *, const Word *, const Word *, const Word *,
                             unsigned);
extern _Bool __bitmap_equal(const Word *, const Word *, unsigned);
extern _Bool __bitmap_or_equal(const Word *, const Word *, const Word *,
                               unsigned);
extern _Bool __bitmap_subset(const Word *, const Word *, unsigned);
extern _Bool __bitmap_intersects(const Word *, const Word *, unsigned);

Word guest_bitmap_logic(void) {
  static const Word left[] = {5, ~0UL}, right[] = {3, ~7UL}, low = 7;
  static Word out[] = {42, 23, 17};
  if (__bitmap_and(0, 0, 0, 0) || !__bitmap_equal(0, 0, 0) ||
      !__bitmap_subset(0, 0, 0) || __bitmap_intersects(0, 0, 0))
    return 1;
  __bitmap_replace(0, 0, 0, 0, 0);
  if (!__bitmap_and(out, left, right, n + 3) || out[0] != 1 || out[1])
    return 2;
  if (!__bitmap_andnot(out, left, right, n + 3) || out[0] != 4 || out[1] != 7)
    return 3;
  if (__bitmap_and(out, left + 1, right + 1, 3) || out[0] ||
      __bitmap_andnot(out + 1, right + 1, left + 1, 3) || out[1])
    return 4;
  __bitmap_or(out, left, right, n + 3);
  if (out[0] != 7 || out[1] != ~0UL ||
      !__bitmap_or_equal(left, right, out, n + 3))
    return 5;
  __bitmap_replace(out, left, right, out, n + 3);
  if (out[0] != 3 || out[1] != ~7UL)
    return 6;
  __bitmap_xor(out, out, left, n + 3);
  if (out[0] != 6 || out[1] != 7)
    return 7;
  __bitmap_complement(out, out, n + 3);
  if (out[0] != ~6UL || out[1] != ~7UL || out[2] != 17)
    return 8;
  if (!__bitmap_equal(left + 1, &low, 3) ||
      !__bitmap_subset(left + 1, &low, 3) ||
      __bitmap_intersects(left + 1, right + 1, 3))
    return 9;
  // The first word decides every comparison. Later pages need not exist.
  if (__bitmap_equal(left, right, ~0U) || __bitmap_subset(right, left, ~0U) ||
      !__bitmap_intersects(left, right, ~0U) ||
      __bitmap_or_equal(left, right, out, ~0U))
    return 10;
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
  case 7:
    __bitmap_or(p, a, a, n + 1);
    break;
  case 8:
    __bitmap_xor(p, p, a, n + 1);
    break;
  case 9:
    __bitmap_replace(p, p - 1, a, a, n + 1);
    break;
  case 10:
    __bitmap_complement(p, p, ~0U);
    break;
  case 11:
    return __bitmap_equal((const Word *)~0UL, a, n);
  default:
    return 0;
  }
  return 1;
}
