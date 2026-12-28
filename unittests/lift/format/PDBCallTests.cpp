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

#include <string>

using namespace neverd::pdb_view_test;

namespace {
class PDBCallTest : public PDBViewTest {};
} // namespace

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
