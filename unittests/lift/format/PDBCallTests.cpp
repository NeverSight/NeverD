//===- PDBCallTests.cpp - How a PDB says its functions are called ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// The type a PDB gives a function says which registers and stack slots pass
// its arguments and which register returns its result, whatever the machine
// code left in others.  Each test links a small C++ library with a PDB and has
// the compiler read the text of its functions; most run on the host too, one
// text at a time with C that stands for the rest of the program.
//
//===----------------------------------------------------------------------===//

#include "PDBViewFixture.h"
#include "gtest/gtest.h"

#include <algorithm>
#include <cstring>
#include <regex>
#include <string>

using namespace neverd::pdb_view_test;

namespace {
class PDBCallTest : public PDBViewTest {};
} // namespace

TEST_F(PDBCallTest, AConstructorsResultIsItsObject) {
  // C++ declares a constructor without a result, but the machine's returns the
  // object, which Microsoft's compiler goes on with.  The object stands for the
  // result also after a join with another one, and after the memory its address
  // came from holds another.  Each function runs on the host as its view alone
  // gives it.
  const std::string Common = R"(
struct Item {
  int A, B;
  Item(int X);
};
extern "C" __declspec(noinline) void note(int X) {
  static volatile int Last;
  Last = X;
}
__declspec(noinline) Item::Item(int X) : A(X), B(X * 2) { note(X); }
#define API extern "C" __declspec(dllexport) __attribute__((naked))
)";
  struct Machine {
    const char *Target, *Name, *Functions, *Symbol;
  };
  const Machine Machines[] = {{"x86_64-pc-windows-msvc", "x64", R"(
#define CONSTRUCT "callq \"??0Item@@QEAA@H@Z\"\n"
API Item *pick(void *M, Item *N, int C) {
  __asm__("subq $40, %rsp\n"
          "movq %rdx, %rax\n"
          "testl %r8d, %r8d\n"
          "je 1f\n"
          "movl %r8d, %edx\n" CONSTRUCT
          "1: movl $5, 4(%rax)\n"
          "addq $40, %rsp\n"
          "retq");
}
API Item *moves(void **M, int C) {
  __asm__("pushq %rbx\n"
          "subq $32, %rsp\n"
          "movq %rcx, %rbx\n"
          "movq (%rcx), %rcx\n" CONSTRUCT
          "movq $0, (%rbx)\n"
          "movl $7, 4(%rax)\n"
          "addq $32, %rsp\n"
          "popq %rbx\n"
          "retq");
}
API Item *make(void *M, int C) {
  __asm__("testq %rcx, %rcx\n"
          "je 1f\n"
          "jmp \"??0Item@@QEAA@H@Z\"\n"
          "1: xorl %eax, %eax\n"
          "retq");
}
API Item *twice(void *M, int C) {
  __asm__("subq $40, %rsp\n" CONSTRUCT
          "movl 4(%rax), %edx\n"
          "leaq 8(%rax), %rcx\n" CONSTRUCT
          "addq $40, %rsp\n"
          "retq");
}
)",
                               "??0Item@@QEAA@H@Z"},
                              {"i686-pc-windows-msvc", "x86", R"(
#define CONSTRUCT "calll \"??0Item@@QAE@H@Z\"\n"
API Item *pick(void *M, Item *N, int C) {
  __asm__("movl 8(%esp), %eax\n"
          "movl 12(%esp), %edx\n"
          "testl %edx, %edx\n"
          "je 1f\n"
          "movl 4(%esp), %ecx\n"
          "pushl %edx\n" CONSTRUCT
          "1: movl $5, 4(%eax)\n"
          "retl");
}
API Item *moves(void **M, int C) {
  __asm__("pushl %esi\n"
          "movl 8(%esp), %esi\n"
          "movl (%esi), %ecx\n"
          "pushl 12(%esp)\n" CONSTRUCT
          "movl $0, (%esi)\n"
          "movl $7, 4(%eax)\n"
          "popl %esi\n"
          "retl");
}
API Item *make(void *M, int C) {
  __asm__("movl 4(%esp), %ecx\n"
          "testl %ecx, %ecx\n"
          "je 1f\n"
          "pushl 8(%esp)\n" CONSTRUCT
          "retl\n"
          "1: xorl %eax, %eax\n"
          "retl");
}
API Item *twice(void *M, int C) {
  __asm__("movl 4(%esp), %ecx\n"
          "pushl 8(%esp)\n" CONSTRUCT
          "leal 8(%eax), %ecx\n"
          "pushl 4(%eax)\n" CONSTRUCT
          "retl");
}
)",
                               "??0Item@@QAE@H@Z"}};
  const std::string Main = R"(
typedef struct { int A, B; } Item;
void construct(Item *I, int X) __asm__(SYMBOL);
void construct(Item *I, int X) { I->A = X; I->B = X * 2; }
Item *pick(void *, Item *, int), *moves(void **, int), *make(void *, int),
    *twice(void *, int);
int main(void) {
  Item One, Other = {1, 2}, Two[2];
  void *Where = &One;
  if (pick(&One, &Other, 0) != &Other || Other.A != 1 || Other.B != 5)
    return 1;
  if (pick(&One, &Other, 3) != &One || One.A != 3 || One.B != 5)
    return 2;
  if (moves(&Where, 4) != &One || Where || One.A != 4 || One.B != 7)
    return 3;
  if (make(0, 5) || make(&One, 5) != &One || One.A != 5 || One.B != 10)
    return 4;
  if (twice(Two, 6) != &Two[1] || Two[0].B != 12 || Two[1].B != 24)
    return 5;
  return 0;
}
)";
  for (const Machine &M : Machines) {
    build(Common + M.Functions, {}, M.Target, M.Name);
    if (HasFailure())
      return;
    for (const std::string Route : Routes) {
      SCOPED_TRACE(std::string(M.Name) + Route);
      runViews({"pick", "moves", "make", "twice"}, Main, Route,
               {"-DSYMBOL=\"" + std::string(M.Symbol) + "\""});
    }
  }
}

TEST_F(PDBCallTest, AConstructorTakesWhatItsTypeStates) {
  // A constructor's second argument copies an object only where its type is
  // one: here it is a number, and so is what holds it.
  build(R"(
struct Item {
  long long A, B;
  Item(long long X);
};
__declspec(noinline) Item::Item(long long X) : A(X), B(X * 2) {}
__declspec(noinline) long long next(long long X) { return X * 7 % 5; }
extern "C" __declspec(dllexport) long long merged(long long *From) {
  long long V = From[0];
  if (From[1])
    V = next(V);
  Item I(V);
  return I.B + V;
}
extern "C" __declspec(dllexport) long long called(long long *From) {
  long long V = next(From[0]);
  Item I(V);
  From[1] = V;
  return I.B * V;
}
)");
  for (const std::string Route : Routes)
    for (const std::string Function : {"merged", "called"}) {
      SCOPED_TRACE(Function + Route);
      const std::string Text = body(view(Function, Route));
      EXPECT_NE(Text.find("Item_ctor("), std::string::npos) << Text;
      EXPECT_EQ(Text.find("Item* v"), std::string::npos) << Text;
    }
}

TEST_F(PDBCallTest, FloatArgumentsArriveAsFloats) {
  // C passes a float as a double where the callee's declaration lists no
  // parameters or ends in `...`, which the callee would read half of.  Records
  // that travel as an integer or by address, a result's room, the object of a
  // method and integers stand beside the floats here.
  build(R"(
extern "C" int _fltused = 1;
struct Vec { float X, Y; };
struct Big { float M[6]; };
struct Item {
  float S;
  int N;
  Item(Vec V, float F);
  float scale(Vec V, float F) const;
};
#define OUT extern "C" __declspec(noinline)
__declspec(noinline) Item::Item(Vec V, float F) : S(V.X * F), N((int)V.Y) {}
__declspec(noinline) float Item::scale(Vec V, float F) const {
  return S * V.Y + F * N;
}
volatile float Placed;
OUT void place(Vec V, float F, int K) { Placed = V.X * K + F; }
OUT Big make(float S, int K) {
  Big B = {{S, S * K, S + K, S - K, 1, 2}};
  return B;
}
OUT float wide(Big B, float F) { return B.M[0] * F + B.M[3]; }
OUT int four(float A, int B) { return (int)(A * 4) + B; }
OUT float three(float A, double B, int C) { return A * C + (float)B; }
extern "C" __declspec(dllexport) float use(Vec *P, Big *Q, float *F) {
  place(P[0], F[0], 7);
  Item I(P[1], 2.5f);
  *Q = make(F[1], 3);
  return I.scale(P[2], F[2]) + wide(*Q, 0.5f) + four(F[3], (int)F[0]) +
         three(F[2], F[1], 9);
}
)");
  if (HasFailure())
    return;
  const std::string Main = R"(
#include <stdint.h>
#include <string.h>
typedef struct { float X, Y; } Vec;
typedef struct { float M[6]; } Big;
typedef struct { float S; int N; } Item;
static float Placed;
static Vec vec(int64_t Bits) {
  Vec V;
  memcpy(&V, &Bits, sizeof(V));
  return V;
}
void *construct(void *, int64_t, float) __asm__("??0Item@@QEAA@UVec@@M@Z");
void *construct(void *At, int64_t V, float F) {
  Item I = {vec(V).X * F, (int)vec(V).Y};
  return memcpy(At, &I, sizeof(I));
}
float scale(void *, int64_t, float) __asm__("?scale@Item@@QEBAMUVec@@M@Z");
float scale(void *I, int64_t V, float F) {
  return ((Item *)I)->S * vec(V).Y + F * ((Item *)I)->N;
}
void place(int64_t V, float F, int K) { Placed = vec(V).X * K + F; }
void *make(void *Result, float S, int K) {
  Big B = {{S, S * K, S + K, S - K, 1, 2}};
  return memcpy(Result, &B, sizeof(B));
}
float wide(void *B, float F) { return ((Big *)B)->M[0] * F + ((Big *)B)->M[3]; }
int four(float A, int B) { return (int)(A * 4) + B; }
float three(float A, double B, int C) { return A * C + (float)B; }
float use(Vec *, Big *, float *);
int main(void) {
  Vec P[3] = {{1.5f, 2}, {3.25f, 4}, {5, 6.5f}};
  float F[4] = {2.5f, 1.25f, 0.75f, 8.5f};
  Big Q;
  const float Got = use(P, &Q, F);
  if (Placed != 1.5f * 7 + 2.5f || Q.M[1] != 3.75f || Q.M[3] != -1.75f)
    return 1;
  return Got != (3.25f * 2.5f * 6.5f + 0.75f * 4) + (1.25f * 0.5f - 1.75f) +
                    (34 + 2) + (0.75f * 9 + 1.25f)
             ? 2
             : 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"use"}, Main, Route);
    // Every callee takes a float, and says so.
    const std::string Text = view("use", Route);
    for (const char *Name : {"Item_ctor", "Item_scale", "place", "make", "wide",
                             "four", "three"}) {
      const std::string Line = declaration(Text, Name);
      EXPECT_NE(Line.find("float", Line.find('(')), std::string::npos)
          << Name << ": " << Line;
      EXPECT_EQ(Line.find("..."), std::string::npos) << Line;
    }
    // Nor does a result appear where the callee has none.
    EXPECT_NE(declaration(Text, "place").find("void place("), std::string::npos)
        << Text;
    // Integers and floats each take a place of their own, so each argument is
    // the parameter its place names.
    if (Route.empty())
      EXPECT_NE(Text.find(" three(float A, double B, int32_t C)"),
                std::string::npos)
          << Text;
  }
}

TEST_F(PDBCallTest, CallsPassWhatTheirCalleesTake) {
  // A signature says what each register and stack slot of a call holds: the
  // object of a method, the room for a result, a small record's bytes, the
  // address of a copy of any other, and of a small one too where copying it is
  // more than copying its bytes.
  build(R"(
struct Small { int A, B; };
struct Odd { char C[3]; };
struct Wide { long long V[3]; };
struct Id { int V; Id(int X) : V(X) {} };
struct Ref { int V; Ref(int X); Ref(const Ref &From); };
struct Item {
  int A, B;
  Wide get(int K) const;
  int put(Wide W, Odd O, int N);
};
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport)
volatile long long Seen;
OUT int six(int A, Small B, Odd C, Wide D, int E, Small F) {
  Seen = A;
  return A + B.B + C.C[1] + (int)D.V[2] + E * F.A;
}
OUT Wide made(Small A, int B, int C, int D, int E) {
  Seen = B;
  Wide W = {{A.A + B, C - D, E}};
  return W;
}
OUT int ids(Id A, int B) { Seen = B; return A.V * 3 + B; }
OUT int refs(Ref A, int B) { Seen = B; return A.V * 5 + B; }
__declspec(noinline) Ref::Ref(int X) : V(X) { Seen = X; }
__declspec(noinline) Ref::Ref(const Ref &From) : V(From.V + 1) { Seen = V; }
__declspec(noinline) Wide Item::get(int K) const {
  Seen = K;
  Wide W = {{A, B, K}};
  return W;
}
__declspec(noinline) int Item::put(Wide W, Odd O, int N) {
  Seen = N;
  return A = (int)W.V[0] + O.C[2] + N;
}
API int stack(Small *S, Odd *O, Wide *W) {
  return six(1, S[0], *O, *W, 5, S[1]) + 1;
}
API int room(Small *S, int N) { return (int)made(*S, N, 3, 4, 5).V[1]; }
API int object(Item *I, Wide *W, Odd *O) {
  return (int)I->get(7).V[2] + I->put(*W, *O, 9);
}
API int classes(int N, Ref *R) { return ids(Id(N + 1), 2) + refs(*R, 3); }
)");
  if (HasFailure())
    return;
  const std::string Main = R"(
#include <stdint.h>
#include <string.h>
typedef struct { int A, B; } Small;
typedef struct { char C[3]; } Odd;
typedef struct { int64_t V[3]; } Wide;
static Small small(int64_t Bits) {
  Small S;
  memcpy(&S, &Bits, sizeof(S));
  return S;
}
int six(int A, int64_t B, void *C, void *D, int E, int64_t F) {
  return A + small(B).B + ((Odd *)C)->C[1] + (int)((Wide *)D)->V[2] +
         E * small(F).A;
}
void *made(void *Result, int64_t A, int B, int C, int D, int E) {
  Wide W = {{small(A).A + B, C - D, E}};
  return memcpy(Result, &W, sizeof(W));
}
int ids(int A, int B) { return A * 3 + B; }
int refs(void *A, int B) { return *(int *)A * 5 + B; }
void *copy(void *, void *) __asm__("??0Ref@@QEAA@AEBU0@@Z");
void *copy(void *To, void *From) {
  *(int *)To = *(int *)From + 1;
  return To;
}
void *get(void *, void *, int) __asm__("?get@Item@@QEBA?AUWide@@H@Z");
void *get(void *I, void *Result, int K) {
  Wide W = {{((int *)I)[0], ((int *)I)[1], K}};
  return memcpy(Result, &W, sizeof(W));
}
int put(void *, void *, void *, int) __asm__("?put@Item@@QEAAHUWide@@UOdd@@H@Z");
int put(void *I, void *W, void *O, int N) {
  return *(int *)I = (int)((Wide *)W)->V[0] + ((Odd *)O)->C[2] + N;
}
int stack(Small *, Odd *, Wide *), room(Small *, int),
    object(int *, Wide *, Odd *), classes(int, int *);
int main(void) {
  Small S[2] = {{2, 30}, {4, 50}};
  Odd O = {{1, 7, 9}};
  Wide W = {{11, 12, 600}};
  int Item[2] = {5, 6}, Ref = 40;
  if (stack(S, &O, &W) != 1 + 30 + 7 + 600 + 5 * 4 + 1)
    return 1;
  if (room(S, 8) != -1)
    return 2;
  if (object(Item, &W, &O) != 7 + 11 + 9 + 9 || Item[0] != 29)
    return 3;
  return classes(6, &Ref) != (7 * 3 + 2) + (41 * 5 + 3) || Ref != 40 ? 4 : 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"stack", "room", "object", "classes"}, Main, Route);
  }
}

TEST_F(PDBCallTest, SharedCodeTakesWhatAllItsFunctionsTake) {
  // The linker gave two methods of the same code one address, which one of
  // the names without its decoration stands for.  The code reads what both
  // take: neither call needs the arguments only the other one has.
  build(R"(
struct Item {
  int A, B;
  int first() const;
  int firstOf(int N, int M) const;
};
__declspec(noinline) int Item::first() const { return A; }
__declspec(noinline) int Item::firstOf(int, int) const { return A; }
extern "C" __declspec(dllexport) int folded(Item *I, int N) {
  return I->first() * I[1].firstOf(N, 2);
}
)",
        {"-ffunction-sections"}, "x86_64-pc-windows-msvc", "x64",
        /*Folded=*/true);
  if (HasFailure())
    return;
  const std::string Main = R"(
int first(int *) __asm__("Item::first");
int first(int *I) { return *I; }
int folded(int *, int);
int main(void) {
  int Items[4] = {3, 0, 7, 0};
  return folded(Items, 5) != 21;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"folded"}, Main, Route);
    EXPECT_NE(declaration(view("folded", Route), "folded").find("N) {"),
              std::string::npos);
  }
}

TEST_F(PDBCallTest, SharedCodeHasTheTypesAllItsFunctionsName) {
  // The methods of the two classes are one code, shown as either.  What a call
  // of it returns is a record of neither class before the call says which, and
  // a number where one of the functions returns one.
  build(R"(
struct Fruit { int Seeds, Weight; };
struct Stone { int Grams, Edges; };
struct Basket { Fruit *Held; int Count; Fruit *at(int) const; };
struct Quarry { Stone *Held; int Count; Stone *at(int) const; };
struct Crate { Fruit A; int Rest; };
struct Block { Stone A; int Rest; };
__declspec(noinline) Fruit *Basket::at(int N) const { return Held + N; }
__declspec(noinline) Stone *Quarry::at(int N) const { return Held + N; }
__declspec(noinline) Crate packed(const Fruit *F) { return {*F, 3}; }
__declspec(noinline) Block hewn(const Stone *S) { return {*S, 3}; }
extern "C" __declspec(dllexport) int weigh(const Basket *B, const Quarry *Q) {
  Fruit *F = B->at(1);
  Stone *S = Q->at(2);
  return F->Weight * 100 + S->Grams;
}
extern "C" __declspec(dllexport) int ship(const Fruit *F, const Stone *S) {
  Crate C = packed(F);
  Block B = hewn(S);
  return C.A.Weight * 100 + B.A.Grams;
}
__declspec(noinline) Fruit *picked(Fruit *F, int N) { return F + N; }
__declspec(noinline) long long counted(long long L, int N) {
  return L + N * 8ll;
}
extern "C" __declspec(dllexport) long long tally(Fruit *F, long long L, int N) {
  Fruit *Next = picked(F, N);
  while (Next->Weight < 0)
    Next = picked(Next, 1);
  return counted(L, N) * 3 + Next->Weight;
}
struct Span { long long First, Last, Count; };
struct Area { long long Left, Right, Sum; };
__declspec(noinline) Span spanOf(const long long *P, int N) {
  return {P[0], P[N], N};
}
__declspec(noinline) Area areaOf(const long long *P, int N) {
  return {P[0], P[N], N};
}
extern "C" __declspec(dllexport) void keepSpan(Span *S, long long *P, int N) {
  *S = spanOf(P, N);
  S->Count--;
}
extern "C" __declspec(dllexport) void keepArea(Area *A, long long *P, int N) {
  *A = areaOf(P, N);
  A->Sum++;
}
)",
        {"-ffunction-sections"}, "x86_64-pc-windows-msvc", "x64",
        /*Folded=*/true);
  if (HasFailure())
    return;
  const std::string Main = R"(
struct Pair { int A, B; };
struct List { struct Pair *Held; int Count; };
struct Triple { struct Pair Of; int Rest; };
struct Pair *at_basket(struct List *, int) __asm__("Basket::at");
struct Pair *at_quarry(struct List *, int) __asm__("Quarry::at");
struct Pair *at_basket(struct List *L, int N) { return L->Held + N; }
struct Pair *at_quarry(struct List *L, int N) { return L->Held + N; }
struct Triple packed(struct Pair *P) { return (struct Triple){*P, 3}; }
struct Triple *hewn(struct Triple *T, struct Pair *P) {
  T->Of = *P;
  T->Rest = 3;
  return T;
}
struct Pair *picked(struct Pair *P, int N) { return P + N; }
long long counted(long long L, int N) { return L + N * 8; }
long long *spanOf(long long *R, long long *P, int N) {
  R[0] = P[0], R[1] = P[N], R[2] = N;
  return R;
}
long long *areaOf(long long *R, long long *P, int N) { return spanOf(R, P, N); }
int weigh(struct List *, struct List *);
long long tally(struct Pair *, long long, int);
void keepSpan(long long *, long long *, int);
void keepArea(long long *, long long *, int);
int main(void) {
  struct Pair Pairs[3] = {{1, 2}, {3, 4}, {5, 6}};
  long long Wide[2] = {8, 9}, One[3], Two[3];
  keepSpan(One, Wide, 1);
  keepArea(Two, Wide, 1);
  if (One[0] != 8 || One[1] != 9 || One[2] != 0 || Two[0] != 8 ||
      Two[1] != 9 || Two[2] != 2)
    return 3;
  struct List L = {Pairs, 3};
  if (weigh(&L, &L) != 405)
    return 1;
  Pairs[1].B = -4;
  return tally(Pairs, 5, 1) != 45;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"weigh", "tally", "keepSpan", "keepArea"}, Main, Route);
    image(Route);
    // Room for a record of one class is none for a record of the other.
    const std::string Span = body(view("keepSpan", Route)),
                      Area = body(view("keepArea", Route));
    for (const char *Wrong : {"Area", "Left", "Right", "Sum"})
      EXPECT_EQ(Span.find(Wrong), std::string::npos) << Span;
    for (const char *Wrong : {"Span", "First", "Last", "Count"})
      EXPECT_EQ(Area.find(Wrong), std::string::npos) << Area;
    for (const char *Function : {"weigh", "ship"}) {
      const std::string Text = body(view(Function, Route));
      // The members at the places read, by the names of the other class.
      for (const char *Wrong : {"Seeds", "Edges"})
        EXPECT_EQ(Text.find(Wrong), std::string::npos) << Text;
    }
  }
}

TEST_F(PDBCallTest, ACallPassesWhatFollowsTheRoomForItsResult) {
  // The room for a result is where a number says, whose address looks like no
  // object's.
  build(R"(
struct Wide { long long A, B; int C; };
struct Shop {
  int Stock;
  __declspec(noinline) Wide made(int N) const { return {Stock, N, 7}; }
};
__declspec(noinline) Wide plain(int M, int N) { return {M, N, 5}; }
inline void *operator new(decltype(sizeof(0)), void *At) noexcept { return At; }
extern "C" {
#define API __declspec(dllexport)
API void fills(const Shop *S, long long Place) {
  new (reinterpret_cast<void *>(Place + 8)) Wide(S->made(3));
}
API void lays(long long Place, int N) {
  new (reinterpret_cast<void *>(Place + 16)) Wide(plain(N, 4));
}
}
)");
  const std::string Main = R"(
typedef struct Wide { long long A, B; int C; } Wide;
Wide *made(int *, Wide *, int) __asm__("?made@Shop@@QEBA?AUWide@@H@Z");
Wide *plain(Wide *, int, int) __asm__("?plain@@YA?AUWide@@HH@Z");
Wide *made(int *Stock, Wide *Result, int N) {
  *Result = (Wide){*Stock, N, 7};
  return Result;
}
Wide *plain(Wide *Result, int M, int N) {
  *Result = (Wide){M, N, 5};
  return Result;
}
void fills(int *, long long);
void lays(long long, int);
int main(void) {
  int Stock = 6;
  long long Room[6] = {0};
  fills(&Stock, (long long)Room);
  if (Room[0] != 0 || Room[1] != 6 || Room[2] != 3 || (int)Room[3] != 7)
    return 1;
  lays((long long)Room, 8);
  return Room[1] != 6 || Room[2] != 8 || Room[3] != 4 || (int)Room[4] != 5;
}
)";
  for (const std::string Route : Routes)
    runViews({"fills", "lays"}, Main, Route);
}

TEST_F(PDBCallTest, AConstructorNamedInWordsTakesItsParameters) {
  // No symbol states what the constructor of a class local to a function
  // takes: only the PDB names it.
  build(R"(
extern "C" {
#define API __declspec(dllexport)
struct Shop { int Stock, Sold; };
API int spends(Shop *S, long long N, int K) {
  struct Local {
    Shop *Of;
    long long Step;
    int Bias;
    __declspec(noinline) Local(Shop *S, long long N, int K)
        : Of(S), Step(N * 3), Bias(K) {}
    __declspec(noinline) int left() const { return Of->Stock - Step + Bias; }
  };
  Local L(S, N + 1, K);
  return L.left();
}
API int keeps(Shop *S, long long N) {
  struct Local {
    long long Step;
    __declspec(noinline) Local(long long N) : Step(N * 3) {}
    __declspec(noinline) int left(long long M) const { return Step + M; }
  };
  Local L(S->Sold * N);
  return L.left(N);
}
}
)");
  const std::string Main = R"(
struct First { int *Of; long long Step; int Bias; };
void *first(struct First *, int *, long long, int)
    __asm__("spends::Local::Local");
int firstLeft(struct First *) __asm__("spends::Local::left");
void *second(long long *, long long) __asm__("keeps::Local::Local");
int secondLeft(long long *, long long) __asm__("keeps::Local::left");
void *first(struct First *This, int *S, long long N, int K) {
  *This = (struct First){S, N * 3, K};
  return This;
}
int firstLeft(struct First *This) {
  return *This->Of - This->Step + This->Bias;
}
void *second(long long *This, long long N) {
  *This = N * 3;
  return This;
}
int secondLeft(long long *This, long long M) { return *This + M; }
int spends(int *, long long, int);
int keeps(int *, long long);
int main(void) {
  int S[] = {100, 7};
  return spends(S, 9, 5) != 75 || keeps(S, 2) != 44;
}
)";
  for (const std::string Route : Routes)
    runViews({"spends", "keeps"}, Main, Route);
}

TEST_F(PDBCallTest, FlagsNoDeclarationListsArePassedOn) {
  // A constructor of a class with virtual bases takes whether it constructs
  // those too, and a destructor may take whether it frees its object.
  // Clang's types say neither, the records of the parameters do.
  // With no CRT, request the sized delete defined by this fixture even
  // when the compiler defaults to the unsized overload.
  build(R"(
#define API extern "C" __declspec(dllexport)
struct Ground {
  int Depth;
  __declspec(noinline) Ground(int D) : Depth(D) {}
};
struct House : virtual Ground {
  int Rooms;
  __declspec(noinline) House(int R) : Ground(R + 5), Rooms(R) {}
};
struct Tower : House {
  int Floors;
  __declspec(noinline) Tower(int R, int F)
      : Ground(F * 2), House(R), Floors(F) {}
};
struct Row : virtual Ground {
  int Sum;
  __declspec(noinline) Row(int Count, ...);
};
Row::Row(int Count, ...) : Ground(Count) {
  __builtin_va_list List;
  __builtin_va_start(List, Count);
  Sum = 0;
  while (Count--)
    Sum = Sum * 10 + __builtin_va_arg(List, int);
  __builtin_va_end(List);
}
API int counts(int R) {
  House H(R);
  return H.Rooms * 100 + H.Depth;
}
API int stacks(int R, int F) {
  Tower T(R, F);
  return T.Rooms * 10000 + T.Floors * 100 + T.Depth;
}
API int lists(int A, int B) {
  Row R(3, A, B, 7);
  return R.Sum * 10 + R.Depth;
}
extern "C" int Freed = 0;
void operator delete(void *P, decltype(sizeof(0))) noexcept {
  Freed += *(int *)((char *)P + 8);
}
struct Widget {
  int Size;
  Widget(int S) : Size(S) {}
  virtual ~Widget();
};
__declspec(noinline) Widget::~Widget() { Size += 1; }
API int keeps(int S) {
  Widget W(S);
  return Freed;
}
)",
        {"-fsized-deallocation"});
  // Each object begins with the address of the places of its virtual bases.
  const std::string Main = R"(
#include <stdarg.h>
typedef struct { const int *Bases; int Rooms, Rest[8]; } House;
void *house(House *, int, int) __asm__("??0House@@QEAA@H@Z");
void *tower(House *, int, int, int) __asm__("??0Tower@@QEAA@HH@Z");
void *row(House *, int, int, ...) __asm__("??0Row@@QEAA@HZZ");
static const int Bases[] = {0, 24};
static void ground(House *This, int Whole, int Depth) {
  if (Whole != 1)
    return;
  This->Bases = Bases;
  *(int *)((char *)This + Bases[1]) = Depth;
}
void *house(House *This, int R, int Whole) {
  static const int Own[] = {0, 16};
  if (Whole == 1) {
    This->Bases = Own;
    *(int *)((char *)This + Own[1]) = R + 5;
  }
  This->Rooms = R;
  return This;
}
void *tower(House *This, int R, int F, int Whole) {
  ground(This, Whole, F * 2);
  This->Rooms = R;
  This->Rest[0] = 0;
  *(int *)((char *)This + 16) = F;
  return This;
}
void *row(House *This, int Whole, int Count, ...) {
  static const int Own[] = {0, 16};
  if (Whole == 1) {
    This->Bases = Own;
    *(int *)((char *)This + Own[1]) = Count;
  }
  va_list List;
  va_start(List, Count);
  This->Rooms = 0;
  while (Count--)
    This->Rooms = This->Rooms * 10 + va_arg(List, int);
  va_end(List);
  return This;
}
int counts(int), stacks(int, int), lists(int, int);
int main(void) {
  if (counts(3) != 308)
    return 1;
  if (stacks(4, 9) != 40918)
    return 2;
  return lists(2, 5) != 2573;
}
)";
  const std::regex Headings[] = {
      std::regex(R"(House_ctor\(.* R, u?int32_t is_most_derived\) \{)"),
      std::regex(R"(Tower_ctor\(.* F, u?int32_t is_most_derived\) \{)"),
      std::regex(R"(Row_ctor\(.* this, u?int32_t is_most_derived, .* Count,)"),
      std::regex(R"(\(Widget\* this, u?int\d+_t should_call_delete\) \{)")};
  for (const std::string Route : Routes) {
    runViews({"counts", "stacks", "lists"}, Main, Route);
    const std::string Text = image(Route);
    for (const std::regex &Heading : Headings)
      EXPECT_TRUE(std::regex_search(Text, Heading)) << Text;
  }
}

TEST_F(PDBCallTest, AThunkIsCalledAsTheFunctionItJumpsTo) {
  // An incremental linker has every call go through a jump, which no record
  // describes.  The function it reaches says what the call passes: also what
  // that one never reads, more than its registers hold, and floats.
  build(R"(
extern "C" {
#define API __declspec(dllexport) __declspec(noinline)
#define THUNK(NAME, CODE)                                                      \
  __asm__(".globl " #NAME "\n.p2align 4\n" #NAME ": " CODE);
API int helper(int First, int Unused) { return First + 3; }
API double scale(double By, int Times, double Add) { return By * Times + Add; }
API int total(const char *Format, ...) {
  __builtin_va_list List;
  int Sum = 0;
  __builtin_va_start(List, Format);
  for (; *Format; ++Format)
    Sum += __builtin_va_arg(List, int);
  __builtin_va_end(List);
  return Sum;
}
int to_helper(int, int);
int to_thunk(int, int);
int to_total(const char *, ...);
double to_scale(double, int, double);
THUNK(to_helper, "jmp helper")
THUNK(to_thunk, "jmp to_helper")
THUNK(to_total, "jmp total")
THUNK(to_scale, "jmp scale")
API int once(int A) { return to_helper(A, 37) + 1; }
API int twice(int A) { return to_thunk(A * 2, A + 37) + 1; }
API int report(const char *Format, int A, int B) {
  return to_total(Format, A, B, 7, A + B, 5, B * 2) + 1;
}
API double grow(double A, int N, double Add) { return to_scale(A, N, Add) + A; }
int _fltused = 1;
}
)");
  const std::string Main = R"(
int to_helper(int First, int Unused) { return First * 10 + Unused; }
int to_thunk(int First, int Unused) { return First * 10 - Unused; }
double to_scale(double By, int Times, double Add) { return By * Times + Add; }
int to_total(const char *Format, ...) {
  __builtin_va_list List;
  int Sum = 0;
  __builtin_va_start(List, Format);
  for (; *Format; ++Format)
    Sum = Sum * 3 + __builtin_va_arg(List, int);
  __builtin_va_end(List);
  return Sum;
}
int once(int), twice(int), report(const char *, int, int);
double grow(double, int, double);
int main(void) {
  if (once(4) != 78 || twice(4) != 40 || grow(1.5, 4, 2.5) != 10)
    return 1;
  return report("dddddd", 2, 3) !=
         ((((2 * 3 + 3) * 3 + 7) * 3 + 5) * 3 + 5) * 3 + 7;
}
)";
  for (const char *Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"once", "twice", "report", "grow"}, Main, Route);
  }
}

TEST_F(PDBCallTest, AnArgumentNobodyReadsNeedsNoValue) {
  // A compiler that sees the callee's body leaves out the setup of an argument
  // the body never reads.  Its register holds what the last call left there,
  // or what the function was entered with where no parameter of its own
  // arrives, and no run can tell.
  build(R"(
struct Item { int A, B; };
struct Pair { short A; char B[2]; };
struct List { Pair *First, *Last, *End; };
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport)
static Pair Room[64];
OUT int adds(Item *I, int Unused, int N) { I->B += N; return I->A * N; }
OUT int reads(Item *I, int Used, int N) { I->B += N + Used; return I->A * N; }
OUT void grow(List *L, Pair *Unused, const Pair *Value) {
  long long N = L->Last - L->First;
  if (!L->First)
    L->First = Room;
  L->First[N] = *Value;
  L->Last = L->First + N + 1;
  L->End = L->First + (N + 1) * 2;
}
API int unset(void) {
  Item I = {3, 4};
  return adds(&I, 7, 5) + I.B;
}
API int after(int N) {
  Item I = {N, 4};
  int S = adds(&I, N, 5);
  S += adds(&I, S, 6);
  return S + I.B;
}
API int tails(Item *I) {
  I->A = 3;
  return adds(I, 11, 9);
}
API int passes(Item *I, int Mine, int N) { return adds(I, Mine, N) + Mine; }
API int uses(Item *I, int Mine, int N) {
  return reads(I, Mine, N) + reads(I, N, 3);
}
API int collect(const char *S, const char *E) {
  List L = {0, 0, 0};
  for (; S != E; ++S) {
    Pair X = {*S, {1, 2}};
    if (L.Last == L.End)
      grow(&L, L.Last, &X);
    else
      *L.Last++ = X;
  }
  int Sum = 0;
  for (Pair *I = L.First; I != L.Last; ++I)
    Sum = Sum * 3 + I->A;
  return Sum;
}
)");
  if (HasFailure())
    return;
  const std::string Main = R"(
#include <stdint.h>
typedef struct { int A, B; } Item;
typedef struct { short A; char B[2]; } Pair;
typedef struct { Pair *First, *Last, *End; } List;
static Pair Room[64];
int adds(Item *I, int Unused, int N) { I->B += N; return I->A * N; }
int reads(Item *I, int Used, int N) { I->B += N + Used; return I->A * N; }
void grow(List *L, Pair *Unused, const Pair *Value) {
  int64_t N = L->Last - L->First;
  if (!L->First)
    L->First = Room;
  L->First[N] = *Value;
  L->Last = L->First + N + 1;
  L->End = L->First + (N + 1) * 2;
}
int unset(void), after(int), tails(Item *), passes(Item *, int, int),
    uses(Item *, int, int), collect(const char *, const char *);
int main(void) {
  Item I = {2, 1};
  const char Text[] = {5, -3, 9, 0, 7, 1, -1, 4, 2};
  if (unset() != 24)
    return 1;
  if (after(6) != 81)
    return 2;
  if (tails(&I) != 27 || I.A != 3 || I.B != 10)
    return 3;
  if (passes(&I, 100, 2) != 106 || I.B != 12)
    return 4;
  if (uses(&I, 5, 2) != 15 || I.B != 24)
    return 5;
  int Sum = 0;
  for (int N = 0; N < 9; ++N)
    Sum = Sum * 3 + Text[N];
  if (collect(Text, Text + 9) != Sum || collect(Text, Text))
    return 6;
  return 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"unset", "after", "tails", "passes", "uses", "collect"}, Main,
             Route);
    for (const std::string Function : {"unset", "after", "tails", "collect"}) {
      const std::string Text = body(view(Function, Route));
      EXPECT_EQ(Text.find("arg"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("trap"), std::string::npos) << Text;
    }
    const std::string Passes = body(view("passes", Route));
    EXPECT_NE(Passes.find(", Mine, N)"), std::string::npos) << Passes;
  }
}

TEST_F(PDBCallTest, AFloatArgumentNobodyReadsNeedsNoValue) {
  // As above, of arguments in the vector registers, which a caller without a
  // floating parameter of its own leaves as it was entered with them.
  const std::string Functions = R"(
typedef struct { int A, B; } Item;
OUT float weigh(Item *I, float Unused, float F) { I->B += 3; return F * (float)I->A; }
OUT double scale(double Unused, double F, int N) { return F * (double)N; }
OUT float reads(Item *I, float Used, float F) { I->B += 5; return Used - F; }
API float entry(Item *I) { return weigh(I, 9.0f, (float)I->B); }
API double first(const long long *P) { return scale(3.0, (double)*P, (int)P[1]); }
API double loops(Item *I, int N) {
  double Sum = 0;
  while (N-- > 0)
    Sum += scale(5.0, (double)I->A, N);
  return Sum;
}
API float uses(Item *I, float F) { return reads(I, F, (float)I->A); }
)";
  build(R"(
extern "C" int _fltused = 1;
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport)
)" + Functions);
  if (HasFailure())
    return;
  const std::vector<std::string> Names = {"entry", "first", "loops", "uses",
                                          "weigh", "scale", "reads"};
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main += "#define OUT static __attribute__((noinline))\n#define API static\n" +
          Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
float entry(Item *), uses(Item *, float);
double first(const long long *), loops(Item *, int);
int main(void) {
  for (int N = -9; N < 12; N += 3) {
    Item One = {N, N * 5 + 2}, Two = One;
    const long long Wide[2] = {N * 0x3456789abLL, N * 7 - 4};
    if (entry(&One) != original_entry(&Two) || One.B != Two.B)
      return 1;
    if (first(Wide) != original_first(Wide))
      return 2;
    if (loops(&One, N + 5) != original_loops(&Two, N + 5))
      return 3;
    if (uses(&One, N * 0.5f) != original_uses(&Two, N * 0.5f) || One.B != Two.B)
      return 4;
  }
  return 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews(Names, Main, Route);
    for (const std::string Function : {"entry", "first", "loops"}) {
      const std::string Text = body(view(Function, Route));
      EXPECT_EQ(Text.find("arg"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("trap"), std::string::npos) << Text;
    }
  }
}

TEST_F(PDBCallTest, AStackArgumentNobodyReadsNeedsNoValue) {
  // As above, of the arguments past the registers, whose slots a caller leaves
  // as its frame held them.
  const std::string Functions = R"(
typedef struct { int A, B; } Item;
OUT int holes(Item *I, int B, int C, int D, int Unused, int F, int Last) {
  I->B += F;
  return I->A * B + C - D;
}
OUT int hands(Item *I, int B, int C, int D, int E, int F, int G) {
  I->A += 3;
  return holes(I, D, C, B, E, F, G);
}
OUT int takes(Item *I, int B, int C, int D, int E, int F) {
  I->B -= E;
  return I->A + B * C - D * F;
}
OUT float weighs(Item *I, int B, int C, int D, float Unused, float F) {
  I->B += B;
  return (float)(I->A * C - D) * F;
}
API int skips(Item *I, int N) {
  return holes(I, N, 2, 3, N * 5, N + 6, N * 7) + I->B;
}
API int handed(Item *I, int N) {
  return hands(I, 1, N, 3, N * 5, N + 6, N * 7) + I->B;
}
API int taken(Item *I, int N) {
  return takes(I, 1, 2, N, N * 5, N + 6) + I->B;
}
API int again(Item *I, int N) {
  int S = takes(I, 1, 2, 3, N, 5);
  return holes(I, S, 2, N, 9, S + 1, 8) + I->B;
}
API int weighed(Item *I, int N) {
  return (int)weighs(I, 1, 2, N, 5.0f, (float)(N + 2)) + I->B;
}
)";
  build(R"(
extern "C" int _fltused = 1;
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport)
)" + Functions);
  if (HasFailure())
    return;
  const std::vector<std::string> Names = {"skips", "handed", "taken", "again",
                                          "weighed"};
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main +=
      "#define OUT __attribute__((noinline))\n#define API static\n" + Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
int skips(Item *, int), handed(Item *, int), taken(Item *, int),
    again(Item *, int), weighed(Item *, int);
int main(void) {
  int (*const Views[])(Item *, int) = {skips, handed, taken, again, weighed};
  int (*const Originals[])(Item *, int) = {original_skips, original_handed,
                                           original_taken, original_again,
                                           original_weighed};
  for (int I = 0; I < 5; ++I)
    for (int N = -9; N < 12; N += 3) {
      Item One = {N, N * 5 + 2}, Two = One;
      if (Views[I](&One, N) != Originals[I](&Two, N) || One.A != Two.A ||
          One.B != Two.B)
        return I + 1;
    }
  return 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews(Names, Main, Route);
    for (const std::string &Name : Names) {
      const std::string Text = body(view(Name, Route));
      EXPECT_EQ(Text.find("trap"), std::string::npos) << Text;
    }
  }
}

TEST_F(PDBCallTest, TheDeclaredResultIsTheOneReturned) {
  // Both return registers can hold something at the end: an integer a call
  // left beside the float kept over it, or a float the function compared
  // beside the address it returns.  The declaration says which is the result.
  build(R"(
extern "C" int _fltused = 1;
struct Entry { double Key; int Value; };
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport) __attribute__((naked))
volatile int Seen;
OUT int count(int N) { return Seen = N + 1; }
OUT float half(float X) { Seen = 1; return X * 0.5f; }
API float keeps(int N, float X) {
  __asm__("subq $56, %rsp\n"
          "movaps %xmm6, 32(%rsp)\n"
          "movaps %xmm1, %xmm6\n"
          "callq count\n"
          "movaps %xmm6, %xmm0\n"
          "movaps 32(%rsp), %xmm6\n"
          "addq $56, %rsp\n"
          "retq");
}
API float chooses(int N, float X, float Y) {
  __asm__("subq $72, %rsp\n"
          "movaps %xmm6, 32(%rsp)\n"
          "movaps %xmm7, 48(%rsp)\n"
          "movaps %xmm1, %xmm6\n"
          "movaps %xmm2, %xmm7\n"
          "callq count\n"
          "testl %eax, %eax\n"
          "movaps %xmm6, %xmm0\n"
          "jne 1f\n"
          "movaps %xmm7, %xmm0\n"
          "callq half\n"
          "1: movaps 32(%rsp), %xmm6\n"
          "movaps 48(%rsp), %xmm7\n"
          "addq $72, %rsp\n"
          "retq");
}
API float asks(float (**F)(), int N, float X) {
  __asm__("subq $40, %rsp\n"
          "movaps %xmm2, %xmm0\n"
          "testl %edx, %edx\n"
          "je 1f\n"
          "callq *(%rcx)\n"
          "1: addq $40, %rsp\n"
          "retq");
}
API Entry *find(Entry *E, int N, int Key) {
  __asm__("xorps %xmm0, %xmm0\n"
          "cvtsi2sdl %r8d, %xmm0\n"
          "1: ucomisd (%rcx), %xmm0\n"
          "je 2f\n"
          "addq $16, %rcx\n"
          "decl %edx\n"
          "jne 1b\n"
          "xorl %ecx, %ecx\n"
          "2: movq %rcx, %rax\n"
          "retq");
}
)");
  if (HasFailure())
    return;
  const std::string Main = R"(
typedef struct { double Key; int Value; } Entry;
static int Seen;
int count(int N) { return Seen = N + 1; }
float half(float X) { return X * 0.5f; }
static float nine(void) { return 9; }
float keeps(int, float), chooses(int, float, float),
    asks(float (**)(void), int, float);
Entry *find(Entry *, int, int);
int main(void) {
  float (*F)(void) = nine;
  Entry E[3] = {{1, 10}, {5, 50}, {9, 90}};
  if (keeps(4, 2.5f) != 2.5f || Seen != 5)
    return 1;
  if (chooses(3, 1.5f, 8) != 1.5f || chooses(-1, 1.5f, 8) != 4)
    return 2;
  if (asks(&F, 0, 3) != 3 || asks(&F, 1, 3) != 9)
    return 3;
  return find(E, 3, 5) != &E[1] || find(E, 3, 7) ? 4 : 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"keeps", "chooses", "asks", "find"}, Main, Route);
  }
}

TEST_F(PDBCallTest, ANarrowResultIsReadAsItIs) {
  // The register that returns a value is wider than an int.  What takes no
  // more than the int reads the call itself, not a cast of it to the register
  // and back; what takes more still extends it by its sign.
  const std::string Functions = R"(
typedef struct Item {
  int Kind;
  unsigned Mask;
  short Low;
  unsigned char Byte;
  long long Wide;
} Item;
API int level(Item *I) { return I->Kind * 3; }
API unsigned mask(Item *I) { return I->Mask ^ 5; }
API unsigned share(Item *I) { return (unsigned)level(I) / 10u; }
API int stores(Item *I) {
  I->Kind = level(I);
  I->Mask = mask(I);
  return I->Kind;
}
API int crossed(Item *I) {
  I->Mask = level(I);
  I->Kind = mask(I);
  return 0;
}
API int narrows(Item *I) {
  I->Low = (short)level(I);
  I->Byte = (unsigned char)mask(I);
  return level(I) + 1;
}
API long long widens(Item *I) {
  I->Wide = level(I);
  return mask(I);
}
API int joins(Item *I) { return level(I) + (int)mask(I) * level(I); }
)";
  build("extern \"C\" {\n"
        "#define API __declspec(dllexport) __declspec(noinline)\n" +
        Functions + "}\n");
  if (HasFailure())
    return;
  const std::vector<std::string> Names = {"level",  "mask",    "share",
                                          "stores", "crossed", "narrows",
                                          "widens", "joins"};
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main += "#include <string.h>\n"
          "#define API static __attribute__((noinline))\n" +
          Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
unsigned share(Item *);
int stores(Item *), crossed(Item *), narrows(Item *), joins(Item *);
long long widens(Item *);
#define SAME(Name)                                                            \
  {                                                                           \
    Item A = Start, B = Start;                                                \
    if (Name(&A) != original_##Name(&B) || memcmp(&A, &B, sizeof(A)))         \
      return 1;                                                               \
  }
int main(void) {
  const int Kinds[] = {0, 7, -1, -20000, 715827882, -715827883, 123456789};
  for (int N = 0; N < 7; ++N) {
    Item Start;
    memset(&Start, 0, sizeof(Start));
    Start.Kind = Kinds[N];
    Start.Mask = 0x80000000u >> N * 5;
    SAME(share)
    SAME(stores)
    SAME(crossed)
    SAME(narrows)
    SAME(widens)
    SAME(joins)
  }
  return 0;
}
)";
  runViews(Names, Main, "");
  const std::pair<const char *, const char *> Reads[] = {
      {"share", "(uint32_t)level(I)"},   {"stores", "(uint32_t)level(I)"},
      {"crossed", "(uint32_t)level(I)"}, {"narrows", "(uint16_t)level(I)"},
      {"narrows", "(uint8_t)mask(I)"},   {"widens", "= mask(I);"},
      {"joins", "(uint32_t)level(I)"}};
  for (const auto &[Name, Read] : Reads) {
    const std::string Text = body(view(Name));
    EXPECT_NE(Text.find(Read), std::string::npos) << Read << Text;
    EXPECT_EQ(Text.find("(uint64_t)((uint32_t)"), std::string::npos) << Text;
  }
}

TEST_F(PDBCallTest, AFloatParameterKeepsItsValue) {
  // A float waits for a call to return in a register that holds more than the
  // float, and comes back out of it as the float, a double or its bits.
  build(R"(
extern "C" int _fltused = 1;
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport)
volatile int Seen;
OUT int touch(int A) { return Seen = A + 1; }
OUT float scale(float A, float B) { Seen = 1; return A * B + 1; }
OUT double scaled(double A, double B) { Seen = 1; return A * B + 1; }
API float keep(int N, float X) { return touch(N) == 3 ? 0 : scale(X, 2); }
API float direct(int N, float X, float Y) { touch(N); return X * Y; }
API double keepd(int N, double X) { return touch(N) == 3 ? 0 : scaled(X, 2.5); }
API unsigned bits(int N, float X) {
  union { float F; unsigned U; } V = {X};
  return V.U ^ (unsigned)touch(N);
}
API unsigned lowhalf(int N, double X) {
  union { double F; unsigned long long U; } V = {X};
  return (unsigned)V.U ^ (unsigned)touch(N);
}
)");
  if (HasFailure())
    return;
  const std::string Main = R"(
int touch(int A) { return A + 1; }
float scale(float A, float B) { return A * B + 1; }
double scaled(double A, double B) { return A * B + 1; }
float keep(int, float), direct(int, float, float);
double keepd(int, double);
unsigned bits(int, float), lowhalf(int, double);
int main(void) {
  union { double F; unsigned long long U; } V = {0.1};
  if (keep(2, 5) != 0 || keep(1, 5) != 11 || direct(1, 1.5f, 3) != 4.5f)
    return 1;
  if (keepd(2, 5) != 0 || keepd(1, 0.1) != 0.1 * 2.5 + 1)
    return 2;
  return bits(6, 1) != (0x3f800000u ^ 7) ||
                 lowhalf(6, V.F) != ((unsigned)V.U ^ 7)
             ? 3
             : 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"keep", "direct", "keepd", "bits", "lowhalf"}, Main, Route);
  }
  // The register that held it all along is the parameter.
  const std::string Keep = body(view("keep"));
  EXPECT_NE(Keep.find("scale(X, 2.0f)"), std::string::npos) << Keep;
}

TEST_F(PDBCallTest, ASavedRegisterIsNoArgument) {
  // A function saves the register it is about to use where a call's fifth
  // argument goes.  What it saves is its caller's, and so no argument; a value
  // it computed is one.
  build(R"(
extern "C" int _fltused = 1;
struct Shape {
  virtual float left();
  virtual float right();
  virtual float scaled(int A, int B, int C, float D);
  float Side;
};
#define API extern "C" __declspec(dllexport) __attribute__((naked))
API float two(Shape *S) {
  __asm__("pushq %rbx\n"
          "subq $48, %rsp\n"
          "movq (%rcx), %rax\n"
          "movq %rcx, %rbx\n"
          "movaps %xmm6, 32(%rsp)\n"
          "callq *(%rax)\n"
          "movq (%rbx), %rax\n"
          "movq %rbx, %rcx\n"
          "movaps %xmm0, %xmm6\n"
          "callq *8(%rax)\n"
          "subss %xmm0, %xmm6\n"
          "movaps %xmm6, %xmm0\n"
          "movaps 32(%rsp), %xmm6\n"
          "addq $48, %rsp\n"
          "popq %rbx\n"
          "retq");
}
API float five(Shape *S) {
  __asm__("pushq %rbx\n"
          "subq $64, %rsp\n"
          "movaps %xmm6, 48(%rsp)\n"
          "movq (%rcx), %rax\n"
          "movq %rcx, %rbx\n"
          "movl $1, %edx\n"
          "movl $2, %r8d\n"
          "movl $3, %r9d\n"
          "movss 8(%rcx), %xmm6\n"
          "movss %xmm6, 32(%rsp)\n"
          "callq *16(%rax)\n"
          "addss %xmm6, %xmm0\n"
          "movaps 48(%rsp), %xmm6\n"
          "addq $64, %rsp\n"
          "popq %rbx\n"
          "retq");
}
float Shape::left() { return Side; }
float Shape::right() { return Side + 1; }
float Shape::scaled(int A, int B, int C, float D) { return A + B * C + D; }
Shape Kept;
)");
  if (HasFailure())
    return;
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    const std::string Two = body(view("two", Route));
    EXPECT_EQ(Two.find("trap"), std::string::npos) << Two;
    EXPECT_EQ(Two.find("no definition"), std::string::npos) << Two;
    const std::string Five = body(view("five", Route));
    EXPECT_EQ(Five.find("trap"), std::string::npos) << Five;
    // Both the call and the sum read the member.
    EXPECT_NE(Five.find("->Side"), std::string::npos) << Five;
    EXPECT_NE(Five.find("3, "), std::string::npos) << Five;
  }
}

TEST_F(PDBCallTest, AResultsRoomIsOneObject) {
  // The callee fills the record its caller made room for.  Every access of
  // the caller's reaches that record, whatever its width and whether or not a
  // member lies there, and changes no byte beside its own.
  const std::string Records = R"(
typedef struct { long long V[3]; } Wide;
typedef struct { int A, B; short C, D; int E; long long F; } Mix;
)";
  const std::string Functions = R"(
API int high(int A) { return (int)(made(A, 7).V[1] >> 32); }
API int middle(int A) {
  Wide W = made(A, 9);
  return *(int *)((char *)&W + 12) + *(short *)((char *)&W + 18);
}
API void copied(Wide *To, int A) { Wide W = made(A, 3); *To = W; }
API int changed(int A) {
  Wide W = made(A, 5);
  W.V[2] = A;
  int S = sum(&W);
  *((int *)&W.V[1] + 1) = S;
  return sum(&W) + S;
}
API int parts(int A) {
  Mix M = mixed(A);
  long long Pair;
  __builtin_memcpy(&Pair, &M.C, 8);
  M.D = 9;
  *(short *)&M.A = 77;
  *(char *)&M.F = 3;
  return seen(&M) + (int)(Pair >> 16) + M.A;
}
API int pair(int A) {
  Wide W = made(A, 2);
  Mix M = mixed(A);
  long long Two;
  both(&W, &M);
  __builtin_memcpy(&Two, &M.A, 8);
  return sum(&W) + seen(&M) + (int)(Two >> 32) + (int)(W.V[1] >> 8);
}
)";
  build(Records + R"(
#define OUT extern "C" __declspec(noinline)
#define API extern "C" __declspec(dllexport)
volatile long long Seen;
OUT Wide made(int A, int B) {
  Seen = A;
  Wide W = {{A * 0x100000001LL, B * 0x300000001LL, A ^ B}};
  return W;
}
OUT Mix mixed(int A) {
  Seen = A;
  Mix M = {A, A + 1, (short)(A + 2), (short)(A + 3), A + 4, A * 5LL};
  return M;
}
OUT int sum(const Wide *W) {
  Seen = 1;
  return (int)(W->V[0] + W->V[1] * 3 + W->V[2] * 5);
}
OUT int seen(const Mix *M) {
  Seen = 2;
  return M->A + M->B * 3 + M->C * 5 + M->D * 7 + M->E * 11 + (int)M->F;
}
OUT void both(Wide *W, Mix *M) {
  Seen = 3;
  W->V[1] += M->E;
  M->B = (int)W->V[0];
}
)" + Functions);
  if (HasFailure())
    return;
  const std::string Main = "#include <string.h>\n" + Records + R"(
void *made(void *Result, int A, int B) {
  Wide W = {{A * 0x100000001LL, B * 0x300000001LL, A ^ B}};
  return memcpy(Result, &W, sizeof(W));
}
void *mixed(void *Result, int A) {
  Mix M = {A, A + 1, (short)(A + 2), (short)(A + 3), A + 4, A * 5LL};
  return memcpy(Result, &M, sizeof(M));
}
int sum(const Wide *W) { return (int)(W->V[0] + W->V[1] * 3 + W->V[2] * 5); }
int seen(const Mix *M) {
  return M->A + M->B * 3 + M->C * 5 + M->D * 7 + M->E * 11 + (int)M->F;
}
void both(Wide *W, Mix *M) {
  W->V[1] += M->E;
  M->B = (int)W->V[0];
}
int high(int), middle(int), changed(int), parts(int), pair(int);
void copied(Wide *, int);
#define made(A, B) ({ Wide W_; (made)(&W_, A, B); W_; })
#define mixed(A) ({ Mix M_; (mixed)(&M_, A); M_; })
#define API static
#define high original_high
#define middle original_middle
#define copied original_copied
#define changed original_changed
#define parts original_parts
#define pair original_pair
)" + Functions + R"(
#undef high
#undef middle
#undef copied
#undef changed
#undef parts
#undef pair
int main(void) {
  for (int A = -20; A < 40; A += 3) {
    Wide Own, Original;
    copied(&Own, A);
    original_copied(&Original, A);
    if (high(A) != original_high(A) || middle(A) != original_middle(A))
      return 1;
    if (changed(A) != original_changed(A) || parts(A) != original_parts(A))
      return 2;
    if (pair(A) != original_pair(A) || memcmp(&Own, &Original, sizeof(Own)))
      return 3;
  }
  return 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"high", "middle", "copied", "changed", "parts", "pair"}, Main,
             Route);
  }
}

TEST_F(PDBCallTest, ALocalFunctionTakesTheParametersLeftOfIt) {
  // The compiler drops parameters that a function of the unit's own never
  // reads, and may pass what a pointer addresses in its place, while the
  // function's type goes on listing them all.  Callers and callees, each as
  // its view alone gives it, still agree on every argument.
  const std::string Functions = R"(
typedef struct { int A, B; } Item;
OWN int between(int A, float Unused, int B) { return A * 3 - B; }
OWN int behind(int Unused, const long long *P, int N) {
  return (int)(*P >> 33) * N;
}
OWN double mixed(double Unused, int N, double F) { return F * N; }
OWN int many(int Unused, int A, int B, int C, int D, int E, int F) {
  return A + B * 3 + C * 5 + D * 7 + E * 9 - F;
}
OWN int pair(int Unused, Item I, int N) { return I.A * 3 + I.B * 5 + N; }
OWN int again(int A, int B, int *At) {
  A = *At;
  *At = B;
  return A * 3 + B;
}
API int betweens(int N, int M) {
  return between(N, 2.0f, M) * 7 + between(M, 3.0f, N + 1);
}
API int behinds(const long long *P, int N) {
  return behind(1, P, N) * 7 + behind(2, P + 1, 7);
}
API double mixes(int N, double F) {
  return mixed(1.0, N, F) - mixed(2.0, N + 1, F + F);
}
API int manys(int N, int M) {
  return many(1, N, M, 3, 4, 5, N) * 7 + many(2, M, N, 5, 6, 7, M + 1);
}
API int pairs(Item I, int N) {
  Item Other = {N, I.A};
  return pair(1, I, N) * 7 + pair(2, Other, N + 1);
}
API int agains(int N, int M) {
  int At = 9;
  return again(N, M, &At) * 7 + again(M, N + 1, &At);
}
)";
  // A function called through a pointer, or by other units, is given them all.
  const std::string Kept = R"(
KEEP int step(void *Unused, int A, int B) { return A * 5 - B; }
KEEP int last(int Unused, void *Other, int B) { return B * 9; }
)";
  build(R"(
extern "C" int _fltused = 1;
#define OWN static __attribute__((noinline))
#define API extern "C" __declspec(dllexport)
#define KEEP static __attribute__((noinline))
)" + Functions +
            Kept + R"(
typedef int (*Step)(void *, int, int);
typedef int (*Last)(int, void *, int);
API void sets(Step *First, Last *Second) { *First = step; *Second = last; }
API __declspec(noinline) double scale(double Unused, double F, int N) {
  return F * N;
}
API double scaled(double F, int N) { return scale(1, F, N); }
)",
        {"-O3", "-fno-vectorize", "-fno-slp-vectorize"});
  if (HasFailure())
    return;
  const std::vector<std::string> Callers = {"betweens", "behinds", "mixes",
                                            "manys",    "pairs",   "agains"};
  const std::vector<std::string> Callees = {"between", "behind", "mixed",
                                            "many",    "pair",   "again",
                                            "step",    "last",   "scale"};
  std::vector<std::string> Names = Callers;
  Names.insert(Names.end(), Callees.begin(), Callees.end());
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main += "#define OWN static __attribute__((noinline))\n#define API static\n" +
          Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
int betweens(int, int), behinds(const long long *, int), manys(int, int),
    pairs(Item, int), agains(int, int), step(void *, int, int),
    last(int, void *, int);
double mixes(int, double), scale(double, double, int);
int main(void) {
  for (int N = -30; N < 40; N += 7) {
    const long long Wide[2] = {N * 0x123456789abLL, N * -0x23456789abcLL};
    const Item I = {N, N * 3 + 1};
    const int M = N * N - 50;
    if (betweens(N, M) != original_betweens(N, M))
      return 1;
    if (behinds(Wide, M) != original_behinds(Wide, M))
      return 2;
    if (mixes(N, M * 0.5) != original_mixes(N, M * 0.5))
      return 3;
    if (manys(N, M) != original_manys(N, M))
      return 4;
    if (pairs(I, M) != original_pairs(I, M))
      return 5;
    if (agains(N, M) != original_agains(N, M))
      return 6;
    if (step(0, N, M) != N * 5 - M || last(1, 0, M) != M * 9 ||
        scale(1, M * 0.25, N) != M * 0.25 * N)
      return 7;
  }
  return 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews(Names, Main, Route);
  }
  // Each name is its own parameter's.
  const std::pair<const char *, const char *> Headings[] = {
      {"between", "int32_t between(int32_t A, int32_t B) {"},
      {"mixed", "double mixed(int32_t N, double F) {"},
      {"many", "int32_t many(int32_t A, int32_t B, int32_t C, int32_t D, "
               "int32_t E, int32_t F) {"},
      {"again", "int32_t again(int32_t B, int32_t* At) {"},
      {"step", "int32_t step(void* arg0, int32_t A, int32_t B) {"},
      {"scale", "double scale(double arg0, double F, int32_t N) {"}};
  for (const auto &[Name, Heading] : Headings) {
    const std::string Text = body(view(Name));
    EXPECT_EQ(Text.substr(0, Text.find('\n')), Heading) << Text;
  }
}

TEST_F(PDBCallTest, ParametersKeepTheirPlaces) {
  // Each of the first four places is one register, an integer one or a vector
  // one, and what comes after them is in memory whichever they are.  A record
  // the code never reads has its place too, and what a last jump through a
  // pointer leaves in the registers its type does not state is no parameter.
  const std::string Functions = R"(
typedef struct Item { int Kind; float Weight; } Item;
typedef struct Pair { int A, B; } Pair;
typedef int Handler(Item *, int, long long);
API float mix(Item *I, float A, float B, int C, int D, float E) {
  return I->Weight * A + B * (float)C + (float)D - E;
}
API float after(float A, Item *I, double B, float C, Item *J, int D) {
  J->Kind = D;
  return (float)(I->Weight + A + B) * C;
}
API int ignores(Item *I, int A, int B, int C, Pair Unused) {
  return I->Kind + A * B + C;
}
API int hands(Handler *const *H, Item *I, float W, int N) {
  if (I->Weight == W)
    return N;
  return (*H)(I, N, (long long)N * N);
}
API int uses(Item *I, Handler *const *H, int N, float F) {
  Pair P = {N, 3};
  I->Weight = mix(I, F, F + 1, N, 5, F * 2);
  I->Weight += after(F, I, F + 2, 3, I, N + 1);
  return ignores(I, N, 2, 3, P) + hands(H, I, F, N);
}
)";
  build("extern \"C\" {\nint _fltused = 1;\n"
        "#define API __declspec(dllexport) __declspec(noinline)\n" +
        Functions + "}\n");
  if (HasFailure())
    return;
  const std::vector<std::string> Names = {"mix", "after", "ignores", "hands",
                                          "uses"};
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main += "#define API static __attribute__((noinline))\n" + Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
int uses(Item *, Handler *const *, int, float);
static int handled(Item *I, int N, long long Square) {
  return I->Kind * 1000 + N * 10 + (int)Square;
}
int main(void) {
  Handler *const Handlers[] = {handled};
  for (int N = -9; N < 12; N += 4) {
    const float F = (float)N * 0.75f;
    Item A = {N, F + 0.5f}, B = A;
    if (uses(&A, Handlers, N, F) != original_uses(&B, Handlers, N, F) ||
        A.Kind != B.Kind || A.Weight != B.Weight)
      return 1;
  }
  return 0;
}
)";
  runViews(Names, Main, "");
  const std::pair<const char *, const char *> Headings[] = {
      {"mix", "float mix(Item* I, float A, float B, int32_t C, int32_t D, "
              "float E) {"},
      {"after", "float after(float A, Item* I, double B, float C, Item* J, "
                "int32_t D) {"},
      {"ignores", "int32_t ignores(Item* I, int32_t A, int32_t B, int32_t C, "
                  "uint64_t unread4) {"},
      {"hands", "int32_t hands(int32_t (**H)(Item*, int32_t, int64_t), Item* "
                "I, float W, int32_t N) {"}};
  for (const auto &[Name, Heading] : Headings) {
    const std::string Text = body(view(Name));
    EXPECT_EQ(Text.substr(0, Text.find('\n')), Heading) << Text;
    // The other route has them too, but for the one nobody reads.
    const std::string LLVM = body(view(Name, "--llvm"));
    EXPECT_EQ(std::count(LLVM.begin(), LLVM.begin() + LLVM.find('\n'), ',') +
                  (Name == std::string("ignores")),
              std::count(Heading, Heading + std::strlen(Heading), ','))
        << LLVM;
  }
}

TEST_F(PDBCallTest, AVariadicFunctionTakesItsNamedParametersAndTheRest) {
  // Such a function stores the registers of its variable arguments, which it
  // then reads in memory.  Neither the guard in one's frame nor the probe that
  // makes the other's room hides that, and the type gives the callers the
  // parameters it names.  A narrow string of one character, its terminator and
  // the padding behind it are the bytes of a wide string too: the symbol of
  // the string tells which it is.
  build(R"(
struct Sink { long long Sum; int Calls; };
extern "C" {
#define NAKED __attribute__((naked))
#define API __declspec(dllexport) __declspec(noinline) NAKED
unsigned long long __security_cookie = 0x2B992DDFA232;
// An x64 load configuration names the cookie at 58h.
extern const unsigned long long _load_config_used[39] = {
    0x138, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    (unsigned long long)&__security_cookie};
NAKED void __report_gsfailure(unsigned long long) {
  __asm__("movl $2, %ecx\n"
          "int $0x29");
}
NAKED void __security_check_cookie(unsigned long long) {
  __asm__("cmpq __security_cookie(%rip), %rcx\n"
          "jne 1f\n"
          "rolq $16, %rcx\n"
          "testw $-1, %cx\n"
          "jne 2f\n"
          "retq\n"
          "2: rorq $16, %rcx\n"
          "1: jmp __report_gsfailure");
}
NAKED void __chkstk(void) { __asm__("retq"); }
NAKED int print(char *, long long, const char *, __builtin_va_list) {
  __asm__("movsbl (%r8), %eax\n"
          "addl (%r9), %eax\n"
          "movb %al, (%rcx,%rdx)\n"
          "retq");
}
#define HOMES "movq %rdx, 16(%rsp)\n" \
              "movq %r8, 24(%rsp)\n" \
              "movq %r9, 32(%rsp)\n"
API int guarded(Sink *, const char *, ...) {
  __asm__(HOMES "pushq %rbx\n"
          "subq $96, %rsp\n"
          "movq __security_cookie(%rip), %rax\n"
          "xorq %rsp, %rax\n"
          "movq %rax, 88(%rsp)\n"
          "movq %rcx, %rbx\n"
          "leaq 128(%rsp), %r9\n"
          "movq %rdx, %r8\n"
          "movl $32, %edx\n"
          "leaq 48(%rsp), %rcx\n"
          "callq print\n"
          "incl 8(%rbx)\n"
          "movq 88(%rsp), %rcx\n"
          "xorq %rsp, %rcx\n"
          "callq __security_check_cookie\n"
          "addq $96, %rsp\n"
          "popq %rbx\n"
          "retq");
}
API int probed(Sink *, const char *, ...) {
  __asm__(HOMES "pushq %rdi\n"
          "movl $6272, %eax\n"
          "callq __chkstk\n"
          "subq %rax, %rsp\n"
          "movq %rcx, %rdi\n"
          "leaq 6304(%rsp), %r9\n"
          "movq %rdx, %r8\n"
          "movl $2048, %edx\n"
          "leaq 64(%rsp), %rcx\n"
          "callq print\n"
          "incl 8(%rdi)\n"
          "addq $6272, %rsp\n"
          "popq %rdi\n"
          "retq");
}
#undef API
#define API __declspec(dllexport)
API int uses(Sink *S, int A, int B) {
  int N = guarded(S, "x");
  N += guarded(S, "d", (long long)A);
  N += probed(S, "y");
  N += probed(S, "dd", (long long)A, (long long)B);
  return N;
}
}
)");
  const std::string Main = R"(
#include <stdarg.h>
typedef struct { long long Sum; int Calls; } Sink;
int uses(Sink *, int, int);
static int add(Sink *S, const char *Format, va_list Args) {
  int N = 0;
  for (++S->Calls; *Format; ++Format)
    if (*Format == 'd') {
      S->Sum = S->Sum * 100 + va_arg(Args, long long);
      ++N;
    }
  return N;
}
#define VARIADIC(Name)                                                        \
  int Name(Sink *S, const char *Format, ...) {                                \
    va_list Args;                                                             \
    va_start(Args, Format);                                                   \
    const int N = add(S, Format, Args);                                       \
    va_end(Args);                                                             \
    return N;                                                                 \
  }
VARIADIC(guarded)
VARIADIC(probed)
int main(void) {
  Sink S = {0, 0};
  return uses(&S, 5, 7) != 3 || S.Sum != 50507 || S.Calls != 4;
}
)";
  runViews({"uses"}, Main, "");
  const std::string Text = view("uses");
  for (const char *Name : {"guarded", "probed"})
    EXPECT_NE(Text.find("extern int32_t " + std::string(Name) +
                        "(Sink* arg0, char* arg1, ...);"),
              std::string::npos)
        << Text;
  const std::string Calls = body(Text);
  for (const char *Call : {"guarded(S, \"x\")", "guarded(S, \"d\", ",
                           "probed(S, \"y\")", "probed(S, \"dd\", "})
    EXPECT_NE(Calls.find(Call), std::string::npos) << Call << Calls;
  // Their registers and stack slots, and no more.
  const std::string LLVM = view("uses", "--llvm");
  for (const char *Name : {"guarded", "probed"})
    EXPECT_NE(LLVM.find(std::string(Name) + "(uint64_t, uint64_t, ...);"),
              std::string::npos)
        << LLVM;
}

/// How often \p Text has \p Part.
static size_t occurrences(const std::string &Text, const std::string &Part) {
  size_t Count = 0;
  for (size_t At = Text.find(Part); At != std::string::npos;
       At = Text.find(Part, At + Part.size()))
    ++Count;
  return Count;
}

TEST_F(PDBCallTest, ACallThroughAPointerIsCalledAsItsTypeSays) {
  // The code of such a call does not tell its arguments from what is left in
  // the other registers, nor which register has the result, and the object it
  // calls a method of has no type at a function of its own.  The PDB states the
  // type of what is called.
  StatedCalls = {{"sets", "(int, bool)", "Shape", ""},
                 {"asks", "(Mode)", "Shape", ""},
                 {"follows", "(int)", "Shape", "Shape*"},
                 {"pairs", "(int)", "Shape", "Pair"},
                 {"areas", "(double, int, float)", "Shape", ""},
                 {"handles", "(void*, unsigned char, float)", "", ""},
                 {"ends", "()", "", "void"}};
  build(R"(
enum Mode : unsigned char { Off, On, Other };
struct Pair { int A, B; };
struct Shape {
  int Kind;
  Shape *Next;
  virtual void set(int Index, bool Last);
  virtual Mode mode(Mode M);
  virtual Shape *next(int Step);
  virtual Pair pair(int V);
  virtual double area(double Scale, int N, float Add);
};
struct Table {
  int (*Handle)(void *Context, unsigned char Code, float Weight);
  void (*Done)();
};
extern "C" {
int _fltused = 1;
#define API __declspec(dllexport)
API void sets(Shape *S, int I, void *, void *) { S->set(I + 1, true); }
API int asks(Shape *S, int, void *) { return S->mode(Other) == On; }
API int follows(Shape *S, int N) { return S->next(N)->Kind; }
API int pairs(Shape *S, int V) {
  Pair P = S->pair(V);
  return P.A * 100 + P.B;
}
API double areas(Shape *S, double D, int N) { return S->area(D, N, 2) * 2; }
API int handles(Table *T, void *C, float W) { return T->Handle(C, 7, W) + 1; }
API void ends(Table *T, int, int) { T->Done(); }
}
)");
  const std::string Main = R"(
#include <stdbool.h>
typedef struct Shape Shape;
struct Shape { void **Methods; int Kind; Shape *Next; };
typedef struct { int A, B; } Pair;
typedef struct { void *Handle, *Done; } Table;
void sets(Shape *, int, void *, void *), ends(Table *, int, int);
int asks(Shape *, int, void *), follows(Shape *, int), pairs(Shape *, int),
    handles(Table *, void *, float);
double areas(Shape *, double, int);
static void set(Shape *S, int Index, bool Last) { S->Kind = Last ? Index : 0; }
static unsigned char mode(Shape *S, unsigned char M) { return M - 1; }
static Shape *next(Shape *S, int Step) { return Step ? S->Next : S; }
static Pair *pair(Shape *S, Pair *P, int V) {
  P->A = V;
  P->B = S->Kind;
  return P;
}
static double area(Shape *S, double Scale, int N, float Add) {
  return Scale * N + Add + S->Kind;
}
static int handle(void *C, unsigned char Code, float Weight) {
  return *(int *)C * Code + (int)(Weight * 2);
}
static int Ended;
static void done(void) { ++Ended; }
int main(void) {
  void *Methods[] = {set, mode, next, pair, area};
  Shape Last = {Methods, 40, 0}, S = {Methods, 0, &Last};
  Table T = {handle, done};
  int Factor = 3;
  sets(&S, 4, 0, 0);
  if (S.Kind != 5)
    return 1;
  if (!asks(&S, 0, 0))
    return 2;
  if (follows(&S, 1) != 40 || follows(&S, 0) != 5)
    return 3;
  if (pairs(&S, 7) != 705)
    return 4;
  if (areas(&S, 1.5, 4) != 26)
    return 5;
  if (handles(&T, &Factor, 2.5f) != 27)
    return 6;
  ends(&T, 1, 2);
  return Ended == 1 ? 0 : 7;
}
)";
  for (const char *Route : Routes) {
    runViews({"sets", "asks", "follows", "pairs", "areas", "handles", "ends"},
             Main, Route);
    // The heading alone names what the calls do not pass on.
    for (const char *Name : {"sets", "asks", "ends"}) {
      const std::string Text = body(view(Name, Route));
      EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
      EXPECT_LE(occurrences(Text, "arg2"), 1u) << Text;
    }
    EXPECT_LE(occurrences(body(view("sets", Route)), "arg3"), 1u);
  }
  // The types are those the source names.
  EXPECT_NE(view("asks").find("(Mode (*)(Shape*, Mode))"), std::string::npos);
  EXPECT_NE(view("follows").find("->Kind"), std::string::npos);
  EXPECT_NE(view("pairs").find("(Pair* (*)(Shape*, Pair*, int32_t))"),
            std::string::npos);
}

TEST_F(PDBCallTest, AVariadicPointerIsGivenEveryArgument) {
  // The type of such a pointer names only some of the arguments.  The others
  // are what the code sets for the call.
  StatedCalls = {{"prints", "(const char*, <no type>)", "", ""},
                 {"tells", "(const char*, <no type>)", "", ""}};
  build(R"(
struct Log { int (*Print)(const char *Format, ...); };
#define API extern "C" __declspec(dllexport)
API int prints(Log *L, const char *F, int A, long long B) {
  return L->Print(F, A, B) + 1;
}
API int tells(Log *L, const char *F) { return L->Print(F) * 2; }
)");
  const std::string Main = R"(
#include <stdarg.h>
typedef struct { void *Print; } Log;
int prints(Log *, const char *, int, long long), tells(Log *, const char *);
static int print(const char *Format, ...) {
  int Sum = 0;
  va_list Rest;
  va_start(Rest, Format);
  for (; *Format; ++Format)
    Sum = Sum * 100 + (*Format == 'd' ? va_arg(Rest, int)
                                      : (int)(va_arg(Rest, long long) >> 32));
  va_end(Rest);
  return Sum;
}
int main(void) {
  Log L = {print};
  return prints(&L, "dl", 5, 7ll << 32) != 508 || tells(&L, "") != 0;
}
)";
  for (const char *Route : Routes)
    runViews({"prints", "tells"}, Main, Route);
  EXPECT_NE(view("prints").find("(int32_t (*)(char*, ...))"),
            std::string::npos);
  EXPECT_NE(view("tells").find("(L->Print))(F)"), std::string::npos)
      << view("tells");
}

TEST_F(PDBCallTest, FunctionsOfOneNameStayApart) {
  // A PDB gives static functions no decorated name, so that overloads, or the
  // functions of two modules, share one. The function list numbers them, and
  // a view that calls one or takes its address names it as the list does.
  build(R"(
#define API extern "C" __declspec(dllexport)
__declspec(noinline) static int step(int X) { return X * 3 + 1; }
__declspec(noinline) static int step(int X, int Y) { return X * 5 - Y; }
API int first(int N) { return step(N); }
API int second(int N) { return step(N, 2) + 1; }
API int (*held(void))(int) { return step; }
API int (*other(void))(int, int) { return step; }
)");
  const std::string Main = R"(
int first(int), second(int);
int (*held(void))(int), (*other(void))(int, int);
int main(void) {
  if (first(4) != 13 || second(4) != 19)
    return 1;
  return held()(2) != 7 || other()(2, 3) != 7 || other()(3, 3) != 12;
}
)";
  for (const char *Route : Routes)
    runViews({"first", "second", "held", "other", "step", "step_0"}, Main,
             Route);
}

TEST_F(PDBCallTest, ACallsOwnTypeOutranksThatOfItsPointer) {
  // The source converts the member it calls through, whose own type names
  // fewer arguments.
  StatedCalls = {{"passes", "(void*, int)", "", ""}};
  build(R"(
struct Hook { void (*Call)(void *Object); void *Object; };
extern "C" __declspec(dllexport) void passes(Hook *H, int *Value) {
  reinterpret_cast<void (*)(void *, int)>(H->Call)(H->Object, *Value);
}
)");
  const std::string Main = R"(
typedef struct { void *Call, *Object; } Hook;
void passes(Hook *, int *);
static void take(void *Object, int Value) { *(int *)Object += Value; }
int main(void) {
  int Sum = 1, Value = 41;
  Hook H = {take, &Sum};
  passes(&H, &Value);
  return Sum != 42;
}
)";
  for (const char *Route : Routes)
    runViews({"passes"}, Main, Route);
}
