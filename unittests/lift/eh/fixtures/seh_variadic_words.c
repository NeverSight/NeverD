/* Both calls leave the first three unnamed words in their entry registers.
   The normal path increments the last word. The handler relays it as is. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
typedef unsigned long long Word;
typedef __builtin_va_list List;

extern Word five(unsigned Unused, Word A, Word B, Word C, Word D, Word E);
extern Word one(unsigned Unused, Word A);
extern Word long_chain(unsigned Unused, Word A, Word B, Word C, Word D, Word E);
extern Word short_chain(unsigned Unused, Word A);
extern Word relay_words(unsigned Count, ...);
extern Word six(unsigned Unused, Word A, Word B, Word C, Word D, Word E,
                Word F);
extern Word split_setup(void);
extern Word split_wrap(unsigned Unused, Word A, Word B, Word C, Word D);
extern Word low_byte(unsigned Unused, Word A, Word B, Word C);
extern Word next_byte(unsigned Unused, Word A, Word B, Word C, Word D, Word E);
extern Word split_word(unsigned Unused, Word A, Word B, Word C, Word D, Word E);
extern Word outer_words(unsigned Unused, Word A, Word B, Word C, Word D,
                        Word E);
extern Word branch_words(unsigned Choose);
extern Word overwriting(unsigned Choose);
extern Word varying(unsigned Choose);
extern Word joined_word(unsigned Choose);
extern Word patch_word(unsigned Choose, Word Initial);
extern Word merge_patch(unsigned Choose, unsigned Patch);

NOINLINE Word sum(unsigned Count, List Words) {
  Word Value = 0;
  while (Count--)
    Value = 3 * Value + __builtin_va_arg(Words, Word);
  return Value;
}

NOINLINE Word collect(unsigned Count, ...) {
  List Words;
  __builtin_va_start(Words, Count);
  Word Value = sum(Count, Words);
  __builtin_va_end(Words);
  return Value;
}

NOINLINE Word adjust(unsigned Unused, Word A, Word B, Word C, Word D) {
  return collect(4, A, B, C, D + 1) + 7;
}

NOINLINE Word relay(unsigned Unused, Word A, Word B, Word C, Word D) {
  return collect(4, A, B, C, D);
}

NOINLINE Word checked(const volatile Word *Address) {
  __try {
    return adjust(0, 2, 3, 5, *Address);
  } __except (1) {
    return relay(0, 11, 13, 17, 19);
  }
}

int main(void) {
  const Word Value = 7;
  unsigned First = (unsigned)checked(&Value);
  unsigned Second = (unsigned)checked(0);
  Word Wide = five(0, 0x100000017ULL, 0x30000001dULL, 0x50000001fULL,
                   0x700000025ULL, 0xb00000029ULL);
  unsigned Short = (unsigned)one(0, 17);
  printf("%u %u %u %u\n", First, Second, (unsigned)(Wide ^ (Wide >> 32)),
         Short);
  Word Many = long_chain(0, 0x100000002ULL, 0x300000005ULL, 0x50000000bULL,
                         0x700000011ULL, 0xb0000001dULL);
  unsigned Few = (unsigned)short_chain(0, 23);
  printf("%u %u %u\n", (unsigned)Many, (unsigned)(Many >> 32), Few);
  unsigned Direct = (unsigned)relay_words(4, 2ULL, 5ULL, 11ULL, 17ULL);
  Word Deep = six(0, 0x100000003ULL, 0x300000007ULL, 0x50000000dULL,
                  0x700000013ULL, 0xb00000017ULL, 0x110000001dULL);
  printf("%u %u %u\n", Direct, (unsigned)Deep, (unsigned)(Deep >> 32));
  unsigned Prepared = (unsigned)split_setup();
  unsigned Passed = (unsigned)split_wrap(0, 2, 3, 5, 7);
  printf("%u %u\n", Prepared, Passed);
  Word Three = low_byte(0, 0x100000203ULL, 0x300040005ULL, 0x50006000bULL);
  Word More = next_byte(0, 0x100000203ULL, 0x300040005ULL, 0x50006000bULL,
                        0x700000011ULL, 0xb0000001dULL);
  printf("%u %u %u %u\n", (unsigned)Three, (unsigned)(Three >> 32),
         (unsigned)More, (unsigned)(More >> 32));
  Word Split = split_word(0, 0x100000203ULL, 0x300040005ULL, 0x50006000bULL,
                          0x700000011ULL, 0xb0000001dULL);
  printf("%u %u\n", (unsigned)Split, (unsigned)(Split >> 32));
  Word Outer = outer_words(0, 0x100000203ULL, 0x300040005ULL, 0x50006000bULL,
                           0x700000011ULL, 0xb0000001dULL);
  printf("%u %u\n", (unsigned)Outer, (unsigned)(Outer >> 32));
  Word Left = branch_words(1);
  Word Right = branch_words(0);
  printf("%u %u %u %u\n", (unsigned)Left, (unsigned)(Left >> 32),
         (unsigned)Right, (unsigned)(Right >> 32));
  Word TrueArm = overwriting(1);
  Word FalseArm = overwriting(0);
  printf("%u %u %u %u\n", (unsigned)TrueArm, (unsigned)(TrueArm >> 32),
         (unsigned)FalseArm, (unsigned)(FalseArm >> 32));
  Word Longer = varying(1);
  Word Shorter = varying(0);
  printf("%u %u %u %u\n", (unsigned)Longer, (unsigned)(Longer >> 32),
         (unsigned)Shorter, (unsigned)(Shorter >> 32));
  Word Placed = joined_word(1);
  Word Sent = joined_word(0);
  printf("%u %u %u %u\n", (unsigned)Placed, (unsigned)(Placed >> 32),
         (unsigned)Sent, (unsigned)(Sent >> 32));
  Word Changed = patch_word(1, 0x12340000001dULL);
  Word Kept = patch_word(0, 0x12340000001dULL);
  printf("%u %u %u %u\n", (unsigned)Changed, (unsigned)(Changed >> 32),
         (unsigned)Kept, (unsigned)(Kept >> 32));
  Word A = merge_patch(1, 0xa1b2);
  Word B = merge_patch(0, 0xc3d4);
  printf("%u %u %u %u\n", (unsigned)A, (unsigned)(A >> 32), (unsigned)B,
         (unsigned)(B >> 32));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
