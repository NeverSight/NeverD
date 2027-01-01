/* After the callback a wrapper can save or adjust its result. A direct
   read of a global must see the value written during that call. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
typedef unsigned long long Word;
typedef Word (*Routine)(Word, Word, Word, Word);
typedef unsigned (*Action)(unsigned, unsigned, unsigned, unsigned);

volatile Word Saved;
volatile unsigned SavedLow;

NOINLINE Word combine(Word A, Word B, Word C, Word D) {
  return 27 * A + 9 * B + 3 * C + D;
}

NOINLINE unsigned mix(unsigned A, unsigned B, unsigned C, unsigned D) {
  return A + 2 * B + 4 * C + 8 * D;
}

NOINLINE Word publish(Word A, Word B, Word C, Word D, Routine Fn) {
  Word Result = Fn(A, B, C, D);
  Saved = Result;
  return Result + 5;
}

NOINLINE Word report(Word A, Word B, Word C, Word D, Routine Fn) {
  Word Result = Fn(A, B, C, D);
  if (Result >> 63)
    return Result;
  Saved = Result;
  return Result - 7;
}

NOINLINE Word record(Word Value) {
  Saved = Value;
  return Value + 0x100000001ULL;
}

NOINLINE Word deliver(Word A, Word B, Word C, Word D, Routine Fn) {
  return record(Fn(A, B, C, D)) + 9;
}

NOINLINE Word change(Word A, Word B, Word C, Word D) {
  Saved = A + D;
  return 11 * B + 3 * C;
}

NOINLINE Word total(Word A, Word B, Word C, Word D, Routine Fn) {
  Word Value = Fn(A, B, C, D);
  return Value + Saved;
}

NOINLINE Word credit(Word A, Word B, Word C, Word D, Routine Fn) {
  Word Value = Fn(A, B, C, D);
  if (Value >> 63)
    return Value;
  return Value + Saved;
}

NOINLINE Word through(Word A, Word B, Word C, Word D, Routine Fn,
                      const volatile Word *Address) {
  Word Value = Fn(A, B, C, D);
  return Value + *Address;
}

NOINLINE Word send(Word A, Word B, Word C, Word D, Routine Fn,
                   volatile Word *Out) {
  Word Value = Fn(A, B, C, D);
  *Out = Value;
  return Value + 1;
}

NOINLINE Word checked_sum(Word A, Word B, Word C, Word D, Routine Fn,
                          const volatile Word *Address) {
  Word Value = Fn(A, B, C, D);
  if (Value >> 63)
    return Value;
  return Value + *Address;
}

NOINLINE Word checked_send(Word A, Word B, Word C, Word D, Routine Fn,
                           volatile Word *Out) {
  Word Value = Fn(A, B, C, D);
  if (!(Value >> 63))
    *Out = Value;
  return Value;
}

NOINLINE Word add_next(Word A, Word B, Word C, Word D, Routine Fn,
                       const volatile Word *In) {
  Word Result = Fn(A, B, C, D);
  return Result + In[1];
}

NOINLINE Word set_next(Word A, Word B, Word C, Word D, volatile Word *Out,
                       Routine Fn) {
  Word Result = Fn(A, B, C, D);
  if (!(Result >> 63))
    Out[1] = Result;
  return Result;
}

static volatile Word Fields[2] = {12, 0x500000003ULL};

NOINLINE unsigned write_low(unsigned A, unsigned B, unsigned C, unsigned D,
                            Action Fn, volatile unsigned *Out) {
  unsigned Result = Fn(A, B, C, D);
  *Out = Result;
  return Result + 1;
}

NOINLINE unsigned read_low(unsigned A, unsigned B, unsigned C, unsigned D,
                           Action Fn, const volatile unsigned *In) {
  unsigned Result = Fn(A, B, C, D);
  return Result + *In;
}

static volatile unsigned Pieces[2] = {17, 0x12345678};

NOINLINE Word accumulate(Word A, Word B, Word C, Word D, Routine Fn,
                         volatile Word *Out) {
  Word Result = Fn(A, B, C, D);
  *Out += Result;
  return Result + 9;
}

NOINLINE Word subtract_next(Word A, Word B, Word C, Word D, Routine Fn,
                            volatile Word *Out) {
  Word Result = Fn(A, B, C, D);
  Out[1] -= Result;
  return Result - 7;
}

NOINLINE unsigned difference(unsigned A, unsigned B, unsigned C, unsigned D,
                             Action Fn) {
  unsigned Value = Fn(A, B, C, D);
  return Value - SavedLow;
}

NOINLINE unsigned keep(unsigned A, unsigned B, unsigned C, unsigned D,
                       Action Fn) {
  unsigned Result = Fn(A, B, C, D);
  SavedLow = Result;
  return Result;
}

NOINLINE Word guarded(const volatile Word *Value) {
  __try {
    return publish(*Value, 0x200000002ULL, 0x300000003ULL, 0x500000005ULL,
                   combine);
  } __except (1) {
    return publish(7, 11, 13, 17, combine);
  }
}

int main(void) {
  const Word Value = 0x100000001ULL;
  Word Normal = guarded(&Value);
  Word Copy = Saved;
  Word Caught = guarded(0);
  unsigned Low = keep(2, 3, 5, 7, mix);
  printf("%u %u %u %u %u %u %u %u\n", (unsigned)Normal,
         (unsigned)(Normal >> 32), (unsigned)Copy, (unsigned)(Copy >> 32),
         (unsigned)Caught, (unsigned)Saved, Low, SavedLow);
  Word Adjusted = report(3, 2, 3, 4, combine);
  Word Unchanged = report(0x8000000000000001ULL, 2, 3, 4, combine);
  printf("%u %u %u %u\n", (unsigned)Adjusted, (unsigned)Unchanged,
         (unsigned)(Unchanged >> 32), (unsigned)Saved);
  Word Sent = deliver(0x100000003ULL, 0x300000005ULL, 0x500000007ULL,
                      0x70000000bULL, combine);
  printf("%u %u %u %u\n", (unsigned)Sent, (unsigned)(Sent >> 32),
         (unsigned)Saved, (unsigned)(Saved >> 32));
  Word Sum = total(0x10000000bULL, 0x300000007ULL, 0x500000005ULL,
                   0x700000003ULL, change);
  unsigned Delta = difference(11, 7, 5, 9, mix);
  printf("%u %u %u %u %u\n", (unsigned)Sum, (unsigned)(Sum >> 32),
         (unsigned)Saved, (unsigned)(Saved >> 32), Delta);
  Word Added = credit(0x20000000dULL, 0x300000007ULL, 0x50000000bULL,
                      0x700000011ULL, change);
  Word Skipped = credit(11, 0x8000000000000007ULL, 5, 3, change);
  printf("%u %u %u %u %u\n", (unsigned)Added, (unsigned)(Added >> 32),
         (unsigned)Skipped, (unsigned)(Skipped >> 32), (unsigned)Saved);
  Word FromGlobal = through(0x20000000dULL, 0x300000007ULL, 0x50000000bULL,
                            0x700000011ULL, change, &Saved);
  const Word Local = 0xb0000001dULL;
  Word FromStack = through(11, 7, 5, 3, change, &Local);
  printf("%u %u %u %u %u\n", (unsigned)FromGlobal, (unsigned)(FromGlobal >> 32),
         (unsigned)FromStack, (unsigned)(FromStack >> 32), (unsigned)Saved);
  Word SentBack = send(13, 0x300000007ULL, 0x50000000bULL, 17, change, &Saved);
  Word Written = Saved;
  volatile Word Slot = 0;
  Word AlsoSent = send(11, 7, 5, 3, change, &Slot);
  printf("%u %u %u %u %u %u %u\n", (unsigned)SentBack,
         (unsigned)(SentBack >> 32), (unsigned)Written,
         (unsigned)(Written >> 32), (unsigned)AlsoSent, (unsigned)Slot,
         (unsigned)Saved);
  Word Combined = checked_sum(0x500000007ULL, 0x40000000dULL, 0x100000011ULL,
                              0x700000013ULL, change, &Saved);
  Word Alone = checked_sum(12, 0x8000000000000009ULL, 1, 5, change, 0);
  printf("%u %u %u %u %u\n", (unsigned)Combined, (unsigned)(Combined >> 32),
         (unsigned)Alone, (unsigned)(Alone >> 32), (unsigned)Saved);
  Word Reported =
      checked_send(13, 0x200000007ULL, 0x90000000bULL, 17, change, &Saved);
  Word Stored = Saved;
  Word Ignored = checked_send(12, 0x8000000000000005ULL, 2, 7, change, 0);
  printf("%u %u %u %u %u %u %u\n", (unsigned)Reported,
         (unsigned)(Reported >> 32), (unsigned)Stored, (unsigned)(Stored >> 32),
         (unsigned)Ignored, (unsigned)(Ignored >> 32), (unsigned)Saved);
  Word Read = add_next(0x30000000dULL, 0x200000007ULL, 0x90000000bULL,
                       0x100000011ULL, change, Fields);
  printf("%u %u %u %u\n", (unsigned)Read, (unsigned)(Read >> 32),
         (unsigned)Saved, (unsigned)(Saved >> 32));
  Word StoredNext = set_next(0x600000005ULL, 0x100000007ULL, 0x30000000bULL,
                             0x200000009ULL, Fields, change);
  Word Changed = Saved;
  Word Rejected = set_next(12, 0x8000000000000005ULL, 2, 7, 0, change);
  printf("%u %u %u %u %u %u %u %u %u %u\n", (unsigned)StoredNext,
         (unsigned)(StoredNext >> 32), (unsigned)Rejected,
         (unsigned)(Rejected >> 32), (unsigned)Fields[0], (unsigned)Fields[1],
         (unsigned)(Fields[1] >> 32), (unsigned)Changed,
         (unsigned)(Changed >> 32), (unsigned)Saved);
  unsigned Loaded = read_low(2, 3, 5, 7, mix, Pieces);
  unsigned StoredLow = write_low(2, 3, 5, 7, mix, Pieces);
  printf("narrow %u %u %u %u\n", Loaded, StoredLow, Pieces[0], Pieces[1]);
  Saved = 0x800000003ULL;
  Word Both = accumulate(0x30000000dULL, 0x200000007ULL, 0x90000000bULL,
                         0x100000011ULL, change, &Saved);
  printf("both %u %u %u %u\n", (unsigned)Both, (unsigned)(Both >> 32),
         (unsigned)Saved, (unsigned)(Saved >> 32));
  Word Less = subtract_next(0x30000000dULL, 0x200000008ULL, 0x90000000bULL,
                            0x100000011ULL, change, Fields);
  printf("less %u %u %u %u %u\n", (unsigned)Less, (unsigned)(Less >> 32),
         (unsigned)Fields[0], (unsigned)Fields[1], (unsigned)(Fields[1] >> 32));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
