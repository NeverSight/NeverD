/* Functions whose handlers use the arguments the caller left on the stack.
 * seh_handler_arguments.s defines them as MSVC lays such code out: a handler
 * reaches an argument where it was passed, by the frame the runtime gives it.
 */
extern int printf(const char *Format, ...);
extern void exit(int);

volatile int Zero;

/* An access violation where Value is odd. */
__declspec(noinline) int risky(int Value) {
  if (Value & 1)
    *(volatile int *)(long long)Zero = 1;
  return Value * 3;
}
__declspec(noinline) void note(int Value) { printf("noted %d\n", Value); }

/* {
     __try { A = risky(A) + F; }
     __finally { if (AbnormalTermination()) note(E); }
     return A + B;
   } */
int read_by_finally(int A, int B, int C, int D, int E, int F);
/* {
     __try { return risky(A) + B; }
     __finally { if (AbnormalTermination()) note(H); }
   } */
int beyond_the_others(int A, int B, int C, int D, int E, int F, int G, int H);
/* {
     __try { E = B; A = risky(A); E = C; return A + risky(D); }
     __finally { if (AbnormalTermination()) note(E); }
   } */
int told_to_finally(int A, int B, int C, int D, int E);
/* {
     __try {
       __try { E = risky(A); }
       __finally { if (AbnormalTermination()) E += B; }
     } __except (1) {}
     return E * D;
   } */
int changed_by_finally(int A, int B, int C, int D, int E);
/* {
     __try {
       __try { risky(A); }
       __finally {
         if (AbnormalTermination())
           __try { risky(E); }
           __except (1) { E += B; }
       }
     } __except (1) {}
     return E;
   } */
int changed_in_a_nested_try(int A, int B, int C, int D, int E);
/* {
     int Sum = 0;
     while (E-- > 0)
       __try { Sum += risky(E); }
       __except (GetExceptionCode() == G ? (F += 100, 1) : 0) { Sum += F; }
     return Sum;
   } */
int changed_by_filter(int A, int B, int C, int D, int E, int F, int G);

int main(void) {
  printf("read %d\n", read_by_finally(2, 3, 4, 5, 60, 7));
  __try {
    printf("read %d\n", read_by_finally(3, 3, 4, 5, 61, 7));
  } __except (1) {
    printf("read, stopped\n");
  }
  printf("beyond %d\n", beyond_the_others(2, 3, 4, 5, 6, 7, 8, 9));
  __try {
    printf("beyond %d\n", beyond_the_others(3, 3, 4, 5, 6, 7, 8, 90));
  } __except (1) {
    printf("beyond, stopped\n");
  }
  printf("told %d\n", told_to_finally(2, 30, 40, 6, 50));
  __try {
    printf("told %d\n", told_to_finally(3, 30, 40, 6, 50));
  } __except (1) {
    printf("told, stopped\n");
  }
  __try {
    printf("told %d\n", told_to_finally(2, 30, 40, 7, 50));
  } __except (1) {
    printf("told, stopped later\n");
  }
  printf("finally %d\n", changed_by_finally(2, 3, 4, 5, 6));
  printf("finally %d\n", changed_by_finally(3, 30, 4, 5, 6));
  printf("nested %d\n", changed_in_a_nested_try(3, 30, 4, 5, 7));
  printf("filter %d\n", changed_by_filter(1, 2, 3, 4, 4, 6, (int)0xC0000005));
  __try {
    printf("filter %d\n", changed_by_filter(1, 2, 3, 4, 4, 6, 7));
  } __except (1) {
    printf("filter, passed on\n");
  }
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
