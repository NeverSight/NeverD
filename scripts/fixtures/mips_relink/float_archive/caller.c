typedef union {
  double number;
  __UINT64_TYPE__ bits;
} Word;

extern volatile int pick_second;
extern double SELECT(double, double);

// Each half differs so a lost or swapped high or low word changes the result.
static volatile Word first = {.bits = 0x400a123489abcdefULL};
static volatile Word second = {.bits = 0xc02489ab10234567ULL};

__attribute__((noinline)) int VERIFY(int which) {
  pick_second = which;
  Word result = {.number = SELECT(first.number, second.number)};
  if (result.bits == first.bits)
    return 41;
  if (result.bits == second.bits)
    return 73;
  return 113;
}
