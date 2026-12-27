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
