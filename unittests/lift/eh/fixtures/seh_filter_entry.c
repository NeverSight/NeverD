/* Filter thunks can follow the program entry even though they use a
   different function's frame. Search, cleanup and the selected handler
   observe the same four bytes. */
extern int printf(const char *Format, ...);
extern void exit(int);
int __cdecl _abnormal_termination(void);
void *__cdecl _exception_info(void);

static unsigned Seen;
static unsigned Cleaned;

__declspec(noinline) static unsigned read_word(volatile unsigned *P) {
  return *P;
}

__declspec(noinline) static int accept(void *Info, unsigned Value) {
  Seen = Value;
  return Info != 0;
}

__declspec(noinline) static void remember(unsigned Value) { Seen = Value; }

/* This filter also uses its own parent's parameters. */
__declspec(noinline) static unsigned first(volatile unsigned *P, unsigned Key) {
  unsigned Result = 0;
  __try {
    __try {
      Result = read_word(P);
    } __except (remember(Key), ++Key == 0) {
      Result = 1;
    }
  } __except (Key == 6) {
    Result = Key;
  }
  return Result;
}

__declspec(noinline) static unsigned guarded(volatile unsigned *P,
                                             volatile unsigned Key) {
  unsigned Result = 0;
  __try {
    __try {
      __try {
        Result = read_word(P);
      } __except (((volatile unsigned char *)&Key)[1] = 0xa7, 0) {
        Result = 1;
      }
    } __finally {
      if (_abnormal_termination())
        Cleaned = Key;
    }
  } __except (accept(_exception_info(), Key)) {
    Result = Key;
  }
  return Result;
}

/* The dispatcher reads just EAX. The parent returns EDX:EAX after it
   unlinks the registration record, on either path through the handler. */
typedef unsigned long long Word;

__declspec(noinline) static Word pair(volatile unsigned *P,
                                      volatile unsigned High) {
  unsigned Low = 0;
  __try {
    __try {
      Low = read_word(P);
    } __except (((volatile unsigned char *)&High)[1] = 0xee, 0) {
      Low = 1;
    }
  } __except (accept(_exception_info(), High)) {
    Low = 0x55667788;
  }
  return ((Word)High << 32) | Low;
}

int main(void) {
  unsigned Good = 17;
  unsigned Selected = first((volatile unsigned *)16, 5);
  printf("first %u %u\n", Selected, Seen);
  Seen = 0;
  unsigned First = guarded(&Good, 0x55443322);
  printf("good %u %u %u\n", First, Seen, Cleaned);
  unsigned Second = guarded((volatile unsigned *)16, 0x11223344);
  printf("caught %x %x %x\n", Second, Seen, Cleaned);
  Seen = 0;
  Word Normal = pair(&Good, 0x11223344);
  printf("plain %x %x %x\n", (unsigned)Normal, (unsigned)(Normal >> 32), Seen);
  Word Handled = pair((volatile unsigned *)16, 0x44332211);
  printf("pair %x %x %x\n", (unsigned)Handled, (unsigned)(Handled >> 32), Seen);
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
