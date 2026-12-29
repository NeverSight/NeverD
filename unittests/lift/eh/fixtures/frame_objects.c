/* Objects of a stack frame that a callee reaches past the byte whose address
   it gets, and ones that only the function itself touches. */
extern int printf(const char *Format, ...);
extern void exit(int);
void *_ReturnAddress(void);
void *_AddressOfReturnAddress(void);
#pragma intrinsic(_ReturnAddress)
#pragma intrinsic(_AddressOfReturnAddress)

#define APART __declspec(noinline)
typedef unsigned long long Word;
typedef unsigned char Byte;
volatile int Zero = 0, One = 1, Five = 5;

APART void bump(int *P) { *P += One; }
APART void fill(int *P, int N) {
  for (int I = 0; I < N; ++I)
    P[I] = 7 * I + One;
}

/* The callee writes past the member whose address it gets. */
struct Run {
  int First;
  int Rest[4];
};
APART int past(int N) {
  struct Run R;
  R.First = 0;
  fill(&R.First, N);
  return R.First + R.Rest[0] * 10 + R.Rest[3];
}

/* The callee goes from a member back to its record. */
struct Link {
  struct Link *Next, *Prev;
};
struct Record {
  int Before, Tag;
  struct Link Link;
  int After;
};
APART int container(struct Link *L) {
  struct Record *R =
      (struct Record *)((char *)L - (Word) & ((struct Record *)0)->Link);
  int Value = R->Before * 100 + R->Tag * 10 + R->After;
  R->After = 9;
  return Value;
}
APART int record(int A) {
  struct Record R;
  R.Before = A;
  R.Tag = 2;
  R.After = 3;
  R.Link.Next = R.Link.Prev = &R.Link;
  int Value = container(&R.Link);
  return Value * 10 + R.After;
}

/* Only callees touch the start of the record, which lies right behind the
   words of an odd or an even number of arguments. */
struct Pair {
  long long First, Second;
};
APART void set(long long *Second) {
  struct Pair *P = (struct Pair *)((char *)Second - 8);
  P->First = 30 + One;
  P->Second += One;
}
APART int get(long long *Second) {
  struct Pair *P = (struct Pair *)((char *)Second - 8);
  return (int)(P->First * 10 + P->Second);
}
APART int five(int A, int B, int C, int D, int E) {
  return A + 2 * B + 3 * C + 4 * D + 5 * E + One;
}
APART int six(int A, int B, int C, int D, int E, int F) {
  return A + 2 * B + 3 * C + 4 * D + 5 * E + 6 * F + One;
}
APART int behind_odd(int N) {
  struct Pair P;
  P.Second = N;
  set(&P.Second);
  int R = five(N, 1, 2, 3, 4);
  return R * 1000 + get(&P.Second);
}
APART int behind_even(int N) {
  struct Pair P;
  P.Second = N;
  set(&P.Second);
  int R = six(N, 1, 2, 3, 4, 5);
  return R * 1000 + get(&P.Second);
}

/* A function that reads its own return address, and where that is. */
APART int whence(int A) {
  int Kept = A;
  fill(&Kept, 1);
  return (*(void **)_AddressOfReturnAddress() == _ReturnAddress()) + Kept * 2;
}

/* One of two objects. */
APART int choose(int C, int V) {
  int A = 1, B[3];
  B[0] = 2;
  B[1] = 3;
  B[2] = 4;
  int *P = C ? &A : &B[C + 1];
  *P = V;
  bump(&A);
  bump(&B[0]);
  return A * 1000 + B[0] * 100 + B[1] * 10 + B[2];
}
APART int swapped(int A, int B) {
  int X = A, Y = B;
  Word Wide = (Word)A << 32 | (unsigned)B;
  int *P = &X, *Q = &Y;
  for (int I = 0; I < Five; ++I) {
    bump(P);
    int *T = P;
    P = Q;
    Q = T;
  }
  bump((int *)&Wide);
  bump((int *)&Wide + 1);
  return X * 100 + Y + (int)(Wide >> 32) * 7 + (int)Wide;
}

/* Pointers that walk an array beside another, and indices: one that starts at
   one, and ones into buffers with a value between them. */
APART int walk(int N) {
  int T[6], U[5];
  fill(T, 6);
  fill(U, 5);
  int S = 0;
  for (int *P = T; P != T + 6; ++P)
    S = S * 3 + *P;
  for (int *Q = U + 4; Q >= U; --Q)
    S = S * 2 + *Q;
  return S + T[N] + U[N];
}
APART int from_one(int N) {
  int T[7], Extra = N, S = 0;
  fill(T, 7);
  for (int I = 1; I <= N; ++I)
    S += T[I - 1] * I;
  bump(&Extra);
  return S * 10 + Extra;
}
APART int buffers(int N) {
  Byte Left[13], Right[21];
  int Mid = N;
  for (int I = 0; I < 13; ++I)
    Left[I] = (Byte)(I * N);
  for (int I = 0; I < 21; ++I)
    Right[I] = (Byte)(I ^ N);
  fill(&Mid, 1);
  int S = Mid;
  for (int I = 0; I < 13; ++I)
    S = S * 7 + Left[I];
  for (int I = 0; I < 21; ++I)
    S = S * 3 + Right[I];
  return S + Left[N] - Right[N];
}

/* Whole records copied and passed. */
struct Big {
  Word V[6];
};
APART struct Big make(int A) {
  struct Big B;
  for (int I = 0; I < 6; ++I)
    B.V[I] = (Word)A * I + 3;
  return B;
}
APART Word sum(struct Big B) {
  Word S = 0;
  for (int I = 0; I < 6; ++I)
    S = S * 5 + B.V[I];
  B.V[0] = 0;
  return S;
}
APART Word records(int A) {
  struct Big X = make(A), Y = X;
  Y.V[2] += 11;
  Word S = sum(X) + sum(Y);
  bump((int *)&Y.V[5]);
  return S ^ Y.V[5];
}

/* Objects that need their alignment, and tell it. */
APART float total(const float *F, int N) {
  float S = 0;
  for (int I = 0; I < N; ++I)
    S += F[I] * (float)(I + 1);
  return S;
}
APART int aligned(int A) {
  __declspec(align(16)) float F[4];
  __declspec(align(16)) float G[4];
  for (int I = 0; I < 4; ++I) {
    F[I] = (float)(A + I);
    G[I] = F[I] * 2.0f;
  }
  return (int)(total(F, 4) + total(G, 4)) + (int)(((Word)F | (Word)G) & 15);
}

/* Arguments on the stack beside locals whose addresses go on, parameters whose
   addresses do, and the words above the last named one. */
APART int seven(int A, int B, int C, int D, int E, int *F, int *G) {
  *F += E;
  *G += *F + D;
  return A + B * 2 + C * 3 + D * 4 + E * 5;
}
APART int passes(int A) {
  int X = A, Y = A + 1;
  int R = seven(A, 2, 3, 4, 5 + Zero, &X, &Y);
  R = R * 10 + seven(R, X, Y, A, 6, &Y, &X);
  return R + X * 3 + Y;
}
APART int homes(int A, int B, int C, int D, int E, int F) {
  bump(&B);
  bump(&E);
  bump(&D);
  return A + B * 2 + C * 3 + D * 4 + E * 5 + F * 6;
}
APART int take(int N, char *List) {
  int S = 0;
  for (; N--; List += 8)
    S = S * 3 + *(int *)List;
  return S;
}
APART int many(int N, ...) {
  __builtin_va_list List;
  __builtin_va_start(List, N);
  return take(N, *(char **)&List) + N;
}

int main(void) {
  printf("past %d %d\n", past(5), past(5 + Zero));
  printf("record %d %d\n", record(4), record(1));
  printf("behind %d %d\n", behind_odd(3), behind_even(3));
  printf("whence %d\n", whence(3));
  printf("choose %d %d\n", choose(0, 8), choose(1, 9));
  printf("swapped %d\n", swapped(3, 8));
  printf("walk %d %d\n", walk(0), walk(3));
  printf("from one %d %d\n", from_one(4), from_one(7));
  printf("buffers %d %d\n", buffers(3), buffers(12));
  printf("records %llu\n", records(6));
  printf("aligned %d\n", aligned(2));
  printf("passes %d\n", passes(3));
  printf("homes %d\n", homes(1, 2, 3, 4, 5, 6));
  printf("many %d %d\n", many(3, 4, 5, 6), many(6, 1, 2, 3, 4, 5, 6));
  return 0;
}

void mainCRTStartup(void) { exit(main()); }
