/* What a caller keeps over a callee whose handler takes a fault. A rebuild
   may expand each callee in its caller. */
extern int printf(const char *Format, ...);
extern void exit(int);

static volatile unsigned Hash;

__declspec(noinline) unsigned mark(unsigned Value) {
  Hash = Hash * 31 + Value;
  return Hash ^ Value;
}
__declspec(noinline) int probe(const int *Place) {
  __try {
    (void)*(volatile const int *)Place;
    return 1;
  } __except (1) {
    return 0;
  }
}
__declspec(noinline) int fetch(const int *Place, int Otherwise) {
  volatile int Kept = Otherwise;
  __try {
    return *Place;
  } __except (1) {
    return Kept;
  }
}

__declspec(noinline) unsigned keeps_words(const int *First, const int *Second,
                                          unsigned A, unsigned B) {
  unsigned X = A * 7 + B, Y = mark(A), Z = X ^ (B << 3);
  int U = probe(First), V = fetch(Second, (int)(X + 1)), W = probe(Second);
  return X + Y * 3 + Z * 5 + (unsigned)(U * 100 + V + W * 10000);
}
__declspec(noinline) double keeps_doubles(const int *First, const int *Second,
                                          double A, double B) {
  double X = A * 1.5 + B, Y = A - B * 0.25;
  int U = probe(First), V = fetch(Second, 9);
  return X * 2.0 + Y + U * 100 + V;
}
/* The address of a table is a value a compiler keeps too. */
static int Table[16];
__declspec(noinline) int keeps_an_address(const int *Place, int At) {
  int Sum = Table[At & 15];
  Sum = Sum * 10 + fetch(Place, Table[(At + 1) & 15]);
  return Sum * 10 + Table[(At + 2) & 15];
}
__declspec(noinline) int in_a_loop(const int *const *Places, int Count) {
  int Sum = 0;
  for (int At = 0; At < Count; ++At)
    Sum = Sum * 3 + probe(Places[At]) + Table[At & 15];
  return Sum;
}

static const int Constant = 77;

int main(void) {
  const int *Bad = (const int *)24;
  const int *Places[4] = {&Constant, Bad, &Constant, Bad};
  for (int At = 0; At < 16; ++At)
    Table[At] = At * At + 1;
  printf("words %u", keeps_words(&Constant, &Constant, 3, 4));
  printf(" %u", keeps_words(Bad, &Constant, 3, 4));
  printf(" %u\n", keeps_words(&Constant, Bad, 3, 4));
  printf("doubles %d", (int)keeps_doubles(&Constant, &Constant, 3.0, 4.0));
  printf(" %d", (int)keeps_doubles(Bad, &Constant, 3.0, 4.0));
  printf(" %d\n", (int)keeps_doubles(&Constant, Bad, 3.0, 4.0));
  printf("addresses %d", keeps_an_address(&Constant, 3));
  printf(" %d\n", keeps_an_address(Bad, 3));
  printf("loop %d\n", in_a_loop(Places, 4));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
