/* What a call finds on the stack where every argument is a word there: words
   pushed before the call that computes the next one, for callees that take
   them away and ones that do not, through a pointer too; argument lists that
   stay in a register, go on to another routine or are read on some ways only;
   structures passed by value and reached by address; and pushes that only make
   room for a local. */
extern int printf(const char *Format, ...);
extern void exit(int);

#define NOINLINE __declspec(noinline)
#define STDCALL __stdcall
#define FASTCALL __fastcall
typedef __builtin_va_list List;

volatile int Seed = 3;
char Out[128];
int Used;

NOINLINE int one(int A) { return A * 7 + Seed; }
NOINLINE int two(int A, int B) { return A * 3 - B; }
NOINLINE int STDCALL popping(int A, int B) { return A * 5 + B; }
NOINLINE int three(int A, int B, int C) { return A * 100 + B * 10 + C; }
NOINLINE int STDCALL popping3(int A, int B, int C) {
  return A * 1000 + B * 100 + C;
}
NOINLINE int sum(int Count, ...) {
  List Rest;
  int Sum = 0;
  __builtin_va_start(Rest, Count);
  while (Count-- > 0)
    Sum = Sum * 10 + __builtin_va_arg(Rest, int);
  return Sum;
}
NOINLINE double half(double X) { return X * 0.5; }

/* Calls within the arguments of others. */
NOINLINE int known(int X) { return three(one(X), two(X, 1), one(X + 1)); }
NOINLINE int popped(int X) {
  return popping3(popping(X, 2), one(X), popping(1, X));
}
NOINLINE int open(int X) { return sum(3, one(X), two(X, 4), popping(X, X)); }
NOINLINE int mixed(int X) {
  return sum(2, sum(2, X, one(X)), X + 1) + three(sum(1, X), X, 9);
}
int (*volatile Pointer)(int, int, int) = three;
NOINLINE int pointed(int X) { return Pointer(one(X), 5, two(X, X)); }
NOINLINE int branching(int X) {
  return sum(3, X > 4 ? one(X) : two(X, 1), X, 6);
}

/* The image's own variadic routines. */
NOINLINE void put(char C) {
  if (Used < 127)
    Out[Used++] = C;
  Out[Used] = 0;
}
NOINLINE void number(int Value) {
  if (Value < 0) {
    put('-');
    Value = -Value;
  }
  if (Value > 9)
    number(Value / 10);
  put((char)('0' + Value % 10));
}
NOINLINE int say_list(const char *Format, List Rest) {
  int Count = 0;
  Used = 0;
  for (; *Format; ++Format) {
    if (*Format != '%') {
      put(*Format);
      continue;
    }
    ++Format;
    ++Count;
    if (*Format == 'd') {
      number(__builtin_va_arg(Rest, int));
    } else if (*Format == 'q') {
      long long Value = __builtin_va_arg(Rest, long long);
      number((int)(Value >> 32));
      put(':');
      number((int)Value);
    } else {
      const char *Text = __builtin_va_arg(Rest, const char *);
      while (*Text)
        put(*Text++);
    }
  }
  return Count;
}
NOINLINE int say(const char *Format, ...) {
  List Rest;
  __builtin_va_start(Rest, Format);
  return say_list(Format, Rest);
}
NOINLINE int say_to(int *Count, const char *Format, ...) {
  List Rest;
  __builtin_va_start(Rest, Format);
  *Count = say_list(Format, Rest);
  return Used;
}
NOINLINE int until(int First, ...) {
  List Rest;
  int Sum = First, Value;
  __builtin_va_start(Rest, First);
  while ((Value = __builtin_va_arg(Rest, int)) != -1)
    Sum += Value;
  return Sum;
}
NOINLINE int perhaps(int Mode, ...) {
  List Rest;
  int A = 1, B = 2;
  __builtin_va_start(Rest, Mode);
  if (Mode & 1)
    A = __builtin_va_arg(Rest, int);
  if (Mode & 2)
    B = __builtin_va_arg(Rest, int);
  return A * 100 + B;
}

/* Structures among the arguments. */
struct Two {
  int X, Y;
};
struct Six {
  int Word[6];
};
struct Six From = {{1, 2, 0, 2, 1, 1}};
NOINLINE void grow(struct Two *Place) {
  Place->X += 1;
  Place->Y += 2;
}
NOINLINE int both(struct Two Pair, int Key) {
  grow(&Pair);
  return Pair.X * 100 + Pair.Y * 10 + Key;
}
NOINLINE int second(struct Two Pair) {
  grow(&Pair);
  return Pair.Y;
}
NOINLINE int up(struct Six Value) {
  int Sum = 0;
  for (int I = 0; I < 6; ++I)
    Sum = Sum * 3 + Value.Word[I];
  return Sum;
}
NOINLINE int down(struct Six Value) {
  int Sum = 0;
  for (int I = 5; I >= 0; --I)
    Sum = Sum * 3 + Value.Word[I];
  return Sum;
}
NOINLINE int pick(int I, struct Six Value) { return Value.Word[I]; }
NOINLINE int pick_last(struct Six Value, int I) {
  return Value.Word[I - 1] * 7 + I;
}
NOINLINE int reads(const struct Six *Place) {
  return Place->Word[0] * 100 + Place->Word[3] * 10 + Place->Word[5];
}
NOINLINE int whole(struct Six Value) { return reads(&Value); }
NOINLINE int copied(int Key, struct Six Value) {
  struct Six Copy = Value;
  Copy.Word[3] += Key;
  return reads(&Copy) + Value.Word[1];
}
NOINLINE int STDCALL taken_away(struct Six Value, int I) {
  return Value.Word[I] * 10 + Value.Word[0];
}
NOINLINE int one_of(int A, int B, int C) {
  int *Place = C ? &A : &B;
  *Place += 1;
  return A * 10 + B;
}

/* Room for a local, made by a push of a register that holds no argument, and
   registers that do hold one. */
NOINLINE void fill(int *Place, int Value) { *Place = Value * 3 + 1; }
NOINLINE int peek(int *Place) { return *Place + 1; }
NOINLINE int room(int Value) {
  int Local;
  fill(&Local, Value);
  return Local + one(Value);
}
NOINLINE int rooms(int Value) {
  int A, B;
  fill(&A, Value);
  fill(&B, A);
  return two(A, B);
}
NOINLINE int turns(int Count) {
  int Sum = 0, Local;
  while (Count-- > 0) {
    fill(&Local, Count);
    Sum += Local;
  }
  return Sum;
}
NOINLINE int FASTCALL fast(int A, int B) {
  int Local;
  fill(&Local, A);
  return Local * 100 + B;
}
NOINLINE int FASTCALL hidden(int A) { return peek(&A); }
NOINLINE int FASTCALL handed(int A) { return two(A, 3); }

void mainCRTStartup(void) {
  struct Two Pair = {3, 4};
  int Count = 0;
  printf("known %d popped %d\n", known(2), popped(3));
  printf("open %d mixed %d\n", open(4), mixed(5));
  printf("pointed %d branching %d %d\n", pointed(6), branching(7),
         branching(1));
  printf("%f %d %g %c\n", half(2.5), one(9), 2.5, 'q');
  printf("%d", say("a%d b%s c%d", 12, "xy", -7));
  printf(" %s\n", Out);
  printf("%d", say_to(&Count, "%q %d", 0x100000002LL, 9));
  printf(" %d %s\n", Count, Out);
  printf("sum %d %d %d\n", sum(3, 1, 2, 3), sum(1, 9), sum(5, 1, 2, 3, 4, 5));
  printf("until %d %d\n", until(1, 2, 3, -1), until(7, -1));
  printf("perhaps %d %d %d %d\n", perhaps(0), perhaps(1, 7), perhaps(2, 8),
         perhaps(3, 5, 6));
  printf("both %d second %d\n", both(Pair, 5), second(Pair));
  printf("up %d down %d\n", up(From), down(From));
  printf("pick %d %d last %d %d\n", pick(1, From), pick(5, From),
         pick_last(From, 1), pick_last(From, 4));
  printf("whole %d copied %d\n", whole(From), copied(4, From));
  printf("away %d one %d %d\n", taken_away(From, 3), one_of(1, 2, 1),
         one_of(1, 2, 0));
  printf("room %d rooms %d turns %d\n", room(3), rooms(2), turns(4));
  printf("fast %d hidden %d handed %d\n", fast(5, 6), hidden(8), handed(4));
  exit(0);
}
