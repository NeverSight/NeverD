/* Functions that allocate a computed number of bytes on the stack. Their
   frame register stays where the prologue put it, and the filters and
   termination handlers take the frame it names, wherever the stack pointer
   stands when the exception strikes. */
extern int printf(const char *Format, ...);
extern void exit(int);
unsigned long __cdecl _exception_code(void);
void *__cdecl _alloca(unsigned long long Size);

/* An access violation where Value is odd. */
__declspec(noinline) unsigned risky(unsigned Value) {
  if (Value & 1)
    return *(volatile unsigned *)(unsigned long long)(Value & 7);
  return Value * 3;
}
__declspec(noinline) int choose(unsigned Code, unsigned Key) {
  printf("  choose %08x %u\n", Code, Key);
  return Key % 3 != 1;
}
__declspec(noinline) int look(unsigned Code, unsigned *Key) {
  printf("  look %08x %u\n", Code, *Key);
  *Key += 5;
  return 1;
}
__declspec(noinline) void fill(unsigned char *Room, unsigned Size,
                               unsigned Seed) {
  for (unsigned I = 0; I < Size; ++I)
    Room[I] = (unsigned char)(Seed + I * 7);
}
__declspec(noinline) unsigned sum(const unsigned char *Room, unsigned Size) {
  unsigned Total = 0;
  for (unsigned I = 0; I < Size; ++I)
    Total = Total * 31 + Room[I];
  return Total;
}

__declspec(noinline) unsigned the_filter_reads_a_local(unsigned A,
                                                       unsigned Size) {
  unsigned Key = A * 5 + Size, Result = 1;
  unsigned char *Room = (unsigned char *)_alloca(Size);
  fill(Room, Size, A);
  __try {
    Result = risky(A) + sum(Room, Size);
  } __except (choose(_exception_code(), Key)) {
    Result = 100 + sum(Room, Size);
  }
  return Result;
}
__declspec(noinline) unsigned the_filter_is_given_an_address(unsigned A,
                                                             unsigned Size) {
  unsigned Key = A + 3, Result = 0;
  unsigned char *Room = (unsigned char *)_alloca(Size);
  fill(Room, Size, A + 1);
  __try {
    Result = risky(A | 1);
  } __except (look(_exception_code(), &Key)) {
    Result = Key * 2;
  }
  return Result + sum(Room, Size) + Key;
}
__declspec(noinline) unsigned a_finally_reads_and_writes(unsigned A,
                                                         unsigned Size) {
  volatile unsigned Count = A;
  unsigned Result = 0;
  unsigned char *Room = (unsigned char *)_alloca(Size);
  fill(Room, Size, A + 2);
  __try {
    __try {
      Result = risky(A) + sum(Room, Size);
    } __finally {
      Count += 10 + Room[0];
      printf("  finally %u\n", Count);
    }
  } __except (1) {
    Result = Count + 1000;
  }
  return Result + Count;
}
__declspec(noinline) unsigned an_allocation_between_two_scopes(unsigned A,
                                                               unsigned Size) {
  unsigned Key = A * 3, Result = 0;
  unsigned char *Room;
  __try {
    Result = risky(A);
  } __except (choose(_exception_code(), Key + 2)) {
    Result = 7;
  }
  Room = (unsigned char *)_alloca(Size);
  fill(Room, Size, Result);
  __try {
    Result += risky(A | 1) + Room[Size - 1];
  } __except (choose(_exception_code(), Key + Room[0])) {
    Result += 9 + sum(Room, Size);
  }
  return Result;
}

static unsigned call(int Which, unsigned A, unsigned Size) {
  switch (Which) {
  case 0:
    return the_filter_reads_a_local(A, Size);
  case 1:
    return the_filter_is_given_an_address(A, Size);
  case 2:
    return a_finally_reads_and_writes(A, Size);
  default:
    return an_allocation_between_two_scopes(A, Size);
  }
}

int main(void) {
  for (int Which = 0; Which < 4; ++Which)
    for (unsigned A = 0; A < 4; ++A)
      for (unsigned Size = 24; Size < 4500; Size += 2200) {
        unsigned Result;
        printf("%d %u %u\n", Which, A, Size);
        __try {
          Result = call(Which, A, Size);
        } __except (1) {
          Result = 999;
        }
        printf("  = %u\n", Result);
      }
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
