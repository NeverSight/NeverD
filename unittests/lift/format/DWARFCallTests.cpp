//===- DWARFCallTests.cpp - How a DWARF says its functions are called -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The type a DWARF gives a function says which registers pass its arguments,
/// whatever the machine code left in others.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

class DWARFCallTest : public NeverDLiftTest {
protected:
  /// Compiles \p Source to an object, which loads without being linked first.
  void build(const std::string &Source) {
    std::ofstream(tmpFile("calls.c")) << Source;
    const auto Compiled =
        exec(NEVERD_TEST_CLANG,
             {"-target", "x86_64-linux-gnu", "-O2", "-g", "-c",
              tmpFile("calls.c").string(), "-o", tmpFile("calls.o").string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  }

  /// The definition \p Function has in its own view.
  std::string view(const std::string &Function, const std::string &Route) {
    const auto C = tmpFile(Function + ".c");
    std::vector<std::string> Arguments = {"decompile", "--func", Function, "-o",
                                          C.string()};
    if (!Route.empty())
      Arguments.push_back(Route);
    Arguments.push_back(tmpFile("calls.o").string());
    const auto Decompiled = exec(ndBin(), Arguments);
    EXPECT_TRUE(Decompiled.ok()) << Function << Route << Decompiled.err;
    std::ifstream Input(C);
    const std::string Text((std::istreambuf_iterator<char>(Input)), {});
    size_t Heading = 0;
    for (size_t Line = 0, End; Line < Text.size(); Line = End + 1) {
      End = std::min(Text.find('\n', Line), Text.size());
      if (Text[Line] != ' ' && End - Line > 3 &&
          Text.compare(End - 3, 3, ") {") == 0)
        Heading = Line;
    }
    return Text.substr(Heading);
  }

  /// Checks that the views of \p Names run as the original functions in
  /// \p Main do, where the host can run them.
  void runViews(const std::vector<std::string> &Names, const std::string &Main,
                const std::string &Route) {
    for (const std::string &Name : Names) {
      const std::string Text = view(Name, Route);
      EXPECT_EQ(Text.find("trap"), std::string::npos) << Text;
    }
#if defined(__x86_64__) && !defined(_WIN32)
    std::ofstream(tmpFile("main.c")) << Main;
    std::vector<std::string> Host = {"-w", "-O1", "-fno-strict-aliasing",
                                     tmpFile("main.c").string()};
    for (const std::string &Name : Names)
      Host.push_back(tmpFile(Name + ".c").string());
    Host.insert(Host.end(), {"-o", tmpFile("run").string()});
    const auto Compiled = exec(NEVERD_TEST_CLANG, Host);
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;
    EXPECT_EQ(exec(tmpFile("run").string(), {}).exitCode, 0);
#endif
  }
};

TEST_F(DWARFCallTest, AnArgumentNobodyReadsNeedsNoValue) {
  // A compiler that sees the callee's body leaves out the setup of an argument
  // the body never reads.  What its register holds at the call is no parameter
  // of the caller, whose view alone runs with the original callees.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the object requires cross-target clang";
  const std::string Functions = R"(
typedef struct { int A, B; } Item;
OUT int adds(Item *I, int Unused, int N) { I->B += N; return I->A * N; }
OUT int reads(Item *I, int Used, int N) { I->B += N + Used; return I->A * N; }
OUT float weigh(Item *I, float Unused, float F) { I->B += 3; return F * (float)I->A; }
OUT double scale(double Unused, double F, int N) { return F * (double)N; }
API int tails(Item *I) { I->A = 3; return adds(I, 11, 9); }
API int after(Item *I, int N) { int S = adds(I, N, 5); return S + adds(I, S, 6); }
API int uses(Item *I, int Mine, int N) { return reads(I, Mine, N) + reads(I, N, 3); }
API float entry(Item *I) { return weigh(I, 9.0f, (float)I->B); }
API double first(const long *P) { return scale(3.0, (double)*P, (int)P[1]); }
)";
  build("#define OUT __attribute__((noinline))\n#define API\n" + Functions);
  if (HasFailure())
    return;
  const std::vector<std::string> Names = {"tails", "after", "uses", "entry",
                                          "first"};
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main +=
      "#define OUT __attribute__((noinline))\n#define API static\n" + Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
int tails(Item *), after(Item *, int), uses(Item *, int, int);
float entry(Item *);
double first(const long *);
int main(void) {
  for (int N = -9; N < 12; N += 3) {
    Item One = {N, N * 5 + 2}, Two = One;
    const long Wide[2] = {N * 0x3456789abL, N * 7 - 4};
    if (after(&One, N) != original_after(&Two, N) || One.B != Two.B)
      return 1;
    if (uses(&One, N, 7) != original_uses(&Two, N, 7) || One.B != Two.B)
      return 2;
    if (entry(&One) != original_entry(&Two) || One.B != Two.B)
      return 3;
    if (first(Wide) != original_first(Wide))
      return 4;
    if (tails(&One) != original_tails(&Two) || One.B != Two.B)
      return 5;
  }
  return 0;
}
)";
  for (const std::string Route : {"", "--llvm"}) {
    SCOPED_TRACE(Route);
    runViews(Names, Main, Route);
    for (const std::string &Name : Names) {
      const std::string Text = view(Name, Route);
      EXPECT_EQ(Text.find("arg"), std::string::npos) << Text;
    }
  }
}

TEST_F(DWARFCallTest, AStackArgumentNobodyReadsNeedsNoValue) {
  // As above, of the arguments past the registers, whose slots a caller leaves
  // as its frame held them.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the object requires cross-target clang";
  const std::string Functions = R"(
typedef struct { int A, B; } Item;
OUT int holes(Item *I, int B, int C, int D, int E, int F, int Unused, int H,
              int Last) {
  I->B += H;
  return I->A * B + C - D * E + F;
}
OUT int hands(Item *I, int B, int C, int D, int E, int F, int G, int H, int L) {
  I->A += 3;
  return holes(I, D, C, B, F, E, G, H, L);
}
OUT int takes(Item *I, int B, int C, int D, int E, int F, int G, int H) {
  I->B -= G;
  return I->A + B * C - D * E + F * H;
}
API int skips(Item *I, int N) {
  return holes(I, N, 2, 3, 4, N + 5, N * 5, N + 6, N * 7) + I->B;
}
API int handed(Item *I, int N) {
  return hands(I, 1, N, 3, 4, 5, N * 5, N + 6, N * 7) + I->B;
}
API int taken(Item *I, int N) {
  return takes(I, 1, 2, N, 4, 5, N * 5, N + 6) + I->B;
}
API int again(Item *I, int N) {
  int S = takes(I, 1, 2, 3, 4, 5, N, 7);
  return holes(I, S, 2, N, 4, 5, 9, S + 1, 8) + I->B;
}
)";
  build("#define OUT __attribute__((noinline))\n#define API\n" + Functions);
  if (HasFailure())
    return;
  const std::vector<std::string> Names = {"skips", "handed", "taken", "again"};
  std::string Main;
  for (const std::string &Name : Names)
    Main += "#define " + Name + " original_" + Name + "\n";
  Main +=
      "#define OUT __attribute__((noinline))\n#define API static\n" + Functions;
  for (const std::string &Name : Names)
    Main += "#undef " + Name + "\n";
  Main += R"(
int skips(Item *, int), handed(Item *, int), taken(Item *, int),
    again(Item *, int);
int main(void) {
  int (*const Views[])(Item *, int) = {skips, handed, taken, again};
  int (*const Originals[])(Item *, int) = {original_skips, original_handed,
                                           original_taken, original_again};
  for (int I = 0; I < 4; ++I)
    for (int N = -9; N < 12; N += 3) {
      Item One = {N, N * 5 + 2}, Two = One;
      if (Views[I](&One, N) != Originals[I](&Two, N) || One.A != Two.A ||
          One.B != Two.B)
        return I + 1;
    }
  return 0;
}
)";
  for (const std::string Route : {"", "--llvm"}) {
    SCOPED_TRACE(Route);
    runViews(Names, Main, Route);
  }
}

} // namespace
