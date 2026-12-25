/* Tables a function reaches through the base of the image. A rebuilt image
   holds each table elsewhere, so its distance from the base is no number to
   keep. */
extern int printf(const char *Format, ...);
extern void exit(int);

const unsigned Words[16] = {3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3};
unsigned Counts[16];
unsigned char Bytes[64];
unsigned long long Wide[8];
const unsigned short Shorts[32] = {10, 20, 30, 40, 50, 60, 70, 80, 11, 21, 31,
                                   41, 51, 61, 71, 81, 12, 22, 32, 42, 52, 62,
                                   72, 82, 13, 23, 33, 43, 53, 63, 73, 83};

unsigned word_at(unsigned Index);
unsigned count_more(unsigned Index, unsigned More);
unsigned byte_at(unsigned Index);
unsigned long long mix_wide(unsigned Index, unsigned long long Bits);
unsigned short_at(unsigned Index);
unsigned sum_words(unsigned From, unsigned Count);
unsigned guarded_word(const unsigned *Where, unsigned Index);
unsigned arm_of(unsigned Case);

int main(void) {
  unsigned Total = 0;
  for (unsigned I = 0; I < 64; ++I)
    Bytes[I] = (unsigned char)(I * 7 + 1);
  for (unsigned I = 0; I < 40; ++I) {
    unsigned Step = word_at(I) + count_more(I * 3 + 1, byte_at(I * 5 + 2));
    Step +=
        (unsigned)mix_wide(I, Step * 0x9E3779B97F4A7C15ull) + short_at(I * 7);
    Step += sum_words(I, (I & 3) + 2);
    /* A null pointer faults in the guarded read. */
    Step += guarded_word(I % 5 ? &Counts[I & 15] : 0, I);
    Step += arm_of(I % 11);
    Total = Total * 31 + Step;
    if ((I & 7) == 7)
      printf("%u %u %u\n", I, Total, Counts[I & 15]);
  }
  printf("total %u\n", Total);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
