//===- PDBTypeTests.cpp - What a PDB states, as the C text says it --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A PDB names a program's functions and describes its types the way
// Microsoft's C++ does, which C cannot always spell as it stands.  Each test
// links a small C++ library with a PDB, decompiles its functions one by one,
// and has the compiler read every text back.
//
//===----------------------------------------------------------------------===//

#include "PDBViewFixture.h"
#include "gtest/gtest.h"

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace neverd::pdb_view_test;

namespace {
class PDBTypeTest : public PDBViewTest {};
} // namespace

TEST_F(PDBTypeTest, EveryOverloadHasItsOwnNameAndSymbol) {
  // Overloads and instances of one template share the C name their symbols
  // reduce to.  One declaration cannot state the parameters of all of them,
  // nor link the name to more than one.
  build(R"(
extern "C" int _fltused = 1;
struct Item {
  int A, B;
  Item(int X);
  Item(int X, int Y);
  Item(const Item &From);
  int get() const;
  int get(int K) const;
};
struct Other { int A; };
template <class T> struct Box {
  T Held;
  void put(T V);
};
#define OUT __declspec(noinline)
OUT Item::Item(int X) : A(X), B(X * 2) {}
OUT Item::Item(int X, int Y) : A(X), B(Y) {}
OUT Item::Item(const Item &From) : A(From.B), B(From.A) {}
OUT int Item::get() const { return A - B; }
OUT int Item::get(int K) const { return A * K + B; }
template <class T> OUT void Box<T>::put(T V) { Held = V; }
volatile int Seen;
OUT void note(const Item *I) { Seen = I->A; }
OUT void note(Other *O, int N) { Seen = O->A + N; }
extern "C" __declspec(dllexport) int
use(const Item *I, Other *O, Box<int> *P, Box<short> *Q) {
  Item One(1), Two(I->A, 2), Three(*I);
  note(I);
  note(O, 5);
  P->put(One.get());
  Q->put((short)Two.get(3));
  return Three.get();
}
)");
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    const std::string Text = view("use", Route);
    for (const char *Symbol :
         {"??0Item@@QEAA@H@Z", "??0Item@@QEAA@HH@Z", "??0Item@@QEAA@AEBU0@@Z",
          "?get@Item@@QEBAHXZ", "?get@Item@@QEBAHH@Z", "?note@@YAXPEBUItem@@@Z",
          "?note@@YAXPEAUOther@@H@Z", "?put@?$Box@H@@QEAAXH@Z",
          "?put@?$Box@F@@QEAAXF@Z"})
      EXPECT_NE(Text.find("__asm__(\"" + std::string(Symbol) + "\")"),
                std::string::npos)
          << Symbol << Text;
  }
}

TEST_F(PDBTypeTest, NamesTheProgramUsesAreNotMadeUp) {
  // A program may name its parameters, locals, functions and objects as the
  // text names the values the machine keeps in registers, or as it names the
  // storage it rebuilds.  The names the text makes up pass over those.
  const std::string Common = R"(
struct Pair { float A, B, C; };
int next(int);
int sink(struct Pair *, int *);
void fill(int *, int *);
)";
  const std::string Functions = R"(
API int params(int v1, int v2, int v3, int t1) {
  int S = 0;
  for (int I = 0; I < v2; ++I) {
    S += next(I + v1);
    if (S > v3)
      S -= next(S) * t1;
  }
  return S;
}
API int locals(const int *P, int N) {
  struct Pair v1 = {1, 2, 3};
  int v2 = N, v3 = N + 1, v4 = 7, S = 0;
  for (int I = 0; I < N; ++I) {
    S += P[I] * next(I);
    S ^= sink(&v1, &v2);
    S += sink(&v1, &v3) + sink(&v1, &v4);
  }
  return S + v2 * v3 + v4 + (int)v1.B;
}
API int own(const int *P, int stack_storage, int frame_base) {
  int var_m48[4] = {P[0], P[1], P[2], P[3]}, Value = stack_storage;
  fill(var_m48, &Value);
  for (int I = 0; I < frame_base; ++I)
    stack_storage += P[I] ^ next(stack_storage);
  return stack_storage + var_m48[2] + Value + frame_base;
}
API int kept(int N) {
  volatile int stack_storage = N, frame_base = 2, eh_selector = 1;
  frame_base += next(N) + stack_storage;
  eh_selector ^= frame_base;
  return stack_storage + frame_base * eh_selector;
}
)";
  build("extern \"C\" int _fltused = 1;\nextern \"C\" {" + Common +
        "#define OUT __declspec(noinline)\n"
        "OUT int next(int X) { return (X * 7) % 11 - 5; }\n"
        "volatile int Seen;\n"
        "OUT int sink(Pair *P, int *Q) {"
        " P->B += 1.5f; *Q = *Q * 3 + (int)P->A; return Seen = *Q; }\n"
        "OUT void fill(int *P, int *Q) { P[2] += *Q; *Q = Seen = P[1]; }\n"
        "OUT int v3(int X) { return X * 3; }\n"
        "int v0 = 5, v2 = 9;\n"
        "__declspec(dllexport) int globals(const int *P, int N) {"
        " int S = 0;"
        " for (int I = 0; I < N; ++I) {"
        "  S += P[I] * next(I + v0); v2 += next(S); if (S > v2) S = v3(S); }"
        " return S + v2; }\n"
        "#define API __declspec(dllexport)\n" +
        Functions + "}\n");
  if (HasFailure())
    return;
  const std::string Main = Common + R"(
int next(int X) { return (X * 7) % 11 - 5; }
int sink(struct Pair *P, int *Q) {
  P->B += 1.5f;
  return *Q = *Q * 3 + (int)P->A;
}
void fill(int *P, int *Q) { P[2] += *Q; *Q = P[1]; }
#define API static
#define params original_params
#define locals original_locals
#define own original_own
#define kept original_kept
)" + Functions + R"(
#undef params
#undef locals
#undef own
#undef kept
int params(int, int, int, int), locals(const int *, int),
    own(const int *, int, int), kept(int);
int main(void) {
  static const int P[8] = {3, -4, 15, 9, -2, 6, 5, 3};
  for (int I = 0; I < 200; ++I) {
    const int X = I % 17 - 8, N = I % 9, Y = I % 23 - 11, Z = I % 5 - 2;
    if (params(X, N, Y, Z) != original_params(X, N, Y, Z))
      return 1;
    if (locals(P, N) != original_locals(P, N))
      return 2;
    if (own(P, Y, N) != original_own(P, Y, N))
      return 3;
    if (kept(X) != original_kept(X))
      return 4;
  }
  return 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"params", "locals", "own", "kept"}, Main, Route);
    // Its own functions and objects are the program's too.
    view("globals", Route);
  }
}

TEST_F(PDBTypeTest, TemplateInstancesNameTheirMembers) {
  // The PDB names `Node<Point>` in full, and so does the type the text finds
  // its members in.
  build(R"(
template <class T> struct Node { Node *Next; T Value; int Count; };
template <class T, int N> struct Ring {
  T *First;
  Node<T> *Head;
  int Used;
  T Slots[N];
};
struct Point { int X, Y; };
namespace { struct Hidden { int Low; Point Where; }; }
#define OUT extern "C" __declspec(dllexport) __declspec(noinline)
OUT int walk(Node<Point> *N) {
  int S = 0;
  for (; N; N = N->Next)
    S += N->Value.Y * N->Count;
  return S;
}
OUT int first(Ring<int, 4> *R) { return R->Head->Value + R->Used; }
OUT void put(Ring<Point, 2> *R, int V) {
  R->Slots[1].Y = V;
  R->Head->Count++;
}
OUT int hidden(void *P) { return ((Hidden *)P)->Where.Y; }
int seen(Hidden *H) { return H->Low + H->Where.X; }
OUT int through(void *P) { return seen((Hidden *)P); }
)");
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    const auto Names = [&](const std::string &Function,
                           std::initializer_list<const char *> Members) {
      const std::string Text = body(view(Function, Route));
      for (const char *Member : Members)
        EXPECT_NE(Text.find(Member), std::string::npos) << Member << Text;
    };
    Names("first", {"->Head->Value", "->Used"});
    Names("put", {"->Slots[1].Y = ", "->Head", "->Count"});
    // LLVM C keeps what a loop hands on as a number.
    if (Route.empty())
      Names("walk", {"->Next", "->Value.Y", "->Count"});
    else
      view("walk", Route);
    view("hidden", Route);
    view("through", Route);
  }
}

TEST_F(PDBTypeTest, ClassLayoutsKeepTheirSizes) {
  // C has no base classes, tables of virtual functions or pointers to members.
  // Their bytes still take the places Microsoft's compiler gives them: bases
  // with a table first, an empty one nowhere, a pointer to a member as many
  // words as its class needs.  The text asserts every size and offset.
  build(R"(
struct Empty {};
struct Plain { int A; };
struct Virt { virtual int go(int); int B; };
struct First { virtual void one(); int C; };
struct Second { virtual void two(); int D; };
struct Many : First, Second { int E; int run(int); };
struct Tagged : Empty, Plain { int F; };
struct Late : Plain { virtual void three(); int G; };
struct Mixed : Plain, Virt { int H; };
struct Diamond : virtual Plain { int K; int spin(int); };
struct Opaque;
struct Holder {
  int (Virt::*Single)(int);
  int (Many::*Multiple)(int);
  int Plain::*Data;
  int (Diamond::*Virtual)(int);
  int Diamond::*Member;
  int (Opaque::*Unknown)(int);
  int Mark;
};
#define OUT extern "C" __declspec(dllexport) __declspec(noinline)
OUT int holder(Holder *H) { return H->Mark + (H->Data == nullptr); }
OUT int tagged(Tagged *T) { return T->A + T->F; }
OUT int late(Late *L) { return L->A * L->G; }
OUT int mixed(Mixed *M) { return M->A + M->B + M->H; }
OUT int many(Many *M) { return M->C + M->D + M->E; }
int Virt::go(int X) { return X; }
void First::one() {}
void Second::two() {}
int Many::run(int X) { return E + X; }
void Late::three() {}
int Diamond::spin(int X) { return K + X; }
)");
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    EXPECT_NE(view("holder", Route).find("->Mark"), std::string::npos);
    EXPECT_NE(view("tagged", Route).find("->F"), std::string::npos);
    EXPECT_NE(view("late", Route).find("->G"), std::string::npos);
    EXPECT_NE(view("mixed", Route).find("->H"), std::string::npos);
    EXPECT_NE(view("many", Route).find("->E"), std::string::npos);
  }
}

TEST_F(PDBTypeTest, EnumeratorsOfOneNameStayApart) {
  // C has one namespace for all enumerators: the second `None` takes its
  // enumeration's name too, in the definition and wherever a value of it
  // prints.
  build(R"(
enum class Shape : int { None, Round, Square };
enum class Color : int { None, Red, Blue };
struct Thing { Shape S; Color C; };
#define OUT extern "C" __declspec(dllexport) __declspec(noinline)
OUT void paint(Thing *T, Color C) { T->C = C; }
OUT void form(Thing *T, Shape S) { T->S = S; }
OUT void reset(Thing *T) {
  paint(T, Color::None);
  form(T, Shape::None);
  paint(T, Color::Blue);
  form(T, Shape::Square);
}
)");
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    const std::string Text = view("reset", Route);
    const std::string Body = body(Text);
    for (const char *Value : {"Blue)", "Square)", "None)"})
      EXPECT_NE(Body.find(Value), std::string::npos) << Value << Text;
    view("paint", Route);
    view("form", Route);
  }
}

TEST_F(PDBTypeTest, ConstantMembersCanBeWritten) {
  // A constructor writes the members its class calls `const`, which C lets
  // nobody do.
  build(R"(
struct Box {
  const int Fixed;
  int *const Slot;
  const short Pair[2];
  __declspec(dllexport) Box(int F, int *S);
};
Box::Box(int F, int *S)
    : Fixed(F), Slot(S), Pair{short(F), short(F + 1)} {}
extern "C" __declspec(dllexport) int keep(int *S) {
  Box B(3, S);
  return B.Fixed + *B.Slot;
}
)");
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    view("keep", Route);
    const std::string Text = view("??0Box@@QEAA@HPEAH@Z", Route);
    EXPECT_NE(Text.find("->Fixed = "), std::string::npos) << Text;
    EXPECT_NE(Text.find("->Slot = "), std::string::npos) << Text;
  }
}

TEST_F(PDBTypeTest, EveryPartOfAPackHasAName) {
  // A parameter pack gives each of its parts the pack's name, which only one
  // parameter of a C function can have.
  build(R"(
struct Sum {
  int Total, Last;
  template <class... Args> int add(Args... args);
};
template <class... Args>
__declspec(noinline) int Sum::add(Args... args) {
  Total = (0 + ... + (int)args);
  return Last;
}
extern "C" __declspec(dllexport) int use(Sum *S) {
  return S->add(1, 'x', 3L) + S->add(S->Total);
}
)");
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    view("use", Route);
    const std::string Text = view("??$add@HDJ@Sum@@QEAAHHDJ@Z", Route);
    EXPECT_NE(Text.find("args_2"), std::string::npos) << Text;
  }
}

TEST_F(PDBTypeTest, AMembersAddressIsTheMembers) {
  // An empty base takes no room, so its address is that of the member there.
  // The callee's type is not that member's.
  build(R"(
struct None {};
struct Item { int A, B; };
struct Wrapped : None { Item First, Second; };
struct Outer { int Tag; Wrapped W; };
struct Late : Item, None { int C; };
struct Whole { long long Head; Late L; };
#define OUT __declspec(noinline)
OUT int takeItem(Item *I) { return I->B; }
volatile void *Last;
OUT int takeNone(None *E) { Last = E; return 1; }
OUT int takeInt(int *E) { return *E; }
OUT int takeWrapped(Wrapped *W) { return W->Second.A; }
OUT int takeLate(Late *L) { return L->C; }
#define API extern "C" __declspec(dllexport)
API int members(Outer *O) {
  return takeItem(&O->W.First) + takeNone(&O->W) + takeWrapped(&O->W) +
         takeItem(&O->W.Second);
}
API int item(Outer *O) { return takeItem(&O->W.First); }
API int none(Outer *O) { return takeNone(&O->W) + 1; }
API int number(Outer *O) { return takeInt(&O->W.Second.A) + 1; }
API int base(Whole *W) { return takeItem(&W->L) + 1; }
API int second(Whole *W) { return takeNone(&W->L) + 1; }
API int late(Whole *W) { return takeLate(&W->L) + 1; }
)");
  for (const std::string Route : Routes)
    for (const char *Function :
         {"members", "item", "none", "number", "base", "second", "late"}) {
      SCOPED_TRACE(Function + Route);
      view(Function, Route);
    }
}

TEST_F(PDBTypeTest, AFrameMemberIsWhatItsRecordDeclares) {
  // A list on the stack is part of the frame's record, which holds its
  // pointers as integers: a local that keeps one of them has a pointer's type.
  build(R"(
struct Item { short A; char B[2]; };
struct List { Item *First, *Last, *End; };
static Item Room[64];
extern "C" __declspec(noinline) void grow(List *L, const Item *Value) {
  long long N = L->Last - L->First;
  if (!L->First)
    L->First = Room;
  L->First[N] = *Value;
  L->Last = L->First + N + 1;
  L->End = L->First + (N + 1) * 2;
}
extern "C" __declspec(dllexport) int keeps(const char *S, const char *E) {
  List L = {0, 0, 0};
  Item *Last = 0, *End = 0;
  for (; S != E; ++S) {
    Item X = {*S, {1, 2}};
    if (Last == End) {
      grow(&L, &X);
      Last = L.Last;
      End = L.End;
    } else {
      *Last++ = X;
      L.Last = Last;
    }
  }
  int Sum = 0;
  for (Item *I = L.First; I != Last; ++I)
    Sum = Sum * 3 + I->A;
  return Sum;
}
)");
  if (HasFailure())
    return;
  const std::string Main = R"(
#include <stdint.h>
typedef struct { short A; char B[2]; } Item;
typedef struct { Item *First, *Last, *End; } List;
static Item Room[64];
void grow(List *L, const Item *Value) {
  int64_t N = L->Last - L->First;
  if (!L->First)
    L->First = Room;
  L->First[N] = *Value;
  L->Last = L->First + N + 1;
  L->End = L->First + (N + 1) * 2;
}
int keeps(const char *, const char *);
int main(void) {
  const char Text[] = {5, -3, 9, 0, 7, 1, -1, 4, 2};
  int Sum = 0;
  for (int N = 0; N < 9; ++N)
    Sum = Sum * 3 + Text[N];
  return keeps(Text, Text + 9) != Sum || keeps(Text, Text);
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"keeps"}, Main, Route);
  }
}

TEST_F(PDBTypeTest, ALocalHoldsEveryValueItIsGiven) {
  // One register takes a call's enumeration on one way and a value of twice
  // its width on another.  Its local has room for both.
  build(R"(
enum Kind { None, Some = 5, More };
struct Node { Node *Next; long long Big; Kind K; };
extern "C" {
#define API __declspec(dllexport)
__declspec(noinline) Kind kindOf(Node *N) { return N->Big > 3 ? Some : More; }
__declspec(noinline) Node *nextOf(Node *N) { return N->Next; }
#define NAKED API __attribute__((naked))
NAKED long long member(Node *, int) {
  __asm__("testl %edx, %edx\n"
          "je 1f\n"
          "subq $40, %rsp\n"
          "callq kindOf\n"
          "addq $40, %rsp\n"
          "jmp 2f\n"
          "1: movq 8(%rcx), %rax\n"
          "2: retq");
}
NAKED void *result(Node *, int) {
  __asm__("subq $40, %rsp\n"
          "testl %edx, %edx\n"
          "jne 1f\n"
          "callq nextOf\n"
          "jmp 2f\n"
          "1: callq kindOf\n"
          "2: addq $40, %rsp\n"
          "retq");
}
API void only(Node *N, Node *Out) {
  if (Node *P = N->Next)
    P->Big = 1;
  Out->K = kindOf(N);
}
}
)");
  const std::string Main = R"(
typedef struct Node { struct Node *Next; long long Big; int K; } Node;
long long member(Node *, int);
void *result(Node *, int), only(Node *, Node *);
int kindOf(Node *N) { return N->Big > 3 ? 5 : 6; }
Node *nextOf(Node *N) { return N->Next; }
int main(void) {
  Node Next = {0, 0, 0}, N = {&Next, 1ll << 40, 0}, Out = {0, 0, 0};
  if (member(&N, 0) != 1ll << 40 || member(&N, 1) != 5)
    return 1;
  if (result(&N, 0) != &Next || result(&N, 1) != (void *)5)
    return 2;
  only(&N, &Out);
  return Out.K == 5 && Next.Big == 1 ? 0 : 3;
}
)";
  for (const char *Route : Routes)
    runViews({"member", "result", "only"}, Main, Route);
  // One that takes nothing else has the type the call returns.
  EXPECT_NE(view("only").find("    Kind v"), std::string::npos) << view("only");
}

TEST_F(PDBTypeTest, AnElementsPointerMemberIsAPointer) {
  // A local that indexes what the member points to by hand is an integer, and
  // takes the pointer's address.
  build(R"(
struct Item { Item *Next; int Key; };
struct Bucket { Item **Items; long long Count; };
struct Map { Bucket *Buckets; unsigned long long Mask; };
extern "C" {
#define API __declspec(dllexport)
__declspec(noinline) int keyOf(Item *I) { return I ? I->Key : 0; }
API int picks(Map *M, unsigned long long H, long long I) {
  Item **Items = M->Buckets[H & M->Mask].Items;
  int Sum = keyOf(Items[I]);
  Items[I] = Items[I + 1];
  for (Item **P = Items + I; P != Items + I + 3; ++P)
    Sum += (*P)->Key;
  return Sum;
}
API int erases(Map *M, unsigned long long H, long long At, long long N) {
  Item **Items = M->Buckets[(H ^ N) & M->Mask].Items;
  Item *Gone = Items[At];
  for (Item **P = Items + (N - 1); P != Items + At; --P) {
    Item *Moved = *P;
    *P = Gone;
    Gone = Moved;
  }
  return keyOf(Gone);
}
}
)");
  const std::string Main = R"(
typedef struct Item { struct Item *Next; int Key; } Item;
typedef struct Bucket { Item **Items; long long Count; } Bucket;
typedef struct Map { Bucket *Buckets; unsigned long long Mask; } Map;
int keyOf(Item *I) { return I ? I->Key : 0; }
int picks(Map *, unsigned long long, long long);
int erases(Map *, unsigned long long, long long, long long);
int main(void) {
  Item A = {0, 1}, B = {0, 20}, C = {0, 300}, D = {0, 4000};
  Item *Items[] = {&A, &B, &C, &D};
  Bucket Buckets[] = {{0, 0}, {Items, 4}};
  Map M = {Buckets, 1};
  if (picks(&M, 3, 0) != 1 + 20 + 20 + 300 || Items[0] != &B)
    return 1;
  Items[0] = &A;
  if (erases(&M, 5, 1, 4) != 300)
    return 2;
  return Items[1] == &B && Items[2] == &D && Items[3] == &B ? 0 : 3;
}
)";
  for (const char *Route : Routes)
    runViews({"picks", "erases"}, Main, Route);
}

TEST_F(PDBTypeTest, AHeadingsCharactersAreTypesOfC) {
  // C++ has these types of its own and C takes them from headers, which a
  // heading that alone names one of them needs too.
  build(R"(
extern "C" {
#define API __declspec(dllexport)
API int wide(int N, const wchar_t *Text) { return N + (Text != 0); }
API int two(int N, const char16_t *Text) { return N + (Text != 0); }
API int four(int N, const char32_t *Text) { return N + (Text != 0); }
API int flags(int N, bool *Flags) { return N + (Flags != 0); }
API int flag(bool Set, int N) { return N + (Set ? 3 : 4); }
API int calls(int N, int (*F)(bool, const wchar_t *)) { return N + (F != 0); }
}
)");
  const std::vector<std::pair<std::string, std::string>> Named = {
      {"wide", "wchar_t"}, {"two", "char16_t"}, {"four", "char32_t"},
      {"flags", "bool"},   {"flag", "bool"},    {"calls", ""}};
  for (const std::string Route : Routes)
    for (const auto &[Function, Type] : Named) {
      const std::string Text = view(Function, Route);
      if (Route.empty())
        EXPECT_NE(declaration(Text, Function).find(Type), std::string::npos)
            << Text;
    }
}

TEST_F(PDBTypeTest, AnIntegerPlaceTakesAPointersAddress) {
  // The places are numbers: an element of an array of pointers and the address
  // of a member are stored in them as the numbers they are, also the member of
  // what a call returned.
  build(R"(
struct Item { long long Key; Item *Next; };
struct Bucket { Item **Items; long long Count; };
struct Map { Bucket Buckets[2]; long long Mask; };
extern "C" {
#define API __declspec(dllexport)
__declspec(noinline) long long sum(const long long *Values) {
  return *(const long long *)Values[0] + *(const long long *)Values[1];
}
API void element(long long *Out, Map *M, long long I) {
  Out[I + 1] = reinterpret_cast<long long>(M->Buckets[1].Items[I]);
}
API void through(long long *Out, Item **Items, long long I) {
  Out[I + 1] = reinterpret_cast<long long>(Items[I]);
}
API long long members(Map *M) {
  const long long Values[] = {reinterpret_cast<long long>(&M->Mask),
                              reinterpret_cast<long long>(&M->Buckets[1].Count)};
  return sum(Values);
}
struct Spot { long long Where, Count; };
__declspec(noinline) Item *find(Map *M, long long Key) {
  return M->Buckets[1].Items[Key];
}
__declspec(noinline) long long reads(const Spot *S) {
  return *reinterpret_cast<Item *const *>(S->Where) ? S->Count : -1;
}
API long long returned(Map *M, long long Count, int N) {
  Item *None = nullptr;
  long long Sum = 0;
  for (int I = 0; I < N; ++I) {
    Spot S;
    S.Count = Count;
    if (Item *Found = find(M, I)) {
      S.Where = reinterpret_cast<long long>(&Found->Next);
      __asm__ volatile("# found" ::: "memory");
    } else {
      S.Where = reinterpret_cast<long long>(&None);
      __asm__ volatile("# none" ::: "memory");
    }
    Sum += reads(&S);
  }
  return Sum;
}
}
)");
  const std::string Main = R"(
typedef struct Item { long long Key; struct Item *Next; } Item;
typedef struct Bucket { Item **Items; long long Count; } Bucket;
typedef struct Map { Bucket Buckets[2]; long long Mask; } Map;
typedef struct Spot { long long Where, Count; } Spot;
long long sum(const long long *V) {
  return *(const long long *)V[0] + *(const long long *)V[1];
}
Item *find(Map *M, long long Key) { return M->Buckets[1].Items[Key]; }
long long reads(const Spot *S) { return *(Item **)S->Where ? S->Count : -1; }
void element(long long *, Map *, long long);
void through(long long *, Item **, long long);
long long members(Map *);
long long returned(Map *, long long, int);
int main(void) {
  Item A = {1, 0}, B = {20, &A};
  Item *Items[] = {&A, &B, 0};
  Map M = {{{0, 5}, {Items, 700}}, 3};
  long long Out[3] = {0, 0, 0};
  element(Out, &M, 1);
  through(Out, Items, 0);
  return Out[0] || Out[1] != (long long)&A || Out[2] != (long long)&B ||
         members(&M) != 703 || returned(&M, 50, 3) != 48;
}
)";
  for (const char *Route : Routes)
    runViews({"element", "through", "members", "returned"}, Main, Route);
}

TEST_F(PDBTypeTest, ACastNamesADeclaredRecord) {
  // The routine's name states one parameter and its code reads two, so its
  // declaration does not state it; the calls convert to its type all the same.
  // No debug record of the caller tells of that type.
  build(R"(
struct Blob;
void stamp(Blob *Out);
__asm__(".text\n"
        ".globl \"?stamp@@YAXPEAUBlob@@@Z\"\n"
        "\"?stamp@@YAXPEAUBlob@@@Z\":\n"
        "  movq %rdx, (%rcx)\n"
        "  retq\n");
extern "C" __declspec(dllexport) long long stamps(void **Places, long long V) {
  stamp(static_cast<Blob *>(Places[V]));
  return V;
}
)",
        {"-g0"});
  for (const std::string Route : Routes)
    view("stamps", Route);
}

TEST_F(PDBTypeTest, TheRoomForAResultIsNoParameter) {
  // The address of the room for a result comes before the parameters, after a
  // method's object. Its members are the result's, and what follows it is the
  // first parameter, also where nothing reads another.
  build(R"(
struct Wide { long long A; int B, C; };
struct Shop {
  int Stock;
  __declspec(noinline) Wide made(int N) const { return {N, N + 1, 7}; }
  __declspec(noinline) Wide kept(int N) const { return {N, Stock, 7}; }
  __declspec(noinline) static Wide plain(int, int N) { return {N, N + 1, 7}; }
};
__declspec(noinline) Wide late(const Shop *S, int, const Wide *W) {
  return {W->A, W->C, S->Stock};
}
extern "C" __declspec(dllexport) int uses(const Shop *S, const Wide *W) {
  Wide A = S->made(3), B = S->kept(4), C = Shop::plain(1, 5);
  Wide D = late(S, 9, W);
  return (int)A.A + B.B * 10 + C.B * 100 + D.B * 1000 + D.C * 10000;
}
)");
  const std::string Main = R"(
typedef struct Wide { long long A; int B, C; } Wide;
int uses(int *, Wide *);
int main(void) {
  int Stock = 8;
  Wide W = {1, 2, 4};
  return uses(&Stock, &W) != 3 + 80 + 600 + 4000 + 80000;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    const std::string Text = image(Route);
    for (const std::string Heading :
         {"Wide* Shop_made(Shop* this, Wide* result, ",
          "Wide* Shop_kept(Shop* this, Wide* result, ",
          "Wide* Shop_plain(Wide* result, ",
          "Wide* late(Wide* result, Shop* S"})
      EXPECT_NE(Text.find(Heading), std::string::npos) << Heading << Text;
    runViews({}, Main, Route, {tmpFile("image.c").string()});
  }
}

TEST_F(PDBTypeTest, ARecordArrivesAsItsClassSays) {
  // A register holds the address of a record that is larger than it or that
  // has a copy constructor, and the bytes of any other.
  build(R"(
struct Big { long long A, B, C; };
struct Sink { short *Buffer; bool Failed; };
struct Node { int Key; Node *Next; };
struct Ref { Node *N; };
struct Pair { int X, Y; };
struct Owner { Node *N; Owner(const Owner &); };
Owner::Owner(const Owner &O) : N(O.N->Next) {}
extern "C" {
#define API __declspec(dllexport)
API long long sums(Big X, int N) { return X.A + X.C * N; }
API Sink puts2(const short *First, const short *Last, Sink Dest) {
  for (; First != Last; ++First)
    if (!Dest.Buffer || *First == -1)
      Dest.Failed = true;
    else
      *Dest.Buffer++ = *First;
  return Dest;
}
API int refs(Ref R) { return R.N->Key + R.N->Next->Key; }
API int pairs(Pair P) { return P.X * 10 + P.Y; }
API int owns(Owner O) { return O.N->Key + O.N->Next->Key; }
}
)");
  const std::string Main = R"(
typedef struct Big { long long A, B, C; } Big;
typedef struct Sink { short *Buffer; _Bool Failed; } Sink;
typedef struct Node { int Key; struct Node *Next; } Node;
typedef struct Owner { Node *N; } Owner;
long long sums(Big *, int);
Sink *puts2(Sink *, const short *, const short *, Sink *);
int refs(Node *);
int pairs(long long);
int owns(Owner *);
int main(void) {
  Big X = {1, 20, 300};
  if (sums(&X, 3) != 901)
    return 1;
  const short In[] = {5, -1, 7};
  short Out[3] = {0, 0, 0};
  Sink Dest = {Out, 0}, Result;
  if (puts2(&Result, In, In + 3, &Dest) != &Result || !Result.Failed ||
      Result.Buffer != Out + 2 || Out[0] != 5 || Out[1] != 7)
    return 2;
  Node B = {40, 0}, A = {2, &B};
  Owner O = {&A};
  if (refs(&A) != 42 || owns(&O) != 42)
    return 3;
  return pairs(7ll << 32 | 6) != 67;
}
)";
  for (const std::string Route : Routes) {
    runViews({"sums", "puts2", "refs", "pairs", "owns"}, Main, Route);
    for (const auto &[Function, Parameter] :
         std::vector<std::pair<std::string, std::string>>{
             {"sums", "Big* X"},
             {"puts2", "Sink* Dest"},
             {"refs", "Node* R_N"},
             {"pairs", " P)"},
             {"owns", "Owner* O"}}) {
      const std::string Text = view(Function, Route);
      EXPECT_NE(declaration(Text, Function).find(Parameter), std::string::npos)
          << Text;
    }
    // The whole library's text agrees with itself.
    image(Route);
  }
}

TEST_F(PDBTypeTest, AnUnreadRecordIsDeclaredAsItArrives) {
  // Clang keeps no record of a parameter that nothing reads.  A record larger
  // than a register is an address all the same; whether a small class with a
  // copy constructor is one or its bytes, nothing says.
  build(R"(
struct Big { long long A, B; int C; };
struct Token {
  int *Count;
  Token(int *C) : Count(C) {}
  Token(const Token &T) : Count(T.Count) {}
};
extern "C" {
#define API __declspec(dllexport) __declspec(noinline)
API int fifth(int A, int B, int C, int D, Big X) { return A + B * C - D; }
API int fifths(int A) { return fifth(A, 2, 3, 4, {A, 5, 6}) + 1; }
API int ignores(Token T, int N) { return N * 3; }
API int ignored(int *Count, int N) { return ignores(Token(Count), N) + 1; }
}
)");
  const std::string Main = R"(
int fifths(int);
int ignored(int *, int);
int main(void) {
  int Count = 1;
  return fifths(7) != 10 || ignored(&Count, 4) != 13;
}
)";
  for (const std::string Route : Routes) {
    runViews({"fifth", "fifths", "ignores", "ignored"}, Main, Route);
    const std::string Ignores = declaration(view("ignores", Route), "ignores");
    EXPECT_EQ(Ignores.find("int32_t*"), std::string::npos) << Ignores;
    image(Route);
  }
  // LLVM C leaves out what follows the last parameter it reads.
  const std::string Fifth = declaration(view("fifth"), "fifth");
  EXPECT_NE(Fifth.find("Big*"), std::string::npos) << Fifth;
}

TEST_F(PDBTypeTest, AnEnumerationHasNoMembers) {
  // One byte of a member that is an enumeration is none of its enumerators,
  // whose values are no offsets.
  build(R"(
enum Mode : int { Idle, Busy, Broken = 256 };
struct Unit { long long Id; Mode State; };
extern "C" {
__declspec(dllexport) int busy(Unit *U) { return (U->State & Busy) ? 5 : 6; }
__declspec(dllexport) int second(Unit *U) {
  return reinterpret_cast<unsigned char *>(&U->State)[1];
}
}
)");
  const std::string Main = R"(
struct Unit { long long Id; int State; };
int busy(void *);
int second(void *);
int main(void) {
  struct Unit U = {7, 257};
  if (busy(&U) != 5 || second(&U) != 1)
    return 1;
  U.State = 512;
  return busy(&U) != 6 || second(&U) != 2;
}
)";
  for (const std::string Route : Routes)
    runViews({"busy", "second"}, Main, Route);
}

TEST_F(PDBTypeTest, BytesReadAsAPointerAreConverted) {
  // A member that is an array is read by its bytes, as an integer, which C
  // does not take for the pointer that a call passes.
  build(R"(
struct Node { int Key; };
struct Slot { long long Id; alignas(8) unsigned char Bytes[8]; };
extern "C" {
__declspec(dllexport) __declspec(noinline) void mark(Node *N) { N->Key += 3; }
__declspec(dllexport) void marks(Slot *S) {
  mark(*reinterpret_cast<Node **>(S->Bytes));
}
}
)");
  const std::string Main = R"(
struct Slot { long long Id; int *Key; };
void marks(void *);
int main(void) {
  int Key = 4;
  struct Slot S = {1, &Key};
  marks(&S);
  return Key != 7;
}
)";
  for (const std::string Route : Routes)
    runViews({"mark", "marks"}, Main, Route);
}

TEST_F(PDBTypeTest, ADestructorNoPublicNamesReturnsNothing) {
  // Only the PDB names what is local to a module, in words.  The flag that
  // the clean-up tests is still in the result's register after the call.
  build(R"(
__declspec(dllexport) int spend(int *C) {
  struct Local {
    int *Count;
    int Step;
    __attribute__((noinline, used)) ~Local() { *Count += Step; }
  };
  Local L{C, 5};
  return *C;
}
extern "C" __attribute__((naked)) __declspec(dllexport) void release(void *) {
  __asm__("subq $40, %rsp\n"
          "movl 12(%rcx), %eax\n"
          "andl $1, %eax\n"
          "testl %eax, %eax\n"
          "je 1f\n"
          "andl $-2, 12(%rcx)\n"
          "callq \"??1Local@?1??spend@@YAHPEAH@Z@QEAA@XZ\"\n"
          "1: addq $40, %rsp\n"
          "retq");
}
)");
  for (const std::string Route : Routes)
    view("release", Route);
}

TEST_F(PDBTypeTest, AnAddressReturnedAsANumberIsAPointer) {
  // Its declaration says that the call returns a number, and the pointer that
  // the caller makes of it is all the result is used for.
  build(R"(
struct Item { int A, B; };
extern "C" {
#define OUT __declspec(noinline)
#define API __declspec(dllexport)
OUT long long read_other_slot(void **Places) { return (long long)Places[1]; }
OUT int takes(Item *I) { return I->A * 3 + I->B; }
API int slot(void **Places) { return takes((Item *)read_other_slot(Places)); }
API long long both(void **Places) {
  long long V = read_other_slot(Places);
  return takes((Item *)V) + V;
}
}
)");
  if (HasFailure())
    return;
  for (const std::string Route : Routes)
    runViews({"slot", "both"}, R"(
typedef struct { int A, B; } Item;
long long read_other_slot(void **Places) { return (long long)Places[1]; }
int takes(Item *I) { return I->A * 3 + I->B; }
int slot(void **);
long long both(void **);
int main(void) {
  Item One = {5, 7};
  void *Places[] = {0, &One};
  return slot(Places) != 22 || both(Places) != 22 + (long long)&One;
}
)",
             Route);
}

TEST_F(PDBTypeTest, AnIntegerArgumentTakesAMembersBits) {
  // The callee takes an integer. Its caller loads a floating member's bits for
  // it, where C would convert the member's value.
  build(R"(
struct Point { float X, Y; };
struct Shape { Point *At; Point Own; double Wide; float Row[4]; int Count; };
extern "C" {
int _fltused = 1;
#define OUT __declspec(noinline)
#define API __declspec(dllexport)
#define BITS(V) (*(unsigned *)&(V))
OUT void one(Shape *S, unsigned A) { S->Count += (int)(A >> 20); }
OUT void two(Shape *S, unsigned A, unsigned B) {
  S->Count += (int)(A >> 20) - (int)(B >> 21);
}
OUT void wide(Shape *S, unsigned long long A) { S->Count += (int)(A >> 52); }
API void own(Shape *S) { one(S, BITS(S->Own.X)); }
API void deep(Shape *S) { one(S, BITS(S->At->Y)); }
API void row(Shape *S) { one(S, BITS(S->Row[2])); }
API void both(Shape *S, Shape *T) { two(S, BITS(T->Own.X), BITS(T->Own.Y)); }
API void whole(Shape *S) { wide(S, *(unsigned long long *)&S->Wide); }
}
)");
  const std::string Main = R"(
typedef struct { float X, Y; } Point;
typedef struct { Point *At, Own; double Wide; float Row[4]; int Count; } Shape;
void one(Shape *S, unsigned A) { S->Count += (int)(A >> 20); }
void two(Shape *S, unsigned A, unsigned B) {
  S->Count += (int)(A >> 20) - (int)(B >> 21);
}
void wide(Shape *S, unsigned long long A) { S->Count += (int)(A >> 52); }
void own(Shape *), deep(Shape *), row(Shape *), both(Shape *, Shape *);
void whole(Shape *);
int main(void) {
  Point At = {1.5f, -6.25f};
  Shape S = {&At, {2.5f, 0.375f}, 12.0, {1, 2, 3, 4}, 0};
  own(&S);
  if (S.Count != 0x40200000 >> 20)
    return 1;
  S.Count = 0, deep(&S);
  if (S.Count != 0xC0C80000u >> 20)
    return 2;
  S.Count = 0, row(&S);
  if (S.Count != 0x40400000 >> 20)
    return 3;
  S.Count = 0, both(&S, &S);
  if (S.Count != (0x40200000 >> 20) - (0x3EC00000 >> 21))
    return 4;
  S.Count = 0, whole(&S);
  return S.Count != 0x402 ? 5 : 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"own", "deep", "row", "both", "whole"}, Main, Route);
  }
}

TEST_F(PDBTypeTest, AnIntegerArgumentTakesAnExpressionsBits) {
  // The same for a number the caller has just computed, whether the callee
  // takes its bits as an integer, as an enumeration or as an address.
  build(R"(
enum Kind : int { None, One };
extern "C" {
int _fltused = 1;
#define OUT __declspec(noinline)
#define API __declspec(dllexport)
OUT long long takelong(long long Bits) { return Bits * 3 + 1; }
OUT int takeint(int Bits) { return Bits * 5 + 1; }
OUT int takekind(Kind K) { return (int)K * 3; }
OUT char *takeplace(char *At) { return At + 9; }
API long long sumlong(double X, double Y) {
  return takelong(__builtin_bit_cast(long long, X + Y)) + 1;
}
API int sumint(float X, float Y) {
  return takeint(__builtin_bit_cast(int, X + Y)) + 1;
}
API int sumkind(float X, float Y) {
  return takekind(__builtin_bit_cast(Kind, X + Y)) + 1;
}
API char *sumplace(double X, double Y) {
  return takeplace(__builtin_bit_cast(char *, X + Y)) + 1;
}
}
)");
  const std::string Main = R"(
long long takelong(unsigned long long Bits) { return Bits * 3 + 1; }
int takeint(unsigned Bits) { return Bits * 5 + 1; }
int takekind(unsigned Bits) { return Bits * 3; }
char *takeplace(char *At) { return At + 9; }
long long sumlong(double, double);
int sumint(float, float), sumkind(float, float);
char *sumplace(double, double);
int main(void) {
  union { double Number; unsigned long long Bits; char *At; } Wide;
  union { float Number; unsigned Bits; } Narrow;
  Wide.Number = 1.25 + 2.5;
  Narrow.Number = 1.25f + 2.5f;
  if (sumlong(1.25, 2.5) != (long long)(Wide.Bits * 3 + 2))
    return 1;
  if (sumint(1.25f, 2.5f) != (int)(Narrow.Bits * 5 + 2))
    return 2;
  if (sumkind(1.25f, 2.5f) != (int)(Narrow.Bits * 3 + 1))
    return 3;
  return sumplace(1.25, 2.5) != Wide.At + 10 ? 4 : 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"sumlong", "sumint", "sumkind", "sumplace"}, Main, Route);
  }
}

TEST_F(PDBTypeTest, ANumberKnownOnOneWayKeepsItsBits) {
  // A register holds a number on one way, and what a call left on the other,
  // which does not read it. The local that carries it is a number: its bits
  // are not converted when it is set, nor when it is read.
  build(R"(
extern "C" {
int _fltused = 1;
#define API __declspec(dllexport)
int Seen;
__declspec(noinline) void other(int K) { Seen = K; }
API __attribute__((naked)) double chosen(double, int) {
  __asm__("pushq %rbx\n"
          "subq $48, %rsp\n"
          "movl %edx, %ebx\n"
          "movsd %xmm0, 32(%rsp)\n"
          "cmpl $3, %ebx\n"
          "jle 1f\n"
          "movapd %xmm0, %xmm5\n"
          "addsd %xmm0, %xmm5\n"
          "jmp 2f\n"
          "1: movl %ebx, %ecx\n"
          "callq other\n"
          "2: movsd 32(%rsp), %xmm0\n"
          "cmpl $3, %ebx\n"
          "jle 3f\n"
          "mulsd %xmm5, %xmm0\n"
          "addsd %xmm5, %xmm0\n"
          "3: addq $48, %rsp\n"
          "popq %rbx\n"
          "retq");
}
}
)");
  // The integer of these numbers' bits has more digits than a double.
  const std::string Main = R"(
double chosen(double, int);
void other(int K) {}
int main(void) {
  volatile double A = 1.1;
  double Twice = A + A;
  return chosen(A, 4) != A * Twice + Twice || chosen(A, 2) != A;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"chosen"}, Main, Route);
  }
}

TEST_F(PDBTypeTest, ABooleanIsTheLowByteOfItsRegister) {
  // Above it the register has what an earlier value left there, which C's
  // conversion to a boolean would read too.
  build(R"(
extern "C" {
#define API __declspec(dllexport) __attribute__((naked))
struct Reader { const unsigned char *At; };
struct Flags { bool First, Second; };
int Seen;
__declspec(noinline) __declspec(dllexport) void take(bool B) { Seen = B; }
API bool next(unsigned char *Out, Reader *R, const unsigned char *End) {
  __asm__("movq (%rdx), %rax\n"
          "cmpq %r8, %rax\n"
          "jae 1f\n"
          "movzbl (%rax), %r8d\n"
          "incq %rax\n"
          "movq %rax, (%rdx)\n"
          "movb %r8b, (%rcx)\n"
          "movb $1, %al\n"
          "retq\n"
          "1: xorb %al, %al\n"
          "retq");
}
API bool differs(int *A, int *B) {
  __asm__("movl (%rcx), %eax\n"
          "cmpl (%rdx), %eax\n"
          "setne %al\n"
          "retq");
}
API bool odd(int *A) {
  __asm__("movl (%rcx), %eax\n"
          "andb $1, %al\n"
          "retq");
}
API bool sums(char A, char B) {
  __asm__("addb %dl, %cl\n"
          "movl %ecx, %eax\n"
          "retq");
}
API void keep(Flags *F, int *A) {
  __asm__("movl (%rdx), %eax\n"
          "andb $1, %al\n"
          "movb %al, 1(%rcx)\n"
          "retq");
}
API void pass(int *A) {
  __asm__("movl (%rcx), %ecx\n"
          "andb $1, %cl\n"
          "jmp take");
}
}
)");
  const std::string Main = R"(
typedef struct { const unsigned char *At; } Reader;
_Bool next(unsigned char *, Reader *, const unsigned char *);
_Bool differs(int *, int *), odd(int *), sums(char, char);
void keep(unsigned char *, int *), pass(int *);
int Taken = 2;
void take(_Bool B) { Taken = B; }
int main(void) {
  unsigned char In[2] = {7, 9}, Out = 0, Flags[2] = {5, 5};
  Reader R = {In};
  int A = 0x12345678, B = 0x12345678, C = 0x12345679;
  if (next(&Out, &R, In + 1) != 1 || Out != 7 || next(&Out, &R, In + 1) != 0)
    return 2;
  if (differs(&A, &B) != 0 || differs(&A, &C) != 1)
    return 3;
  if (odd(&A) != 0 || odd(&C) != 1)
    return 4;
  if (sums(-128, -128) != 0 || sums(1, 2) != 1)
    return 5;
  keep(Flags, &A);
  if (Flags[0] != 5 || Flags[1] != 0)
    return 6;
  pass(&A);
  return Taken != 0;
}
)";
  for (const std::string Route : Routes) {
    SCOPED_TRACE(Route);
    runViews({"next", "differs", "odd", "sums", "keep", "pass"}, Main, Route);
  }
}

TEST_F(PDBTypeTest, AFloatInTheFrameIsReadByItsBits) {
  // An integer operation on a float the frame holds takes the float's bits,
  // where C would convert its value.
  build(R"(
extern "C" {
int _fltused = 1;
#define API __declspec(dllexport)
#define BITS(V) (*(volatile int *)&(V))
#define LONGBITS(V) (*(volatile long long *)&(V))
__declspec(noinline) API float scaled(float A, float B) { return A * B; }
API int sum(float A, float B) {
  volatile float V = scaled(A, B), W = scaled(B, B);
  return BITS(V) + BITS(W);
}
API int below(float A, float B) {
  volatile float V = scaled(A, B), W = A;
  return BITS(V) < BITS(W);
}
API int zero(float A, float B) {
  volatile float V = scaled(A, B), W = scaled(B, B);
  return BITS(V) == 0 ? BITS(W) : 9;
}
API int negative(float A, float B) {
  volatile float V = scaled(A, B);
  return BITS(V) < 0;
}
API long long wide(double A, double B) {
  volatile double V = A * B, W = A - B;
  return LONGBITS(V) >> 52 ^ LONGBITS(W);
}
}
)");
  const std::string Main = R"(
float scaled(float, float);
int sum(float, float);
int below(float, float);
int zero(float, float);
int negative(float, float);
long long wide(double, double);
static int bits(float V) {
  int Bits;
  __builtin_memcpy(&Bits, &V, 4);
  return Bits;
}
static long long longBits(double V) {
  long long Bits;
  __builtin_memcpy(&Bits, &V, 8);
  return Bits;
}
int main(void) {
  if (sum(0.5f, 0.75f) != bits(0.375f) + bits(0.5625f))
    return 1;
  // The bits of the larger of two negative numbers are the lower ones.
  if (below(-1.0f, 2.0f) != 0 || below(-1.0f, 0.5f) != 1)
    return 2;
  // A negative zero has a bit, and a fraction rounds to no zero.
  if (zero(-1.0f, 0.0f) != 9 || zero(0.25f, 0.5f) != 9 ||
      zero(0.0f, 0.5f) != bits(0.25f))
    return 3;
  if (negative(-0.25f, 0.5f) != 1 || negative(0.25f, 0.5f) != 0)
    return 4;
  return wide(-3.0, 5.0) != (longBits(-15.0) >> 52 ^ longBits(-8.0));
}
)";
  for (const std::string Route : Routes)
    runViews({"scaled", "sum", "below", "zero", "negative", "wide"}, Main,
             Route);
}

TEST_F(PDBTypeTest, AVectorsRecordIsNotTheHeadersType) {
  // Microsoft's headers make a vector type a union, which its programs' PDBs
  // describe.  To the compiler of the text its own header's is another type.
  build(R"(
union alignas(16) __m128i {
  char ByteLane[16];
  long long WideLane[2];
};
struct Pair { __m128i A, B; };
extern "C" {
#define API __declspec(dllexport)
API long long sums(const __m128i *A, __m128i B) {
  __builtin_ia32_pause();
  return A->WideLane[0] * 10 + B.WideLane[1];
}
API __m128i *next(Pair *P) {
  __builtin_ia32_pause();
  return &P->B;
}
API long long both(Pair *P) { return sums(&P->B, P->A) + next(P)->ByteLane[0]; }
}
)");
  const std::string Main = R"(
typedef struct { long long Words[4]; } Pair;
long long sums(long long *, long long *), both(Pair *);
long long *next(Pair *);
int main(void) {
  Pair P = {{3, 5, 7, 9}};
  return sums(P.Words, P.Words + 2) != 39 || next(&P) != P.Words + 2 ||
         both(&P) != 82;
}
)";
  for (const std::string Route : Routes) {
    runViews({"sums", "next", "both"}, Main, Route);
    EXPECT_NE(image(Route).find("sums(union __m128i* A, union __m128i* B)"),
              std::string::npos);
  }
}
