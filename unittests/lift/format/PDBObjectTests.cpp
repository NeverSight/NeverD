//===- PDBObjectTests.cpp - Data objects with the types a PDB states ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A unit defines the data objects of a Windows program as its PDB declares
/// them: with their types and first values, whose members and elements the
/// code then names.
///
//===----------------------------------------------------------------------===//

#include "PDBViewFixture.h"
#include "gtest/gtest.h"

#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::pdb_view_test;

namespace {
using PDBObjectTest = PDBViewTest;

/// The types of the library below, which its caller in C has too.
constexpr const char *Types = R"(
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
enum Color { Red = 1, Green = 2, Blue = 4 };
struct Point { int X, Y; };
struct Item {
  const char *Name;
  int Id;
  enum Color Kind;
  struct Point At;
  double Weight;
};
struct Node { struct Node *Next; int Value; short Small; u8 Byte; };
union Either { int I; float F; u8 B[8]; };
struct Bits { u32 A : 3, B : 5; int C : 8; u32 D : 16; };
struct Mixed {
  struct Bits Flags;
  union Either One;
  struct Point Corners[3];
  float Scale;
  char Tag[12];
  void (*Run)(int);
};
)";

/// Objects of these types, public and static, and functions that read and
/// write them.
std::string library() {
  return std::string(Types) + R"(
extern "C" {
int _fltused = 1;
#define API __declspec(dllexport) __declspec(noinline)
int Runs;
API void run(int N) { Runs += N; }
API void other(int N) { Runs -= N; }
Item Items[] = {{"first", 1, Red, {1, 2}, 1.5},
                {"second", 2, Green, {3, 4}, 2.25},
                {"third", 3, Blue, {5, 6}, -0.125}};
Node Tail = {nullptr, 7, -3, 200};
Node Head = {&Tail, 5, 6, 7};
alignas(16) static Mixed State = {{5, 17, -4, 40000}, {42},  {{1, 2}, {3, 4}, {5, 6}},
                                  0.5f,               "tag", run};
static int Grid[3][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}};
static u16 Shorts[8] = {1, 2, 3, 4, 5, 6, 7, 65535};
static double Weights[4] = {0.5, -0.0, 2.5, 3.5};
static void (*Table[3])(int) = {run, other, run};
static Point Zero[5];
static wchar_t Wide[8] = L"wide";
static bool Ready;

API int member(void) { return State.Corners[1].Y + State.One.I + Head.Value; }
API int chain(void) { return Head.Next->Value + Head.Next->Small; }
API int element(int I) { return Items[I].Id + Items[I].At.Y; }
API double weigh(int I) { return Items[I].Weight * Weights[I & 3]; }
API int grid(int I, int J) { return Grid[I][J]; }
API int shorts(int I) { return Shorts[I] + Wide[I]; }
API void call(int I) { Table[I](I + 1); }
API void fill(int I, int V) {
  Zero[I].X = V;
  Zero[I].Y += V + 1;
  Zero[3].X = V;
}
API int sums(int I) { return Zero[I].X * 1000 + Zero[I].Y; }
API void change(int V) {
  State.Corners[2].X = V;
  State.Scale = V * 0.5f;
  State.Tag[1] = 'x';
  Tail.Small = (short)V;
  Ready = V > 3;
  Grid[2][3] = Shorts[7] = V;
  Weights[2] = V;
  Wide[1] = V;
  Table[0] = other;
}
API int bits(int V) {
  State.Flags.B = V;
  return State.Flags.C + State.Flags.D;
}
API int looks(int (*Use)(Point *, Node *, int *)) {
  return Use(&State.Corners[1], &Head, Grid[1]);
}
API void whole(Mixed *Into) { *Into = State; }
API int walks(void) {
  int Sum = 0;
  for (const Item &I : Items)
    Sum += I.Id * 10 + I.Kind + (I.Name[0] == 's');
  for (const Node *N = &Head; N; N = N->Next)
    Sum += N->Value;
  return Sum + Ready;
}
}
)";
}

/// Calls all of them, and says at which check the results differ.
std::string caller() {
  return std::string("#include <string.h>\n") + Types + R"(
extern int Runs;
int member(void), chain(void), element(int), grid(int, int), shorts(int);
double weigh(int);
void call(int), fill(int, int), change(int);
int sums(int), bits(int), looks(int (*)(struct Point *, struct Node *, int *));
void whole(struct Mixed *);
int walks(void);
static int use(struct Point *P, struct Node *N, int *G) {
  int Seen = P->X + P->Y * 10 + N->Next->Value * 100 + G[3] * 1000;
  P->Y += 5;
  G[2] += 7;
  return Seen;
}
int main(void) {
  struct Mixed Copy;
  if (member() != 51 || chain() != 4 || walks() != 80)
    return 1;
  if (element(0) != 3 || element(1) != 6 || element(2) != 9)
    return 2;
  if (weigh(0) != 0.75 || weigh(2) != -0.3125 || 1 / weigh(1) > 0)
    return 3;
  if (grid(0, 0) != 1 || grid(1, 2) != 7 || grid(2, 3) != 12)
    return 4;
  if (shorts(0) != 1 + 'w' || shorts(3) != 4 + 'e' || shorts(7) != 65535)
    return 5;
  if (looks(use) != 8743 || member() != 56 || grid(1, 2) != 14)
    return 6;
  whole(&Copy);
  if (Copy.Flags.A != 5 || Copy.Flags.B != 17 || Copy.One.I != 42 ||
      Copy.Corners[2].Y != 6 || Copy.Scale != 0.5f || strcmp(Copy.Tag, "tag"))
    return 7;
  Copy.Run(3);
  call(0), call(1), call(2);
  if (Runs != 3 + 1 - 2 + 3)
    return 8;
  change(9);
  call(0);
  whole(&Copy);
  if (Runs != 4 || Copy.Corners[2].X != 9 || Copy.Scale != 4.5f ||
      strcmp(Copy.Tag, "txg") || chain() != 16 || walks() != 81)
    return 9;
  if (grid(2, 3) != 9 || shorts(7) != 9 || weigh(2) != -1.125 ||
      shorts(1) != 2 + 9)
    return 10;
  if (bits(3) != 39996 || bits(30) != 39996)
    return 11;
  fill(1, 100), fill(1, 7), fill(4, -2);
  if (sums(1) != 7109 || sums(3) != -2000 || sums(4) != -2001 || sums(0))
    return 12;
  return 0;
}
)";
}

TEST_F(PDBObjectTest, ObjectsHaveTheirTypesAndFirstValues) {
  build(library());
  if (HasFailure())
    return;
  for (const std::string Route : Routes)
    runImage(caller(), Route);
}

// The code reaches an object's bytes by their address.  A view says which
// member or element of the declared object that is, for a fixed place and for
// one an index chooses.
TEST_F(PDBObjectTest, AViewNamesMembersAndElements) {
  build(library());
  if (HasFailure())
    return;
  struct {
    const char *Function;
    std::vector<const char *> Says;
  } const Views[] = {
      {"member",
       {"State.One.I", "State.Corners[1].Y", "Head.Value",
        ".Corners = { { .X = 1, .Y = 2 }, { .X = 3, .Y = 4 }, { .X = 5, .Y = "
        "6 } }",
        ".Flags = { .A = 5, .B = 0x11, .C = -4, .D = 40000 }",
        ".Scale = 0.5f, .Tag = \"tag\""}},
      {"chain", {"Head.Next->Small", "Head.Next->Value"}},
      {"grid", {"int32_t Grid[3][4] = { { 1, 2, 3, 4 }", "Grid[I][J]"}},
      {"weigh", {"].Weight * Weights["}},
      {"sums", {"Point Zero[5];", "].X", "].Y"}},
      {"call", {"&Table["}},
      {"change",
       {"State.Corners[2].X = V;", "State.Tag[1] = ", "Tail.Small = V;",
        "Grid[2][3] = ", "Shorts[7] = V;", "Weights[2] = ", "Ready = ",
        "uint16_t Wide[8] = u\"wide\";", "Table[0] = "}},
      // This one copies the record sixteen bytes at a time, from addresses
      // its instructions need aligned so.
      {"whole", {"_Alignas(16) Mixed State = {"}},
  };
  for (const auto &[Function, Says] : Views) {
    const std::string Text = view(Function);
    for (const char *Said : Says)
      EXPECT_NE(Text.find(Said), std::string::npos) << Said << "\n" << Text;
    EXPECT_EQ(Text.find("dword_"), std::string::npos) << Text;
  }
}

// A view of code that reads two places of a long table says no more of it. One
// that an index leads through the table has all of it.
TEST_F(PDBObjectTest, AViewOfALongTableHasThePartsItReads) {
  std::string Values;
  for (int I = 0; I != 600; ++I)
    Values += std::to_string(I * 3 + 1) + ", ";
  build("extern \"C\" {\n"
        "static int Long[600] = {" +
        Values +
        "};\n"
        "#define API __declspec(dllexport) __declspec(noinline)\n"
        "API int two(void) { return Long[5] - Long[500]; }\n"
        "API int any(int I) { return Long[I]; }\n"
        "API void put(int I, int V) { Long[I] = V; }\n"
        "}\n");
  if (HasFailure())
    return;
  const std::string Partial = "only the parts this unit reads are initialized";
  const std::string Two = view("two"), Any = view("any");
  EXPECT_NE(Two.find("int32_t Long[600] = {"), std::string::npos) << Two;
  EXPECT_NE(Two.find(Partial), std::string::npos) << Two;
  EXPECT_NE(Any.find("int32_t Long[600] = {"), std::string::npos) << Any;
  EXPECT_EQ(Any.find(Partial), std::string::npos) << Any;
  runViews({"two"},
           "int two(void);\n"
           "int main(void) { return two() != 16 - 1501; }\n",
           "");
  runViews({"any"},
           "int any(int);\n"
           "int main(void) {\n"
           "  for (int I = 0; I != 600; ++I)\n"
           "    if (any(I) != I * 3 + 1)\n"
           "      return 1;\n"
           "  return 0;\n"
           "}\n",
           "");
}
} // namespace
