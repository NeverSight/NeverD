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
