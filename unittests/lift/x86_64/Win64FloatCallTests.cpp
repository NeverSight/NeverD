//===- Win64FloatCallTests.cpp - Floats passed and returned by themselves -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A function's text alone declares the functions it calls.  C passes a float
// to one it knows nothing of as a double and takes the result from the integer
// register, so the declaration says which arguments and results are floating
// where the program came without debug information too.  Each test links a
// small library, drops its PDB, and has the host run the texts of a function
// and of those it calls together, each compiled by itself.
//
//===----------------------------------------------------------------------===//

#include "../format/PDBViewFixture.h"
#include "gtest/gtest.h"

#include <string>

using namespace neverd::pdb_view_test;

namespace {
class Win64FloatCallTest : public PDBViewTest {
protected:
  void SetUp() override {
    PDBViewTest::SetUp();
    KeepsPDB = false;
  }
};

const std::string Prologue = R"(
extern "C" int _fltused = 1;
#define API extern "C" __declspec(dllexport) __declspec(noinline)
)";
} // namespace

TEST_F(Win64FloatCallTest, ACallPassesAndTakesTheFloatsOfItsCallee) {
  build(Prologue + R"(
API double twice(double X) { return X + X; }
API float product(float X, float Y) { return X * Y; }
API double fetch(double *P, int I) { return P[I]; }
API float fetchsmall(float *P, int I) { return P[I]; }
API double usetwice(double X) { return twice(X * X) + X; }
API float useproduct(float X) { return product(X + X, X) * X; }
API double usefetch(double *P, int I) { return fetch(P, I + 1) * P[0]; }
API float usefetchsmall(float *P, int I) {
  return fetchsmall(P, I + 1) * P[0];
}
)");
  for (const char *Route : Routes)
    runViews({"twice", "product", "fetch", "fetchsmall", "usetwice",
              "useproduct", "usefetch", "usefetchsmall"},
             R"(
double usetwice(double X);
float useproduct(float X);
double usefetch(double *P, int I);
float usefetchsmall(float *P, int I);
int main(void) {
  double P[3] = {0.5, 3, 7};
  float Q[3] = {0.25f, 3, 9};
  return !(usetwice(1.5) == 6 && useproduct(1.5f) == 6.75f &&
           usefetch(P, 1) == 3.5 && usefetchsmall(Q, 0) == 0.75f);
}
)",
             Route);
}

TEST_F(Win64FloatCallTest, ACallTakesAnIntegerOrNothingOfFloats) {
  // What the callee leaves in the vector register is no result.
  build(Prologue + R"(
API long long whole(double X, int N) { return (long long)(X + X) + N; }
API void put(float X, float *Out) { *Out = X + X; }
API long long usewhole(double X) { return whole(X * X, 7) * 3; }
API float useput(float X) {
  float R[2];
  put(X * X, R);
  return R[0] + X;
}
)");
  for (const char *Route : Routes)
    runViews({"whole", "put", "usewhole", "useput"},
             R"(
long long usewhole(double X);
float useput(float X);
int main(void) { return !(usewhole(1.5) == 33 && useput(1.5f) == 6); }
)",
             Route);
}

TEST_F(Win64FloatCallTest, AForwardersResultIsItsCallees) {
  // Its own body computes no float after the call.
  build(Prologue + R"(
API double twice(double X) { return X + X; }
API double pass(double X) { return twice(X * X); }
API double usepass(double X) { return pass(X + X) + X; }
)");
  for (const char *Route : Routes)
    runViews({"twice", "pass", "usepass"},
             R"(
double usepass(double X);
int main(void) { return usepass(1.5) != 19.5; }
)",
             Route);
}
