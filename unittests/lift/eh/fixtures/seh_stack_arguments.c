/* Functions with scopes that take arguments on the stack. */
extern int printf(const char *Format, ...);
extern void exit(int);

volatile int Zero, Faulting;

/* An access violation where Value is odd. */
__declspec(noinline) int risky(int Value) {
  if (Value & 1)
    *(volatile int *)(long long)Zero = 1;
  return Value * 3;
}
__declspec(noinline) void advance(int *Value) {
  *Value += 7;
  if (Faulting)
    *(volatile int *)(long long)Zero = 1;
}

/* The handler goes on in the loop, and the arguments are read behind it. */
__declspec(noinline) int after_a_loop(int A, int B, int C, int D, int E, int *F,
                                      int G) {
  int Sum = A;
  for (int I = 0; I < B; ++I) {
    __try {
      Sum += risky(I + C);
    } __except (1) {
      Sum += 100;
    }
  }
  *F = Sum + E;
  return Sum * D + G;
}
/* The loop reads one of them and counts the other down in its place. */
__declspec(noinline) int in_the_loop(int A, int B, int C, int D, int E, int F) {
  int Sum = 0;
  while (E-- > 0) {
    __try {
      Sum += risky(A + E) + F;
    } __except (1) {
      Sum -= F;
      continue;
    }
    Sum += B;
  }
  return Sum + C + D + E;
}
/* A callee changes one through its address before it faults. */
__declspec(noinline) int by_address(int A, int B, int C, int D, int E, int F) {
  __try {
    advance(&E);
    printf("inside %d\n", E);
  } __except (1) {
    E += 1000;
  }
  return A + B + C + D + E + F;
}

int main(void) {
  int Out = 0;
  printf("after a loop %d", after_a_loop(1, 5, 2, 3, 40, &Out, 7));
  printf(" %d\n", Out);
  printf("in the loop %d\n", in_the_loop(2, 3, 4, 5, 6, 7));
  for (Faulting = 0; Faulting < 2; ++Faulting)
    printf("by address %d\n", by_address(1, 2, 3, 4, 5, 6));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
