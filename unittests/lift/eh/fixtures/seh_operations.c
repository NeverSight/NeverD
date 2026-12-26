/* Guarded operations that are several steps in C, and what follows each of
   them in the same __try. */
extern int printf(const char *Format, ...);
extern void exit(int);
unsigned long __cdecl _exception_code(void);
long _InterlockedCompareExchange(long volatile *, long, long);
long _InterlockedExchangeAdd(long volatile *, long);
void __cdecl __debugbreak(void);
#pragma intrinsic(_InterlockedCompareExchange, _InterlockedExchangeAdd,        \
                  __debugbreak)

static volatile unsigned Hash;

__declspec(noinline) unsigned mark(unsigned Value) {
  Hash = Hash * 31 + Value;
  return Hash ^ Value;
}
__declspec(noinline) void fail(int *Place) {
  Hash += 3;
  *(volatile int *)Place = 1;
}

static __forceinline void copy_bytes(unsigned char *To,
                                     const unsigned char *From,
                                     unsigned __int64 Count) {
  __asm__ volatile("rep movsb"
                   : "+D"(To), "+S"(From), "+c"(Count)
                   :
                   : "memory");
}
static __forceinline void fill_bytes(unsigned char *To, unsigned char Value,
                                     unsigned __int64 Count) {
  __asm__ volatile("rep stosb" : "+D"(To), "+c"(Count) : "a"(Value) : "memory");
}

/* A division whose quotient a store and an addition follow. */
__declspec(noinline) int store_after(int A, int B, int *Place) {
  int Result = 1;
  __try {
    Result = A / B;
    *Place = Result;
    Result += 100;
  } __except (1) {
    Result = -1;
  }
  return Result;
}
/* A remainder that calls follow. */
__declspec(noinline) int call_after(unsigned A, unsigned B, int *Place) {
  unsigned Result = 1;
  __try {
    Result = A % B;
    mark(Result);
    fail(Place);
    Result += 100;
  } __except (1) {
    Result = 77;
  }
  return (int)Result;
}
/* Only a divisor of zero is this filter's. */
__declspec(noinline) int by_zero(unsigned __int64 A, unsigned __int64 B) {
  int Result = 0;
  __try {
    Result = (int)(A / B);
  } __except (_exception_code() == 0xC0000094) {
    return -94;
  }
  return Result;
}
__declspec(noinline) int divided_in_finally(int A, int B, int *Place) {
  int Result = 0;
  __try {
    __try {
      Result = A / B;
      *Place = Result;
      Result |= 16;
    } __finally {
      Result += 1000;
      mark(Result);
    }
  } __except (1) {
    Result += 5000;
  }
  return Result;
}
__declspec(noinline) int copied(unsigned char *To, const unsigned char *From,
                                unsigned Count) {
  int Result = 0;
  __try {
    copy_bytes(To, From, Count);
    Result = 1;
    mark(To[0]);
  } __except (1) {
    Result = 2;
  }
  return Result;
}
/* A copy where the handler comes back: the runtime enters it with the
   direction flag clear. */
__declspec(noinline) int copied_behind(unsigned char *To,
                                       const unsigned char *From, int *Place) {
  int Result = 1;
  __try {
    fail(Place);
  } __except (1) {
    Result = 2;
  }
  copy_bytes(To, From, 5);
  return Result * 1000 + To[4];
}
/* Sixteen bytes at any address. */
typedef int Wide __attribute__((vector_size(16), aligned(1), may_alias));
__declspec(noinline) int summed(unsigned char *To, const unsigned char *From,
                                const unsigned char *With) {
  int Result = 0;
  __try {
    *(Wide *)To = *(const Wide *)From + *(const Wide *)With;
    Result = 1;
  } __except (1) {
    Result = 2;
  }
  return Result;
}
__declspec(noinline) int looked_at(const unsigned char *From) {
  int Result = 0;
  __try {
    (void)*(const volatile Wide *)From;
    Result = 1;
  } __except (1) {
    Result = 2;
  }
  return Result;
}
__declspec(noinline) int touched(unsigned char *Place) {
  int Result = 0;
  __try {
    *(volatile Wide *)Place = *(volatile Wide *)Place;
    Result = 1;
  } __except (1) {
    Result = 2;
  }
  return Result;
}
/* Only AL is the byte: the rest of RAX holds nothing. */
__declspec(noinline) int filled(unsigned char *To, unsigned Count) {
  int Result = 0;
  __try {
    fill_bytes(To, 7, Count);
    Result = 1;
  } __except (1) {
    Result = 2;
  }
  return Result;
}
__declspec(noinline) int swapped(long *Place, int *Out) {
  int Result = 0;
  __try {
    Result = (int)_InterlockedCompareExchange(Place, 5, 0);
    *Out = Result + 1;
    Result += 10;
  } __except (1) {
    Result = -5;
  }
  return Result;
}
__declspec(noinline) int added(long *Place, int *Out) {
  int Result = 0;
  __try {
    Result = (int)_InterlockedExchangeAdd(Place, 5);
    *Out = Result + 1;
    Result += 10;
  } __except (1) {
    Result = -6;
  }
  return Result;
}
__declspec(noinline) int stopped(int Way) {
  __try {
    if (Way == 1)
      __debugbreak();
    if (Way == 2)
      __asm__ volatile("ud2");
    mark(Way);
  } __except (_exception_code() == (Way == 1 ? 0x80000003 : 0xC000001D)) {
    return -Way;
  }
  return Way;
}

static __declspec(align(16)) unsigned char Data[256];

int main(void) {
  int *Bad = (int *)16, X = 0;
  unsigned char *BadByte = (unsigned char *)Bad;
  for (int I = 0; I < 256; ++I)
    Data[I] = (unsigned char)(I * 7);
  printf("summed %d", summed(Data + 1, Data + 35, Data + 70));
  printf(" %d %d %d", summed(BadByte, Data, Data), summed(Data, BadByte, Data),
         summed(Data, Data, BadByte));
  printf(" %d %d %d\n", Data[1], Data[9], Data[16]);
  printf("looked %d %d %d\n", looked_at(Data + 32), looked_at(Data + 33),
         looked_at(BadByte));
  printf("touched %d %d %d %d\n", touched(Data + 32), touched(Data + 33),
         touched(BadByte), Data[33]);
  printf("store %d", store_after(9, 2, &X));
  printf(" %d %d\n", store_after(9, 0, &X), store_after(9, 2, Bad));
  printf("call %d", call_after(9, 2, &X));
  printf(" %d", call_after(9, 0, &X));
  printf(" %d %08x\n", call_after(9, 2, Bad), Hash);
  printf("zero %d %d\n", by_zero(9, 2), by_zero(9, 0));
  printf("finally %d", divided_in_finally(9, 2, &X));
  printf(" %d", divided_in_finally(9, 0, &X));
  printf(" %d %08x\n", divided_in_finally(9, 2, Bad), Hash);
  printf("copied %d", copied(Data, Data + 64, 9));
  printf(" %d %d\n", copied(Data, BadByte, 9), copied(BadByte, Data, 9));
  printf("behind %d", copied_behind(Data, Data + 16, &X));
  printf(" %d\n", copied_behind(Data, Data + 32, Bad));
  printf("filled %d %d %d", filled(Data, 9), filled(BadByte, 9),
         filled(BadByte, 0));
  printf(" %d %d\n", Data[8], Data[9]);
  printf("swapped %d", swapped((long *)(Data + 32), &X));
  printf(" %d %d\n", swapped((long *)Bad, &X), swapped((long *)Data, Bad));
  printf("added %d", added((long *)(Data + 32), &X));
  printf(" %d %d\n", added((long *)Bad, &X), added((long *)Data, Bad));
  printf("stopped %d %d %d\n", stopped(0), stopped(1), stopped(2));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
