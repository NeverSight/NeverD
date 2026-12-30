//===- linux_rseq.c - Guest rseq area lifecycle and migration ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "linux_syscall.h"

#if defined(__x86_64__)
enum {
  Rseq = 334,
  SetAffinity = 203,
  Map = 9,
  Protect = 10,
  Unmap = 11,
  Exit = 60
};
#else
enum {
  Rseq = 293,
  SetAffinity = 122,
  Map = 222,
  Protect = 226,
  Unmap = 215,
  Exit = 93
};
#endif

enum { Signature = 0x52692137, Canary = 0x57abfd31 };
struct Area {
  unsigned Start, CPU;
  U CS;
  unsigned Flags, Node, CID, Padding;
  U Tail[4];
} __attribute__((aligned(32)));
_Static_assert(__builtin_offsetof(struct Area, Node) == 20, "node_id");
_Static_assert(__builtin_offsetof(struct Area, Tail) == 32, "tail");

static void seed(volatile struct Area *A, U CS) {
  A->Start = A->CPU = A->Flags = A->Node = A->CID = A->Padding = Canary;
  A->CS = CS;
  for (unsigned I = 0; I < 4; ++I)
    A->Tail[I] = Canary;
}

static int check(volatile struct Area *A, int ABI, unsigned CPU, unsigned Node,
                 unsigned CID) {
  if (A->Start != (CPU == ~0U ? 0 : CPU) || A->CPU != CPU || A->CS ||
      A->Flags != (ABI == 2 ? 0 : Canary) || A->Padding != Canary ||
      A->Node != (ABI ? Node : Canary) || A->CID != (ABI ? CID : Canary))
    return 1;
  for (unsigned I = 0; I < 4; ++I)
    if (A->Tail[I] != Canary)
      return 1;
  return 0;
}

static long issue(U Route, U Address, U Length, U Flags, U Sig) {
  return checkedCall(Route, Rseq, Address, Length, Flags, Sig, 0, 0);
}

static long migrate(U Route, U Task) {
  U Mask = 0x80;
  return checkedCall(Route, SetAffinity, Task, 1, (U)&Mask, 0, 0, 0);
}

static U protected_area(U Route, U Mode) {
  U P = call6(Map, 0, 65536, 3, 0x22, ~0UL, 0);
  if (P >= (U)-4095)
    return 31;
  volatile struct Area *A = (volatile struct Area *)P;
  seed(A, Mode == 'c' ? 1 : 0);
  if (Mode == 'f' && issue(Route, P, 32, 0, Signature))
    return 32;
  if (call6(Protect, P, 65536, 1, 0, 0, 0))
    return 33;
  if (Mode == 'w')
    return issue(Route, P, 32, 0, Signature);
  if (issue(Route, P, 32, Mode == 'f', Signature) != -14)
    return 34;
  if (call6(Protect, P, 65536, 3, 0, 0, 0))
    return 35;
  if (Mode == 'c') {
    if (A->CS != 1 || issue(Route, P, 32, 0, Signature))
      return 36;
  } else if (issue(Route, P, 32, 0, Signature) != -16)
    return 37;
  if (issue(Route, P, 32, 1, Signature) || call6(Unmap, P, 65536, 0, 0, 0, 0))
    return 38;
  return 0;
}

static U v2(U Route) {
  volatile struct Area Areas[2] __attribute__((aligned(64)));
  volatile struct Area *A = &Areas[0];
  U P = (U)A;
  seed(A, 1);
  // Registration of the longer area needs the next power-of-two alignment.
  if (issue(Route, P + 32, 33, 0, Signature) != -22 ||
      issue(Route, P, 32, 4, Signature) != -22 ||
      issue(Route, P, 33, 2, Signature) || check(A, 2, 70, 5, 1))
    return 11;
  if (issue(Route, P, 33, 2, Signature) != -16 ||
      issue(Route, P, 33, 3, Signature) != -22 || migrate(Route, 0) ||
      check(A, 2, 7, 2, 3))
    return 12;
  if (issue(Route, P, 33, 1, Signature) || check(A, 2, ~0U, 0, 0))
    return 13;
  // The original size only needs 32-byte alignment.
  if (issue(Route, P + 32, 32, 0, Signature) ||
      issue(Route, P + 32, 32, 1, Signature))
    return 14;
  return 0;
}

U rseq_probe(U Route, U Mode) {
#ifdef __ANDROID__
  extern U getauxval(U);
  if ((Mode == 'e' && (getauxval(27) != 28 || getauxval(28) != 32)) ||
      (Mode == 'v' && (getauxval(27) != 33 || getauxval(28) != 64)))
    return 39;
#endif
  if (Mode == 'v')
    return v2(Route);
  if (Mode == 'n')
    return issue(Route, 1, 0, ~0UL, 0) != -38;
  if (Mode == 'f' || Mode == 'w' || Mode == 'c')
    return protected_area(Route, Mode);
  volatile struct Area A;
  U P = (U)&A;
  const int Extended = Mode != 'l';
  const U Length = Extended ? 33 : 32;
  seed(&A, Mode == 'z' ? 0 : 1);
  if (Mode == 'd')
    return issue(Route, P, 32, 0, Signature);
  if (issue(Route, P, 32, 1, Signature) != -22 ||
      issue(Route, P, 32, 2, Signature) != -22 ||
      issue(Route, P + 1, 32, 0, Signature) != -22 ||
      issue(Route, P, 31, 0, Signature) != -22 ||
      issue(Route, ~31UL, 32, 0, Signature) != -14 ||
      (Mode != 'z' && issue(Route, 0, 32, 0, Signature) != -14))
    return 1;
  if (!Extended && issue(Route, P, 33, 0, Signature) != -22)
    return 2;
  if (issue(Route, P, 0x3322110000000000UL | Length, 0x123400000000UL,
            0xfedcba9800000000UL | Signature) ||
      check(&A, Extended, 70, 5, 1))
    return 3;
  if (issue(Route, P, Length, 0, Signature) != -16 ||
      issue(Route, P, Length, 0, Signature + 1) != -1 ||
      issue(Route, P, Length, 1, Signature + 1) != -1 ||
      issue(Route, P, Length, 3, Signature + 1) != -22 ||
      issue(Route, P, Length + 1, 1, Signature + 1) != -22 ||
      issue(Route, P + 32, Length, 0, Signature) != -22 ||
      issue(Route, P + 32, Length, 1, Signature) != -22 ||
      check(&A, Extended, 70, 5, 1))
    return 4;
  if (Mode == 'a')
    A.CS = 1;
  if (migrate(Route, 0) || check(&A, Extended, 7, 2, 3))
    return 5;
  if (issue(Route, P, Length, 1, Signature) || check(&A, Extended, ~0U, 0, 0) ||
      issue(Route, P, Length, 1, Signature) != -22)
    return 6;
  // The original size remains valid on extended kernels.
  if (issue(Route, P, 32, 0, 0) || check(&A, Extended, 7, 2, 3) ||
      issue(Route, P, 32, 1, 0) || check(&A, Extended, ~0U, 0, 0))
    return 7;
  return 0;
}

#ifdef __ANDROID__
extern int pthread_create(U *, const void *, void *(*)(void *), void *);
extern int pthread_join(U, void **);
static volatile struct Area Parent;

static void *worker(void *Arg) {
  U Route = (U)Arg;
  volatile struct Area Child;
  seed(&Child, 0);
  if (issue(Route, (U)&Parent, 32, 1, Signature) != -22 ||
      issue(Route, (U)&Child, 32, 0, Signature) || check(&Child, 1, 70, 5, 1))
    return (void *)1;
  if (migrate(Route, 1000) || check(&Child, 1, 70, 5, 1) ||
      check(&Parent, 1, 70, 5, 1))
    return (void *)2;
  if (issue(Route, (U)&Child, 32, 1, Signature) || check(&Child, 1, ~0U, 0, 0))
    return (void *)3;
  return (void *)42;
}

U rseq_workers(U Route) {
  U Thread;
  void *Result;
  seed(&Parent, 0);
  if (issue(Route, (U)&Parent, 32, 0, Signature) ||
      pthread_create(&Thread, 0, worker, (void *)Route) ||
      pthread_join(Thread, &Result) || (U)Result != 42)
    return 1;
  if (check(&Parent, 1, 7, 2, 3) ||
      issue(Route, (U)&Parent, 32, 1, Signature) ||
      check(&Parent, 1, ~0U, 0, 0))
    return 2;
  return 0;
}
#else
void process_main(U *Stack) {
  U Mode = Stack[0] > 1 ? *(char *)Stack[2] : 0;
  U *P = Stack + Stack[0] + 2;
  while (*P++)
    ;
  U Size = 0, Alignment = 0;
  for (; P[0]; P += 2) {
    if (P[0] == 27)
      Size = P[1];
    if (P[0] == 28)
      Alignment = P[1];
  }
  if (((Mode == 'l' || Mode == 'n') && (Size || Alignment)) ||
      (Mode == 'e' && (Size != 28 || Alignment != 32)) ||
      (Mode == 'v' && (Size != 33 || Alignment != 64)))
    call6(Exit, 39, 0, 0, 0, 0, 0);
  call6(Exit, rseq_probe(0, Mode), 0, 0, 0, 0, 0);
  __builtin_trap();
}
#endif
