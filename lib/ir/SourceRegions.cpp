//===- SourceRegions.cpp - Recover structured source regions --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Contract a CFG into sequences, choices and loops. An unfinished fragment
/// owns its entry, its complete statements, and one open path per successor.
/// A path includes the transfers *on* that edge. Only its destination can
/// change during contraction, never which condition runs those transfers.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/SourceRegions.h"

#include "neverd/ir/Limits.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <cassert>
#include <iterator>
#include <limits>
#include <utility>

namespace neverd::source_regions {
namespace {

using List = Region::List;
constexpr unsigned End = std::numeric_limits<unsigned>::max();

struct Path {
  unsigned To;
  List Code;
  explicit Path(unsigned To) : To(To) {}
};

struct Fragment {
  List Code;
  Test Condition;
  llvm::SmallVector<Path, 2> Paths;
  unsigned Incoming = 0;
  bool Switch = false;
  bool Live = true;
};

void append(List &Into, List &Suffix) { Into.splice(Into.end(), Suffix); }

bool unconditionalLoop(const Region &R) {
  return R.K == Region::Loop && R.Condition.K == Test::Constant &&
         !R.Condition.Invert;
}

bool assignLiterals(const Region &Y, const Region &N) {
  return Y.K == Region::Set && N.K == Region::Set && Y.Index == N.Index &&
         Y.Condition.K == Test::Constant && N.Condition.K == Test::Constant;
}

bool oppositeValues(const Region &Y, const Region &N) {
  return assignLiterals(Y, N) && Y.Condition.Invert != N.Condition.Invert;
}

void choice(List &Into, Test TestValue, List Yes, List No = {}) {
  if (Yes.empty() && !No.empty()) {
    std::swap(Yes, No);
    TestValue = TestValue.inverted();
  }
  // Even with no copies, testing an original condition can have effects.
  if (Yes.empty() && TestValue.K == Test::Flag)
    return;
  if (Yes.size() == 1 && No.size() == 1) {
    const auto &Y = Yes.front();
    const auto &N = No.front();
    if (oppositeValues(Y, N)) {
      Into.emplace_back(Region::Set, Y.Index).Condition =
          Y.Condition.Invert ? TestValue.inverted() : TestValue;
      return;
    }
  }
  auto &If = Into.emplace_back(Region::If);
  If.Condition = TestValue;
  If.Arms.resize(2);
  If.Arms[0] = std::move(Yes);
  If.Arms[1] = std::move(No);
}

void set(List &Into, unsigned Flag, bool Value) {
  Into.emplace_back(Region::Set, Flag).Condition = {Test::Constant, 0, !Value};
}

// Original statements and edge transfers cannot read or change a
// private decision introduced by this planner.
bool originalStep(const Region &Op) {
  return Op.K == Region::Copies || Op.K == Region::Body;
}

bool linearStep(const Region &Op) {
  return originalStep(Op) || Op.K == Region::Set;
}

// Independent value choices along one arm need not indent everything
// on the other arm. Keep their transfers on their own edges.
bool ladderExit(const List &Arm, bool Final = false) {
  return llvm::all_of(Arm, [Final](const Region &R) {
    // A post-test with a straight-line body is as shallow as a value
    // choice at the end of a ladder. Do not treat a loop as a cheap
    // early exit when choosing which arm to extend.
    if (Final && R.K == Region::DoWhile && R.Condition.K == Test::Branch)
      return llvm::all_of(R.Arms.front(), linearStep);
    return linearStep(R) || R.K == Region::Declare ||
           (R.K == Region::If && llvm::all_of(R.Arms, [](const List &Branch) {
              return llvm::all_of(Branch, linearStep);
            }));
  });
}

bool guardsNestedWork(const Region &R, unsigned Side) {
  const auto &Short = R.Arms[Side];
  const auto &Long = R.Arms[!Side];
  return llvm::any_of(Long,
                      [](const Region &Op) { return !Op.Arms.empty(); }) &&
         (llvm::all_of(Short, linearStep) ||
          (ladderExit(Short) && !ladderExit(Long)));
}

// A long series of optional actions followed by one shared continuation
// should not indent that continuation, duplicate it, or bury the last action
// dozens of levels deep.
std::optional<unsigned> ladderArm(const Region &R) {
  if (R.K != Region::If)
    return std::nullopt;
  for (unsigned Side : {0u, 1u})
    if (!R.Arms[Side].empty() && R.Arms[Side].back().K == Region::If &&
        ladderExit(R.Arms[!Side]))
      return Side;
  return std::nullopt;
}

// Before enclosing the arms in a switch or one-pass loop, preserve breaks
// to the original scope. Only the latter would also capture a continue.
// Call this before introducing the new scope's own breaks.
bool protectExits(List &Code, List::iterator At, unsigned &Flags,
                  llvm::function_ref<bool(size_t)> Resumes = nullptr) {
  const bool Loop = At->K != Region::Switch;
  llvm::SmallVector<std::pair<List *, List::iterator>, 4> Breaks;
  struct Scope {
    List *Arm;
    bool InSwitch;
  };
  llvm::SmallVector<Scope, 8> Pending;
  for (auto &Arm : At->Arms)
    Pending.push_back({&Arm, false});
  while (!Pending.empty()) {
    auto [Arm, InSwitch] = Pending.pop_back_val();
    for (auto I = Arm->begin(); I != Arm->end(); ++I) {
      if (Loop && I->K == Region::Continue)
        return false;
      if (I->K == Region::Break && !InSwitch)
        Breaks.emplace_back(Arm, I);
      // A nested loop owns both transfers. A switch owns only break;
      // a continue in a case would still reach the enclosing loop.
      if (I->K == Region::If || (Loop && I->K == Region::Switch))
        for (auto &A : I->Arms)
          Pending.push_back({&A, InSwitch || I->K == Region::Switch});
    }
  }
  if (Breaks.empty())
    return true;
  size_t Fallthroughs = 0;
  if (!Loop)
    for (size_t I = 0; I < At->Arms.size(); ++I)
      Fallthroughs += Resumes(I);
  if (!Loop && !Fallthroughs) {
    // Everywhere else returns or continues. Only the old outer breaks
    // can reach the end of the switch, so there is nothing to remember.
    Code.emplace(std::next(At), Region::Break);
    return true;
  }
  const unsigned Exit = Flags++;
  Code.emplace(At, Region::Declare, Exit);
  // Most cases can take the same outer exit. Set the default once
  // before the switch. An early break within a resuming case skips
  // the assignment at the end of that case.
  const bool UsuallyExit = !Loop && Breaks.size() > Fallthroughs;
  Code.emplace(At, Region::Set, Exit)->Condition = {Test::Constant, 0,
                                                    !UsuallyExit};
  if (UsuallyExit) {
    for (auto [I, Arm] : llvm::enumerate(At->Arms))
      if (Resumes(I))
        set(Arm, Exit, false);
  } else {
    for (auto &[Arm, Leave] : Breaks)
      Arm->emplace(Leave, Region::Set, Exit)->Condition = {Test::Constant};
  }
  auto TestExit = Code.emplace(std::next(At), Region::If);
  TestExit->Condition = {Test::Flag, Exit};
  TestExit->Arms.resize(2);
  TestExit->Arms[0].emplace_back(Region::Break);
  return true;
}

// Bounded look-ahead for a short ladder. Its final arm can contain a
// whole loop nest, but a shallow choice is clearer without a new scope.
bool deeplyNested(const List &Code, unsigned Depth) {
  if (Depth > limits::ir::kSourceRegionSectionDepth)
    return !Code.empty();
  for (const auto &R : Code)
    for (const auto &Arm : R.Arms)
      if (deeplyNested(Arm, Depth + 1))
        return true;
  return false;
}

void flattenLadder(List &Code, List::iterator At, unsigned &Flags,
                   unsigned Enclosing, bool SimpleOnly = false) {
  auto &R = *At;
  const Region *Next = &R;
  unsigned Depth = 1;
  while (auto Arm = ladderArm(*Next)) {
    const auto &Path = Next->Arms[*Arm];
    if (SimpleOnly &&
        !std::all_of(Path.begin(), std::prev(Path.end()), linearStep))
      return;
    ++Depth;
    Next = &Path.back();
  }
  if (Depth < limits::ir::kSourceRegionGuardDepth) {
    if (SimpleOnly || Depth == 1)
      return;
    auto Buried = [&](unsigned Side) {
      return guardsNestedWork(*Next, Side) &&
             deeplyNested(Next->Arms[!Side], Enclosing + Depth);
    };
    if (!Buried(0) && !Buried(1))
      return;
  } else if (SimpleOnly && (!ladderExit(Next->Arms[0], /*Final=*/true) ||
                            !ladderExit(Next->Arms[1], /*Final=*/true))) {
    return;
  }
  if (!protectExits(Code, At, Flags))
    return;

  List Body;
  Body.push_back(std::move(R));
  while (auto Arm = ladderArm(Body.back())) {
    auto &Guard = Body.back();
    if (*Arm == 0) {
      Guard.Condition = Guard.Condition.inverted();
      Guard.Arms[0].swap(Guard.Arms[1]);
    }
    Guard.Arms[0].emplace_back(Region::Break);
    append(Body, Guard.Arms[1]);
  }
  R = Region(Region::DoWhile);
  R.Condition = {Test::Constant, 0, true};
  R.Arms.push_back(std::move(Body));
}

// An existing exit is also a natural guard. For example, turn
// if (bad) { short; } else { loop; } break;
// into if (bad) { short; break; } loop; break;
// Only spell the exit twice, never a transfer or a statement of the arm.
bool guardExit(List &Code, List::iterator At, Region::Kind Exit,
               const Test *Gate = nullptr) {
  auto &Choice = *At;
  for (unsigned Side : {0u, 1u}) {
    if (Gate) {
      const auto &Arm = Choice.Arms[Side];
      if (Arm.empty())
        continue;
      const auto &Last = Arm.back();
      if (Last.K != Region::Set || Last.Index != Gate->Index ||
          Last.Condition.K != Test::Constant ||
          Last.Condition.Invert != Gate->Invert ||
          !deeplyNested(Choice.Arms[!Side], 1))
        continue;
    } else if (!guardsNestedWork(Choice, Side))
      continue;
    if (Side) {
      Choice.Arms[0].swap(Choice.Arms[1]);
      Choice.Condition = Choice.Condition.inverted();
    }
    Choice.Arms[0].emplace_back(Exit);
    Code.splice(std::next(At), Choice.Arms[1]);
    return true;
  }
  return false;
}

// The exit can have work of its own. Keep it with its transfer.
// Only the other edge can reach the steps after the guard.
void releaseLinearArm(List &Code, List::iterator At) {
  for (unsigned Side : {0u, 1u}) {
    const auto &Exit = At->Arms[Side];
    auto &Work = At->Arms[!Side];
    if (Exit.empty() || Work.empty() ||
        (Exit.back().K != Region::Break && Exit.back().K != Region::Continue) ||
        !std::all_of(Exit.begin(), std::prev(Exit.end()), linearStep) ||
        !llvm::all_of(Work, linearStep))
      continue;
    Code.splice(std::next(At), Work);
    if (Side) {
      At->Condition = At->Condition.inverted();
      At->Arms[0].swap(At->Arms[1]);
    }
    return;
  }
}

// A case can have two explicit exits. Keep the straight-line
// transfers with their break; release the nested decisions on the
// opposite path. A continue here still goes to the enclosing loop.
void guardCaseExit(List &Arm) {
  if (Arm.empty() || Arm.back().K != Region::Break)
    return;
  auto Leave = std::prev(Arm.end());
  while (Leave != Arm.begin() && (std::prev(Leave)->K == Region::Copies ||
                                  std::prev(Leave)->K == Region::Set))
    --Leave;
  if (Leave == Arm.begin() || std::next(Leave) == Arm.end())
    return;
  auto &Choice = *std::prev(Leave);
  if (Choice.K != Region::If || !Choice.Arms.back().empty())
    return;
  auto &Work = Choice.Arms.front();
  if (Work.empty() ||
      (Work.back().K != Region::Break && Work.back().K != Region::Continue) ||
      !guardsNestedWork(Choice, 1))
    return;
  Choice.Condition = Choice.Condition.inverted();
  Arm.splice(Leave, Work);
  Work.splice(Work.end(), Arm, Leave, Arm.end());
}

// A body or a copy cannot read a decision made by this planner.
// Stop at the first nested choice: only a straight-line overwrite
// can prove the old value unnecessary on the entire arm.
bool replacesDecision(const List &Arm, unsigned Flag) {
  for (const auto &R : Arm) {
    if ((!linearStep(R) && R.K != Region::Declare) ||
        (R.Condition.K == Test::Flag && R.Condition.Index == Flag))
      return false;
    if (R.K == Region::Set && R.Index == Flag)
      return true;
  }
  return false;
}

// Turn a literal bypass into a default before the choice. A nested
// bypass often wants the very same default; in that case just drop
// the redundant assignment. Keep a flat else-if chain flat.
const Region *initializeDecision(List &Code, List::iterator It,
                                 const Region *Known) {
  auto &Yes = It->Arms[0];
  auto &No = It->Arms[1];
  // When both paths finish by setting the same flag, publish an
  // identical literal once at the join. If the literals differ, save
  // the original test instead. Never move an edge transfer off its arm.
  if (!Yes.empty() && !No.empty() && assignLiterals(Yes.back(), No.back())) {
    auto &Saved = Yes.back();
    const bool Flip = Saved.Condition.Invert;
    if (Flip == No.back().Condition.Invert &&
        (Yes.size() > 1 || No.size() > 1)) {
      Code.splice(std::next(It), Yes, std::prev(Yes.end()));
      No.pop_back();
      if (Yes.empty()) {
        It->Condition = It->Condition.inverted();
        Yes.swap(No);
      }
      return Known;
    }
    auto Independent = [](const List &Arm) {
      return Arm.size() > 1 &&
             std::all_of(Arm.begin(), std::prev(Arm.end()), originalStep);
    };
    if (It->Condition.K == Test::Branch && Independent(Yes) &&
        Independent(No)) {
      Saved.Condition = Flip ? It->Condition.inverted() : It->Condition;
      It->Condition = {Test::Flag, Saved.Index, Flip};
      Code.splice(It, Yes, std::prev(Yes.end()));
      No.pop_back();
      return Known && Known->Index == Saved.Index ? nullptr : Known;
    }
  }

  for (unsigned Side : {0u, 1u}) {
    auto &Bypass = It->Arms[Side];
    const auto &Other = It->Arms[!Side];
    if (Bypass.size() != 1 || Bypass.front().K != Region::Set ||
        Bypass.front().Condition.K != Test::Constant || Other.empty() ||
        (Other.size() == 1 && Other.front().K == Region::If))
      continue;
    const auto &Value = Bypass.front();
    const unsigned Flag = Value.Index;
    if (Known && Known->Index == Flag &&
        Known->Condition.Invert == Value.Condition.Invert) {
      Bypass.clear();
    } else {
      if ((It->Condition.K == Test::Flag && It->Condition.Index == Flag) ||
          (It == Code.begin() && Code.size() == 1))
        continue;
      const bool Fresh = It != Code.begin() &&
                         std::prev(It)->K == Region::Declare &&
                         std::prev(It)->Index == Flag;
      if (!Fresh && !replacesDecision(Other, Flag))
        continue;
      Known = &Value;
      Code.splice(It, Bypass);
    }
    if (Side == 0) {
      It->Condition = It->Condition.inverted();
      It->Arms[0].swap(It->Arms[1]);
    }
    break;
  }
  return Known;
}

// The bypass can set g explicitly or inherit a prior literal. For
// example, if the bypass sets it to false, replace
//
//   if (p) { ...; g = q; if (g) X; else B; } else { A; g = false; }
//   if (!g) Y;
//
// with the original paths to A and B and a single if (!g) Y; else X.
// X and Y now visibly supply a value on complementary paths. Neither
// X nor B may change the decision before the second test.
void joinTransfers(List &Code, List::iterator At, const Region *Known) {
  auto Next = std::next(At);
  if (Next == Code.end() || Next->K != Region::If ||
      Next->Condition.K != Test::Flag)
    return;
  const Test Gate = Next->Condition;
  for (unsigned Side : {0u, 1u}) {
    auto &Arm = At->Arms[Side];
    const auto &Bypass = At->Arms[!Side];
    const Region *Skip = Bypass.empty() ? Known : &Bypass.back();
    if (!Skip || Skip->K != Region::Set || Skip->Index != Gate.Index ||
        Skip->Condition.K != Test::Constant || Arm.size() < 2)
      continue;
    auto &Tail = Arm.back();
    if (Tail.K != Region::If || Tail.Condition.K != Test::Flag ||
        Tail.Condition.Index != Gate.Index)
      continue;

    const bool Take = Tail.Condition.Invert == Skip->Condition.Invert;
    auto &Before = Tail.Arms[Take];
    auto &Other = Tail.Arms[!Take];
    auto &After = Next->Arms[Gate.Invert == Skip->Condition.Invert];
    if (Before.empty() ||
        (After.size() == 1 && After.front().K == Region::If) ||
        !llvm::all_of(Before, originalStep) ||
        !llvm::all_of(Other, originalStep))
      continue;
    // When the first choice still needs both branches, move a
    // definition only if it completes a real alternative. A trailing
    // loop may still be able to reuse the guard as a pretest.
    if (!Bypass.empty() || !Other.empty()) {
      auto HasBody = [](const List &Arm) {
        return llvm::any_of(
            Arm, [](const Region &R) { return R.K == Region::Body; });
      };
      if (Bypass.empty() || Other.empty() || !After.empty() ||
          !HasBody(Before) || !HasBody(Next->Arms.front()) ||
          Next->Arms.front().back().K == Region::Loop)
        continue;
    }
    After.splice(After.begin(), Before);
    if (Other.empty())
      Arm.pop_back();
    else if (!Take) {
      Before.swap(Other);
      Tail.Condition = Tail.Condition.inverted();
    }
    return;
  }
}

// Compare the shapes first: a loop or a whole decision tree can be
// a single list entry. For a pair of terminal arms we need not look
// past the depth where guard ladders flatten. When moving a loop latch
// under a guard, compare the complete heights within the same work budget.
auto guardRank(const List &Code, size_t &Work, unsigned Limit) {
  auto Height = [&](auto &&Self, const List &Arm, unsigned Depth) -> unsigned {
    if (Depth >= Limit)
      return Limit;
    unsigned Best = Depth;
    for (const auto &R : Arm) {
      if (++Work > limits::ir::kSourceRegionWork)
        break;
      for (const auto &Child : R.Arms) {
        if (Child.empty())
          continue;
        Best = std::max(Best, Self(Self, Child, Depth + 1));
        if (Best >= Limit)
          return Best;
      }
    }
    return Best;
  };
  return std::pair{Height(Height, Code, 1), Code.size()};
}

// A deep choice with work after the nested decision isn't a guard ladder:
// an early exit would also skip the suffix. Save the decisions, not the
// operands. In particular, neither p nor q is safe to evaluate twice.
//
//   if (p) { prefix; if (q) A; else B; suffix; } else C;
//
//   here = p; take = false;
//   if (here) { prefix; take = q; if (!take) B; }
//   if (take) A;
//   if (here) suffix; else C;
//
// This layout needs caller values to be visible throughout the function.
// Only declarations of our own flags can move; no initializer, original
// computation, or edge copy moves off the path on which it runs.
class GuardedSections {
  unsigned &Flags;
  bool ShareLatches = false;
  size_t Work = 0;

  struct Candidate {
    List::iterator Inner;
    unsigned Side;
    unsigned Arm;
    unsigned Size;
  };

  // Bound the optional search independently of contraction. If it runs
  // out, keep the rest of the complete plan as it is.
  bool spend() { return ++Work <= limits::ir::kSourceRegionWork; }

  unsigned weight(const List &Code, unsigned Depth) {
    if (Depth > limits::ir::kSourceRegionNesting)
      return 0;
    unsigned Size = 0;
    for (const auto &R : Code) {
      if (!spend())
        return 0;
      // Give buried operations extra weight, but do not let one very
      // deep test outweigh a long sequence of statements.
      if (Depth >= limits::ir::kSourceRegionSectionDepth &&
          R.K != Region::Declare && R.K != Region::Break &&
          R.K != Region::Continue)
        Size += Depth == limits::ir::kSourceRegionSectionDepth ? 1 : 2;
      for (const auto &Arm : R.Arms)
        Size += weight(Arm, Depth + 1);
    }
    return Size;
  }

  // Failure to finish the search keeps the existing scope intact.
  bool contains(const Region &R, unsigned Depth, const auto &Match) {
    if (Depth > limits::ir::kSourceRegionNesting || !spend() || Match(R))
      return true;
    for (const auto &Arm : R.Arms)
      for (const auto &Child : Arm)
        if (contains(Child, Depth + 1, Match))
          return true;
    return false;
  }

  // Only a final switch break can become fallthrough in the new arm.
  // Nested loops and switches own their breaks; continue still reaches
  // the same enclosing loop on either side of the switch.
  bool canSeparateCase(const List &Arm, unsigned Depth, bool Top = true) {
    if (Depth > limits::ir::kSourceRegionNesting)
      return false;
    for (const auto &R : Arm) {
      if (!spend())
        return false;
      if (R.K == Region::Break)
        return Top && &R == &Arm.back();
      if (R.K == Region::If)
        for (const auto &A : R.Arms)
          if (!canSeparateCase(A, Depth + 1, false))
            return false;
    }
    return true;
  }

  std::optional<Candidate> choose(Region &Outer, unsigned Depth) {
    std::optional<Candidate> Best;
    for (unsigned Side : {0u, 1u}) {
      auto &Seq = Outer.Arms[Side];
      for (auto I = Seq.begin(); I != Seq.end(); ++I) {
        if (!spend())
          return std::nullopt;
        bool Switch = I->K == Region::Switch;
        if (I->K != Region::If && I->K != Region::DoWhile && !Switch &&
            !(I->K == Region::Loop && I->Condition.K == Test::Constant))
          continue;
        for (auto [Arm, Child] : llvm::enumerate(I->Arms)) {
          unsigned Size = weight(Child, Depth + 2);
          if (Size < limits::ir::kSourceRegionSectionSize ||
              (Best && Size <= Best->Size))
            continue;
          if (Switch && (Size < limits::ir::kSourceRegionCaseSize ||
                         !canSeparateCase(Child, Depth + 2)))
            continue;
          Best = Candidate{I, Side, static_cast<unsigned>(Arm), Size};
        }
      }
    }
    return Best;
  }

  // Find the only test that can break this loop. A retry may
  // still continue it from anywhere inside the body.
  List::iterator singleExit(List &Inner, unsigned Depth) {
    auto Exit = Inner.end();
    for (auto I = Inner.begin(); I != Inner.end(); ++I) {
      if (!spend() || I->K == Region::Break)
        return Inner.end();
      if (I->K != Region::If)
        continue;
      if (I->Arms[0].size() == 1 && I->Arms[0].front().K == Region::Break &&
          I->Arms[1].empty()) {
        if (Exit != Inner.end())
          return Inner.end();
        Exit = I;
        continue;
      }
      // Other choices must not be able to exit the inner loop. A
      // nested switch or loop still owns its own breaks.
      for (const auto &Arm : I->Arms)
        if (!canSeparateCase(Arm, Depth + 1, false))
          return Inner.end();
    }
    return Exit;
  }

  // The entry test consumes a saved choice before an unconditional
  // retry. The reset makes this a one-use entry, not a loop test.
  static bool clearsEntryFlag(const Region &Entry) {
    const Test Gate = Entry.Condition;
    if (Entry.K != Region::If || Gate.K != Test::Flag || !Entry.Arms[1].empty())
      return false;
    const auto &Arm = Entry.Arms.front();
    return Arm.size() == 2 && Arm.front().K == Region::Set &&
           Arm.front().Index == Gate.Index &&
           Arm.front().Condition.K == Test::Constant &&
           Arm.front().Condition.Invert != Gate.Invert &&
           unconditionalLoop(Arm.back());
  }

  bool usesFlag(const Region &Loop, unsigned Flag, unsigned Depth) {
    return contains(Loop, Depth, [Flag](const Region &R) {
      return ((R.K == Region::Set || R.K == Region::Declare) &&
              R.Index == Flag) ||
             (R.Condition.K == Test::Flag && R.Condition.Index == Flag);
    });
  }

  // A saved choice can guard a retry loop, with a shorter latch B:
  //   for (;;) { if (g) { g = false; do A; while (p); } B; }
  // A neither reads nor writes g. Keep it set through any continue
  // in A, then let the test itself select the next trip. B sees the
  // original cleared flag. Both paths still retry the outer loop.
  bool shareRetry(Region &Outer, unsigned Depth, llvm::ArrayRef<Block> Guarded,
                  const auto &Keep) {
    auto &Body = Outer.Arms.front();
    if (Body.size() < 2 || !unconditionalLoop(Outer) ||
        !clearsEntryFlag(Body.front()))
      return false;
    auto &Entry = Body.front();
    const Test Gate = Entry.Condition;
    auto &Arm = Entry.Arms.front();
    auto &Inner = Arm.back().Arms.front();
    if (Inner.size() < 2 ||
        singleExit(Inner, Depth + 3) != std::prev(Inner.end()))
      return false;
    if (usesFlag(Arm.back(), Gate.Index, Depth + 2) ||
        (!Guarded.empty() && contains(Outer, Depth, Keep)))
      return false;

    List Latch;
    Latch.splice(Latch.end(), Body, std::next(Body.begin()), Body.end());
    auto Height = [&](const List &Code) {
      return guardRank(Code, Work, limits::ir::kSourceRegionNesting).first;
    };
    const auto LatchHeight = Height(Latch);
    // The latch gains a guard. Only move it if it will still be
    // strictly shallower than the work that stops needing one.
    if (Height(Inner) <= LatchHeight + 1 ||
        Work > limits::ir::kSourceRegionWork) {
      append(Body, Latch);
      return false;
    }
    const Test Stop = Inner.back().Condition;
    Inner.pop_back();
    Inner.emplace_back(Region::Set, Gate.Index).Condition =
        Gate.Invert ? Stop : Stop.inverted();
    Latch.emplace_back(Region::Continue);
    // The latch already has its own guard. Only process its contents.
    run(Latch, Guarded, Depth + 2);
    run(Inner, Guarded, Depth + 1);
    append(Body, Inner);
    Entry.Condition = Gate.inverted();
    Arm = std::move(Latch);
    return true;
  }

  // while (...) { while (true) { A; if (p) break; B; } C; }
  // Both B and C retry the same header. They can share one loop if the
  // extra trip through the outer test can only read an unchanged flag.
  void joinRetries(Region &Outer, unsigned Depth, const auto &Keep) {
    auto &Body = Outer.Arms.front();
    if (Body.size() < 2 || Outer.Condition.K == Test::Branch ||
        Body.front().K != Region::Loop ||
        Body.front().Condition.K != Test::Constant)
      return;
    auto &Inner = Body.front().Arms.front();
    auto Exit = singleExit(Inner, Depth + 2);
    auto ChangesTest = [&](const Region &R) {
      return Outer.Condition.K == Test::Flag &&
             (R.K == Region::Set || R.K == Region::Declare) &&
             R.Index == Outer.Condition.Index;
    };
    if (Exit == Inner.end() || contains(Outer, Depth, [&](const Region &R) {
          return Keep(R) || ChangesTest(R);
        }))
      return;

    // Guard the shorter retry. Move the transfers on each path with it.
    auto &Leave = Exit->Arms[0];
    auto &Retry = Exit->Arms[1];
    Leave.clear();
    Leave.splice(Leave.end(), Body, std::next(Body.begin()), Body.end());
    Retry.splice(Retry.end(), Inner, std::next(Exit), Inner.end());
    auto Rank = [&](const List &Arm) {
      return guardRank(Arm, Work, limits::ir::kSourceRegionNesting);
    };
    // On exhaustion keep the original latch outside the guard.
    if (Rank(Retry) <= Rank(Leave) || Work > limits::ir::kSourceRegionWork) {
      Leave.swap(Retry);
      Exit->Condition = Exit->Condition.inverted();
    }
    Leave.emplace_back(Region::Continue);
    Inner.splice(Inner.end(), Retry);
    Body.splice(Body.begin(), Inner);
    Body.pop_back();
  }

  static bool transfers(const Region &R, Region::Kind K) {
    return R.K == Region::If && R.Arms[1].empty() && R.Arms[0].size() == 1 &&
           R.Arms[0].front().K == K;
  }

  // A retry through a post-test would evaluate the latch on the
  // wrong edge. A leading test, in contrast, is reached by every retry.
  void recoverLoopTest(Region &Loop, unsigned Depth) {
    auto &Body = Loop.Arms.front();
    if (Body.size() < 2)
      return;
    // if (again) continue; break; and if (!again) break; have the
    // same fallthrough. A copy on either edge prevents this spelling.
    if (Body.back().K == Region::Break &&
        transfers(*std::prev(Body.end(), 2), Region::Continue)) {
      Body.pop_back();
      auto &Tail = Body.back();
      Tail.Condition = Tail.Condition.inverted();
      Tail.Arms[0].front().K = Region::Break;
    }
    if (Body.size() < 2 || Loop.Condition.K != Test::Constant)
      return;
    if (transfers(Body.front(), Region::Break)) {
      Loop.Condition = Body.front().Condition.inverted();
      Body.pop_front();
    } else if (transfers(Body.back(), Region::Break) &&
               Body.back().Condition.K == Test::Branch &&
               !contains(Loop, Depth, [](const Region &R) {
                 return R.K == Region::Continue;
               })) {
      // Only an original branch: a planner flag may be declared
      // inside the body and unavailable beyond its closing brace.
      Loop.K = Region::DoWhile;
      Loop.Condition = Body.back().Condition.inverted();
      Body.pop_back();
    }
  }

  unsigned remember(List &Code, List::iterator At, Test Value) {
    unsigned Flag = Flags++;
    Code.emplace(At, Region::Declare, Flag);
    Code.emplace(At, Region::Set, Flag)->Condition = Value;
    return Flag;
  }

  const Region *separate(List &Code, List::iterator At, Candidate C,
                         unsigned Depth, bool OwnsGate) {
    auto &Seq = At->Arms[C.Side];
    auto I = C.Inner;
    auto After = std::next(At);
    const bool Loop = I->K == Region::Loop || I->K == Region::DoWhile;
    const bool Suffix = std::next(I) != Seq.end();
    Test Gate = At->Condition;
    if (Suffix || Loop) {
      auto WritesGate = [&](const Region &R) {
        return R.K == Region::Set && R.Index == Gate.Index;
      };
      if (Gate.K != Test::Flag || contains(*At, Depth, WritesGate)) {
        Gate = {Test::Flag, remember(Code, At, Gate)};
        At->Condition = Gate;
      }
      if (C.Side)
        Gate = Gate.inverted();
    }

    // A locally declared selector can also indicate that the prefix
    // ran. Give it the non-taking value on the path past the prefix.
    const Test Select = C.Arm ? I->Condition.inverted() : I->Condition;
    bool Local = false;
    for (auto J = Seq.begin(); J != I;) {
      auto Decl = J++;
      if (Decl->K != Region::Declare)
        continue;
      if (I->K == Region::If && Select.K == Test::Flag &&
          Decl->Index == Select.Index)
        Local = true;
      Code.splice(At, Seq, Decl);
    }
    if (Suffix) {
      After = Code.emplace(After, Region::If);
      After->Condition = Gate;
      After->Arms.resize(2);
      After->Arms.front().splice(After->Arms.front().end(), Seq, std::next(I),
                                 Seq.end());
      // Keep both exits of the original choice together. In particular a
      // shared selector initialized by both tails is still definitely set.
      // The earlier test sees only saved false on the unselected path.
      After->Arms[1].swap(At->Arms[!C.Side]);
    }
    if (Loop) {
      // Gate is a saved, unchanged flag, never a branch expression.
      // A continue to this loop just reads the same truth again.
      if (I->K == Region::Loop) {
        I->Condition = Gate;
      } else {
        // Keep the latch expression on its old path. A skipped iteration
        // must not execute it, even when it has side effects.
        List Leave;
        Leave.emplace_back(Region::Break);
        List Start;
        choice(Start, Gate.inverted(), std::move(Leave));
        auto &Body = I->Arms.front();
        Body.splice(Body.begin(), Start);
      }
      Code.splice(After, Seq, I);
      return nullptr;
    }
    auto Part = Code.emplace(After, Region::If);
    if (Local) {
      Code.emplace(At, Region::Set, Select.Index)->Condition = {
          Test::Constant, 0, !Select.Invert};
      Part->Condition = Select;
    } else {
      // A selector made exclusively for this section is dead once we
      // enter. If the section was skipped, it is already false.
      const bool Reuse = OwnsGate && !Suffix && !C.Side && I->K == Region::If;
      unsigned Take =
          Reuse ? Gate.Index : remember(Code, At, {Test::Constant, 0, true});
      Part->Condition = {Test::Flag, Take};
    }
    Part->Arms.resize(2);
    auto &Taken = Part->Arms.front();
    Taken.swap(I->Arms[C.Arm]);
    if (I->K == Region::Switch) {
      if (!Taken.empty() && Taken.back().K == Region::Break)
        Taken.pop_back();
      set(I->Arms[C.Arm], Part->Condition.Index, true);
      I->Arms[C.Arm].emplace_back(Region::Break);
      return &*Part;
    }
    if (!Local)
      Seq.emplace(I, Region::Set, Part->Condition.Index)->Condition = Select;
    if (I->Arms[!C.Arm].empty()) {
      Seq.erase(I);
    } else {
      if (!C.Arm)
        I->Arms[0].swap(I->Arms[1]);
      I->Condition = Part->Condition.inverted();
    }
    return Local ? nullptr : &*Part;
  }

  // After recovering native loop tests and short-circuit ladders, a
  // remaining unconditional loop at the end of a guarded arm can
  // use the guard as its own pretest. Retries must observe the same
  // saved choice, without repeating the prefix or its transfers.
  // Skip shallow loops unless this removes the whole conditional.
  bool canReuseGuard(const Region &Choice, unsigned Depth) {
    const auto &Arm = Choice.Arms.front();
    if (Choice.Condition.K != Test::Flag || !Choice.Arms.back().empty() ||
        Arm.empty() || Arm.back().K != Region::Loop ||
        Arm.back().Condition.K != Test::Constant ||
        (Arm.size() != 1 && !weight(Arm.back().Arms.front(), Depth + 2)))
      return false;
    auto ChangesGuard = [&](const Region &R) {
      return R.K == Region::Set && R.Index == Choice.Condition.Index;
    };
    // Keep declarations in scope for any uses in the loop.
    return !contains(Choice, Depth, ChangesGuard) &&
           llvm::none_of(
               Arm, [](const Region &R) { return R.K == Region::Declare; });
  }

  // At the end of a loop a continue can fall through. Keep
  // the retry copies after an exit guard. Only a loop with no
  // other exit can put its leaving copies after the loop.
  void releaseLatch(List &Code, List::iterator At, unsigned Depth) {
    auto &Body = At->Arms.front();
    if (Body.size() < 2 || Body.back().K != Region::Break)
      return;
    auto Stop = std::prev(Body.end());
    auto Leave = Stop;
    while (Leave != Body.begin() && std::prev(Leave)->K == Region::Copies) {
      if (!spend())
        return;
      --Leave;
    }
    if (Leave == Body.begin())
      return;
    auto &Guard = *std::prev(Leave);
    if (Guard.K != Region::If || !Guard.Arms.back().empty())
      return;
    auto &Retry = Guard.Arms.front();
    if (Retry.empty() || Retry.back().K != Region::Continue)
      return;
    if (Leave != Stop) {
      if (!unconditionalLoop(*At) || !canSeparateCase(Body, Depth + 1))
        return;
      Code.splice(std::next(At), Body, Leave, Stop);
    }
    Guard.Condition = Guard.Condition.inverted();
    Retry.pop_back();
    Body.splice(Stop, Retry);
    Retry.splice(Retry.end(), Body, Stop);
  }

public:
  explicit GuardedSections(unsigned &Flags) : Flags(Flags) {}

  // A large nested case can carry breaks out of its enclosing loop. Once
  // inside the switch those breaks have a different owner, so choose the
  // case while its outgoing transfers are still unambiguous.
  Path *largeCase(Fragment &N) {
    Path *Best = nullptr;
    unsigned Max = 0;
    for (auto &P : N.Paths) {
      unsigned Size = weight(P.Code, limits::ir::kSourceRegionSectionDepth);
      if (Size >= limits::ir::kSourceRegionCaseSize && Size > Max &&
          llvm::any_of(P.Code,
                       [](const Region &R) { return !R.Arms.empty(); })) {
        Best = &P;
        Max = Size;
      }
    }
    return Best;
  }

  // Keep final breaks until all shorter retry paths and private
  // decisions have been simplified. Return whether a continue can
  // bypass a prospective test at the end of the enclosing loop.
  bool finishLoops(List &Code, unsigned Depth = 0) {
    if (!Flags && !ShareLatches)
      return false;
    if (Depth > limits::ir::kSourceRegionNesting)
      return true;
    bool Retry = false;
    for (auto I = Code.begin(); I != Code.end(); ++I) {
      if (!spend())
        return true;
      bool Bypass = I->K == Region::Continue;
      for (auto &Arm : I->Arms)
        Bypass |= finishLoops(Arm, Depth + 1);
      // if (g) { g = false; for (;;) A; } -> while (g) A; g = false;
      // Only the private reset moves. On a bypass the flag already
      // has that value. On a retry, including a continue, A cannot
      // observe or change it. A break still belongs to the same loop.
      if (clearsEntryFlag(*I) &&
          !usesFlag(I->Arms.front().back(), I->Condition.Index, Depth + 2)) {
        auto &Arm = I->Arms.front();
        auto Reset = Arm.begin();
        Arm.back().Condition = I->Condition;
        Code.splice(I, Arm, std::prev(Arm.end()));
        Code.splice(I, Arm);
        Code.erase(I);
        I = Reset;
        continue;
      }
      // A switch passes continues through. A nested loop owns them.
      if (I->K != Region::Loop && I->K != Region::DoWhile) {
        Retry |= Bypass;
        continue;
      }
      if (Bypass && ShareLatches && I->K == Region::Loop)
        releaseLatch(Code, I, Depth);
      if (Bypass || !unconditionalLoop(*I))
        continue;
      auto &Body = I->Arms.front();
      if (Body.size() < 2)
        continue;
      const auto &Tail = Body.back();
      if (!transfers(Tail, Region::Break) || Tail.Condition.K != Test::Flag)
        continue;
      // Move only the declaration, not the writes on each path. The
      // test must still see this name past the body's closing brace.
      for (auto J = Body.begin(); J != Body.end(); ++J) {
        if (!spend())
          return true;
        if (J->K != Region::Declare || J->Index != Tail.Condition.Index)
          continue;
        Code.splice(I, Body, J);
        I->K = Region::DoWhile;
        I->Condition = Tail.Condition.inverted();
        Body.pop_back();
        break;
      }
    }
    return Retry;
  }

  void run(List &Code, llvm::ArrayRef<Block> Guarded, unsigned Depth = 0) {
    if (Depth > limits::ir::kSourceRegionNesting)
      return;
    auto NeedsGuard = [&](const Region &R) {
      if (R.K == Region::Body || R.K == Region::Switch)
        return Guarded[R.Index].KeepGuard;
      return R.Condition.K == Test::Branch &&
             Guarded[R.Condition.Index].KeepGuard;
    };
    const Region *Fresh = nullptr;
    for (auto I = Code.begin(); I != Code.end() && spend();) {
      // Leave simple guard chains to ladder recovery. Do not wrap a
      // pair of choices just because one still has a deep continuation.
      if (I->K == Region::If) {
        // At function scope two already saved guards can close the
        // section directly, without copying the inner decision into
        // yet another flag and obscuring what it proves.
        auto Side = ladderArm(*I);
        bool Saved = !Depth && Side && I->Condition.K == Test::Flag &&
                     I->Arms[!*Side].empty() &&
                     I->Arms[*Side].back().Condition.K == Test::Flag;
        flattenLadder(Code, I, Flags, Depth, /*SimpleOnly=*/!Saved);
      }
      bool OwnsGate = std::exchange(Fresh, nullptr) == &*I;
      if (I->K == Region::If) {
        // Never move a use into a sibling of a path that can fail
        // before its definition. Inner choices are still independent.
        if (Guarded.empty() || !contains(*I, Depth, NeedsGuard)) {
          while (auto C = choose(*I, Depth)) {
            Fresh = separate(Code, I, *C, Depth, OwnsGate);
            OwnsGate = false;
          }
        }
        if (I->Arms.front().empty()) {
          if (I->Arms.back().empty() && I->Condition.K == Test::Flag) {
            I = Code.erase(I);
            continue;
          }
          I->Condition = I->Condition.inverted();
          I->Arms[0].swap(I->Arms[1]);
        }
      }
      auto Keep = [&](const Region &R) {
        return !Guarded.empty() && NeedsGuard(R);
      };
      if (I->K != Region::Loop || !shareRetry(*I, Depth, Guarded, Keep))
        for (auto &Arm : I->Arms)
          run(Arm, Guarded, Depth + 1);
      if (I->K == Region::Loop) {
        joinRetries(*I, Depth, Keep);
        recoverLoopTest(*I, Depth);
      }
      ++I;
    }
  }

  bool finish(List &Code, bool CanShare, unsigned Depth = 0,
              std::optional<Region::Kind> AtEnd = {},
              const Region *Known = nullptr) {
    if (Depth > limits::ir::kSourceRegionNesting)
      return false;
    for (auto It = Code.begin(); It != Code.end(); ++It) {
      if (It->K == Region::If) {
        auto Next = std::next(It);
        if (Next == Code.end() && AtEnd)
          guardExit(Code, It, *AtEnd);
        else if (Next != Code.end() &&
                 (Next->K == Region::Break || Next->K == Region::Continue))
          guardExit(Code, It, Next->K);
        flattenLadder(Code, It, Flags, Depth);
        if (It->K == Region::If)
          Known = initializeDecision(Code, It, Known);
      }
      // Remember only the latest literal through straight-line prefixes
      // and into the arms of a choice. No fact crosses a join or a retry.
      if (It->K == Region::Set) {
        if (It->Condition.K == Test::Constant)
          Known = &*It;
        else if (Known && Known->Index == It->Index)
          Known = nullptr;
      }
      // A real trailing condition is not an implicit exit. In particular
      // a renderer may test it inside the loop's closing brace.
      std::optional<Region::Kind> Exit;
      if (It->K == Region::Loop) {
        ShareLatches |= CanShare;
        Exit = Region::Continue;
      } else if (It->K == Region::DoWhile &&
                 It->Condition.K == Test::Constant && It->Condition.Invert)
        Exit = Region::Break;
      for (auto &Arm : It->Arms)
        if (!finish(Arm, CanShare, Depth + 1, Exit,
                    It->K == Region::If ? Known : nullptr))
          return false;
      if (CanShare && It->K == Region::Switch)
        for (auto &Arm : It->Arms)
          guardCaseExit(Arm);
      if (CanShare && It->K == Region::If) {
        joinTransfers(Code, It, Known);
        releaseLinearArm(Code, It);
        if (canReuseGuard(*It, Depth)) {
          auto &Arm = It->Arms.front();
          Arm.back().Condition = It->Condition;
          Code.splice(std::next(It), Arm, std::prev(Arm.end()));
          // Both the prefix and the loop have already been visited.
          It = Arm.empty() ? Code.erase(It) : std::next(It);
        }
      }
      if (!It->Arms.empty())
        Known = nullptr;
    }
    return true;
  }
};

// A sequence of paired operations can publish a new decision at every
// step. Count the final assignment on each arm and its optional local
// test. No action after the assignment may escape the arm unnoticed.
unsigned pairedUses(const Region &Choice, unsigned Flag) {
  if (Choice.K != Region::If)
    return 0;
  unsigned Count = 0;
  for (const auto &Arm : Choice.Arms) {
    auto It = Arm.rbegin();
    if (It != Arm.rend() && It->K == Region::If &&
        It->Condition.K == Test::Flag && It->Condition.Index == Flag) {
      ++It;
      ++Count;
    }
    if (It == Arm.rend() || It->K != Region::Set || It->Index != Flag)
      return 0;
    ++Count;
  }
  return Count;
}

//   bool a; if (...) { ...; a=x; } else { ...; a=y; }
//   bool b; if (a)  { ...; b=u; } else { ...; b=v; }
// The test of a is its last use. Both arms can publish their next
// decision into that same local. Requiring adjacent declarations and
// choices also fences off a loop-carried decision from an inner scope.
std::optional<unsigned> previousDecision(const List &Code,
                                         List::const_iterator At,
                                         llvm::ArrayRef<unsigned> References) {
  if (At->K != Region::If || At->Condition.K != Test::Flag ||
      At == Code.begin())
    return std::nullopt;
  auto Decl = std::prev(At);
  if (Decl->K != Region::Declare || Decl == Code.begin())
    return std::nullopt;
  auto Prior = std::prev(Decl);
  const unsigned Old = At->Condition.Index;
  if (Prior == Code.begin() || std::prev(Prior)->K != Region::Declare ||
      std::prev(Prior)->Index != Old)
    return std::nullopt;
  const unsigned Uses = pairedUses(*Prior, Old);
  if (Uses && Uses + 1 == References[Old] && pairedUses(*At, Decl->Index))
    return Old;
  return std::nullopt;
}

// Contracting a loop with two exits may leave another unconditional
// loop around it. A private flag chooses between leaving both loops and
// starting the inner one again. Keep the choice on each edge instead;
// copies preceding the assignment still execute on exactly that edge.
bool foldEmptyRestart(Region &Outer, std::vector<unsigned> &References) {
  if (!unconditionalLoop(Outer))
    return false;
  auto &Body = Outer.Arms.front();
  if (Body.size() != 3 || Body.front().K != Region::Declare)
    return false;
  auto &Inner = *std::next(Body.begin());
  auto &Exit = Body.back();
  if (!unconditionalLoop(Inner) || Exit.K != Region::If ||
      Exit.Condition.K != Test::Flag ||
      Exit.Condition.Index != Body.front().Index || !Exit.Arms[1].empty() ||
      Exit.Arms[0].size() != 1 || Exit.Arms[0].front().K != Region::Break)
    return false;
  const auto Flag = Exit.Condition.Index;
  llvm::SmallVector<List *, 4> Leaves;
  auto Check = [&](auto &Self, List &Code) -> bool {
    for (auto &R : Code) {
      if (R.K == Region::Loop || R.K == Region::DoWhile ||
          R.K == Region::Switch)
        return false;
      if (R.K == Region::Break) {
        if (&R != &Code.back() || Code.size() < 2)
          return false;
        const auto &Set = *std::prev(Code.end(), 2);
        if (Set.K != Region::Set || Set.Index != Flag ||
            Set.Condition.K != Test::Constant)
          return false;
        Leaves.push_back(&Code);
      }
      for (auto &Arm : R.Arms)
        if (!Self(Self, Arm))
          return false;
    }
    return true;
  };
  auto &Steps = Inner.Arms.front();
  if (!Check(Check, Steps) || Leaves.empty() ||
      References[Flag] != 1 + Leaves.size())
    return false;
  for (auto *Leaf : Leaves) {
    Leaf->pop_back();
    auto &Set = Leaf->back();
    Set = Region(Set.Condition.Invert == Exit.Condition.Invert
                     ? Region::Break
                     : Region::Continue);
  }
  if (!Steps.empty() && Steps.back().K == Region::Continue)
    Steps.pop_back();
  References[Flag] = End;
  List Kept;
  Kept.splice(Kept.end(), Steps);
  Body.swap(Kept);
  return true;
}

// Once every loop and choice has its final shape we can see the
// last use of a temporary, including any tests inside an arm.
void simplifyPrivateDecisions(Plan &P) {
  if (!P.Flags)
    return;
  std::vector<unsigned> References(P.Flags);
  auto Visit = [&](auto &&Self, List &Code, const auto &Fn) -> void {
    for (auto I = Code.begin(); I != Code.end();) {
      auto At = I++;
      for (auto &Arm : At->Arms)
        Self(Self, Arm, Fn);
      Fn(Code, At);
    }
  };
  Visit(Visit, P.Code, [&](List &, auto At) {
    if (At->K == Region::Set)
      ++References[At->Index];
    if (At->Condition.K == Test::Flag)
      ++References[At->Condition.Index];
  });
  bool Changed = false;
  std::vector<unsigned> Shared;
  auto Slot = [&](unsigned Id) {
    return Shared.empty() || Shared[Id] == End ? Id : Shared[Id];
  };
  Visit(Visit, P.Code, [&](List &Code, auto At) {
    if (foldEmptyRestart(*At, References)) {
      Changed = true;
      return;
    }
    if (auto Prev = previousDecision(Code, At, References)) {
      if (Shared.empty())
        Shared.resize(P.Flags, End);
      Shared[std::prev(At)->Index] = Slot(*Prev);
      Changed = true;
    }
    auto Next = std::next(At);
    if (At->K != Region::If || Next == Code.end() || Next->K != Region::If ||
        Next->Condition.K != Test::Flag || !Next->Arms.back().empty())
      return;
    auto &Exit = Next->Arms.front();
    const auto Gate = Next->Condition;
    // If other uses preclude removing the flag, an arm setting
    // the exact literal that takes the exit can still leave early.
    // Retain both the write and the test on the other path.
    if (References[Gate.Index] != 4) {
      if (Exit.size() == 1 && (Exit.front().K == Region::Break ||
                               Exit.front().K == Region::Continue))
        while (At->K == Region::If &&
               guardExit(Code, At, Exit.front().K, &Gate))
          At = std::prev(Next);
      return;
    }
    // Exactly two definitions and two tests:
    //   if (p) { a; f = true; } else { b; f = q; if (f) c; }
    //   if (f) { leave; }
    // becomes an early exit after a, then b and one test of q.
    // Never copy more operations than the assignments and test removed.
    if (Exit.empty() || Exit.size() > 3 ||
        (Exit.back().K != Region::Break && Exit.back().K != Region::Continue))
      return;
    for (auto I = Exit.begin(); I != std::prev(Exit.end()); ++I)
      if (I->K != Region::Set || I->Condition.K != Test::Constant)
        return;

    for (unsigned Side : {0u, 1u}) {
      auto &Leave = At->Arms[Side];
      auto &Stay = At->Arms[!Side];
      if (Leave.empty() || Stay.size() < 2)
        continue;
      const auto &Last = Leave.back();
      auto &Tail = Stay.back();
      const auto &Save = *std::prev(Stay.end(), 2);
      if (Last.K != Region::Set || Last.Index != Gate.Index ||
          Last.Condition.K != Test::Constant ||
          Last.Condition.Invert != Gate.Invert || Save.K != Region::Set ||
          Save.Index != Gate.Index || Save.Condition.K != Test::Branch ||
          Tail.K != Region::If || !Tail.Arms.back().empty() ||
          Tail.Condition.K != Test::Flag ||
          Tail.Condition.Index != Gate.Index ||
          Tail.Condition.Invert != Gate.Invert)
        continue;
      Leave.pop_back();
      for (auto &R : Exit) {
        Leave.push_back(R);
        if (R.K == Region::Set)
          ++References[R.Index];
      }
      Next->Condition =
          Gate.Invert ? Save.Condition.inverted() : Save.Condition;
      Exit.splice(Exit.begin(), Tail.Arms.front());
      Stay.pop_back();
      Stay.pop_back();
      Code.splice(Next, Stay);
      if (Side) {
        At->Arms[0].swap(At->Arms[1]);
        At->Condition = At->Condition.inverted();
      }
      References[Gate.Index] = End;
      Changed = true;
      return;
    }
  });
  if (!Changed)
    return;
  // Keep one declaration per slot and leave the numbering dense.
  for (unsigned I = 0; I < Shared.size(); ++I)
    if (Shared[I] != End)
      References[I] = End;
  P.Flags = 0;
  for (unsigned &Index : References)
    if (Index != End)
      Index = P.Flags++;
  Visit(Visit, P.Code, [&](List &Code, auto At) {
    if (At->K == Region::Declare && References[At->Index] == End) {
      Code.erase(At);
      return;
    }
    if (At->K == Region::Set || At->K == Region::Declare)
      At->Index = References[Slot(At->Index)];
    if (At->Condition.K == Test::Flag)
      At->Condition.Index = References[Slot(At->Condition.Index)];
  });
}

class Planner {
  std::vector<Fragment> Nodes;
  Plan Result;
  GuardedSections Sections{Result.Flags};
  llvm::ArrayRef<Block> Guarded;
  std::vector<bool> GuardedJoins;
  unsigned Entry;
  LocalScope Scope;
  unsigned Last = End;
  size_t Work = 0;
  enum class Pairs { Unseen, Found, Join };
  Pairs Tests = Pairs::Unseen;

  bool privateToParent(unsigned Id) const {
    return Id != End && Id != Entry && Id != Last && Nodes[Id].Incoming == 1;
  }

  void disconnect(Fragment &Node) {
    for (const auto &P : Node.Paths)
      if (P.To != End)
        --Nodes[P.To].Incoming;
    Node.Paths.clear();
    Node.Switch = false;
  }

  void connect(Fragment &Node, unsigned To) {
    if (To != End) {
      Node.Paths.emplace_back(To);
      ++Nodes[To].Incoming;
    }
  }

  void emitSwitch(Fragment &N, unsigned Retry) {
    auto *Chosen =
        Scope == LocalScope::Function ? Sections.largeCase(N) : nullptr;
    List Tail;
    std::optional<unsigned> Take;
    if (Chosen) {
      append(Tail, Chosen->Code);
      if (Chosen->To != End && Chosen->To == Retry)
        Tail.emplace_back(Region::Continue);
      // A returning or retrying sibling cannot fall into this tail. Only
      // competing ordinary exits need to remember which case was taken.
      if (llvm::any_of(N.Paths, [&](const Path &P) {
            return &P != Chosen && P.To != End && P.To != Retry;
          })) {
        Take = Result.Flags++;
        N.Code.emplace_back(Region::Declare, *Take);
        set(N.Code, *Take, false);
        set(Chosen->Code, *Take, true);
      }
    }
    auto &Switch = N.Code.emplace_back(Region::Switch, N.Condition.Index);
    Switch.Arms.reserve(N.Paths.size());
    for (auto &P : N.Paths)
      Switch.Arms.push_back(std::move(P.Code));
    protectExits(N.Code, std::prev(N.Code.end()), Result.Flags, [&](size_t I) {
      const auto &P = N.Paths[I];
      return &P == Chosen || (P.To != End && P.To != Retry);
    });
    for (auto [I, P] : llvm::enumerate(N.Paths)) {
      if (&P == Chosen)
        Switch.Arms[I].emplace_back(Region::Break);
      else if (P.To != End)
        Switch.Arms[I].emplace_back(P.To == Retry ? Region::Continue
                                                  : Region::Break);
    }
    if (Take)
      choice(N.Code, {Test::Flag, *Take}, std::move(Tail));
    else
      append(N.Code, Tail);
  }

  // A switch and a neighbouring branch can feed the same two shared
  // continuations. Publish the choice on each live case after its copies.
  // This makes the switch a binary fragment just like a paired test. A
  // returning case does not fall through to the saved decision.
  bool twoWaySwitch(unsigned Id) {
    auto &N = Nodes[Id];
    if (!N.Switch)
      return false;
    unsigned First = End, Second = End;
    for (const auto &P : N.Paths) {
      if (P.To == End || P.To == First || P.To == Second)
        continue;
      if (First == End)
        First = P.To;
      else if (Second == End)
        Second = P.To;
      else
        return false;
    }
    if (Second == End)
      return false;

    const unsigned Flag = Result.Flags++;
    N.Code.emplace_back(Region::Declare, Flag);
    for (auto &P : N.Paths)
      if (P.To != End)
        set(P.Code, Flag, P.To == First);
    emitSwitch(N, /*Retry=*/End);
    disconnect(N);
    N.Condition = {Test::Flag, Flag};
    connect(N, First);
    connect(N, Second);
    return true;
  }

  // After a return, break or continue there is no fallthrough. Other arms
  // can fall through a choice only if they all reach the same continuation.
  bool close(unsigned Id) {
    auto &N = Nodes[Id];
    unsigned Follow = End;
    unsigned Fallthroughs = 0;
    bool Retry = false;
    for (const auto &P : N.Paths) {
      if (P.To == End)
        continue;
      if (N.Switch && P.To == Id) {
        Retry = true;
        continue;
      }
      if (Follow != End && P.To != Follow)
        return false;
      Follow = P.To;
      ++Fallthroughs;
    }
    // A case can retry the switch immediately while the other cases
    // break to one common latch. Only put that latch inside this loop
    // if every entrance is ours and its sole continuation is the retry.
    if (Retry && Follow != End) {
      const auto &Latch = Nodes[Follow];
      if (Follow == Entry || Latch.Incoming != Fallthroughs || Latch.Switch ||
          Latch.Paths.size() != 1 || Latch.Paths.front().To != Id)
        return false;
    }
    if (N.Switch) {
      emitSwitch(N, Id);
    } else if (N.Paths.size() == 2) {
      auto &Yes = N.Paths[0];
      auto &No = N.Paths[1];
      if (Yes.To == End || No.To == End) {
        auto Rank = [&](const Path &P) {
          return guardRank(P.Code, Work, limits::ir::kSourceRegionGuardDepth);
        };
        const bool Flip =
            No.To == End && (Yes.To != End || Rank(No) < Rank(Yes));
        choice(N.Code, Flip ? N.Condition.inverted() : N.Condition,
               std::move(N.Paths[Flip].Code));
        append(N.Code, N.Paths[!Flip].Code);
      } else {
        choice(N.Code, N.Condition, std::move(Yes.Code), std::move(No.Code));
      }
    } else {
      append(N.Code, N.Paths.front().Code);
    }
    disconnect(N);
    connect(N, Retry && Follow == End ? Id : Follow);
    if (Retry) {
      if (Follow != End)
        absorb(N, N.Paths.front());
      loop(N, 0);
    }
    return true;
  }

  // Backedge transfers run on a retry only. A test with no such transfers
  // belongs at the end of a do-while, even when the body has volatile reads.
  void loop(Fragment &N, unsigned Back) {
    List Body;
    append(Body, N.Code);
    auto &Loop = N.Code.emplace_back(Region::Loop);
    if (N.Paths.size() == 2) {
      const Test Again = Back ? N.Condition.inverted() : N.Condition;
      // A flag bound by a choice in the body is local to its braces.
      if (N.Paths[Back].Code.empty() && Again.K != Test::Flag) {
        Loop.K = Region::DoWhile;
        Loop.Condition = Again;
      } else {
        List Exit;
        Exit.emplace_back(Region::Break);
        choice(Body, Again.inverted(), std::move(Exit));
      }
    }
    append(Body, N.Paths[Back].Code);
    Loop.Arms.push_back(std::move(Body));
    unsigned Follow = End;
    if (N.Paths.size() == 2) {
      append(N.Code, N.Paths[!Back].Code);
      Follow = N.Paths[!Back].To;
    }
    disconnect(N);
    connect(N, Follow);
  }

  // Move a sole-entry sequence into its edge. The outgoing edge of the
  // sequence is moved, not cloned: its target's incoming count is unchanged.
  void absorb(Fragment &N, Path &P) {
    auto &Child = Nodes[P.To];
    Child.Live = false;
    append(P.Code, Child.Code);
    if (Child.Paths.empty()) {
      P.To = End;
    } else {
      P.To = Child.Paths.front().To;
      append(P.Code, Child.Paths.front().Code);
    }
  }

  bool simple(unsigned Id) {
    auto &N = Nodes[Id];
    if (N.Paths.empty())
      return false;
    Work += N.Paths.size();
    if ((N.Switch || N.Paths.size() > 1 || N.Paths.front().To == End) &&
        close(Id))
      return true;
    if (!N.Switch) {
      for (unsigned I = 0; I < N.Paths.size(); ++I)
        if (N.Paths[I].To == Id) {
          loop(N, I);
          return true;
        }
      if (N.Paths.size() == 1) {
        auto &P = N.Paths.front();
        append(N.Code, P.Code);
        // A fallthrough cannot be absorbed into a loop or one arm of
        // an unfinished choice. Its last edge must be unconditional.
        const bool AtEnd = Id == Entry && P.To == Last && Last != End &&
                           Nodes[Last].Incoming == 1;
        if (!AtEnd && !privateToParent(P.To))
          return false;
        auto &Child = Nodes[P.To];
        Child.Live = false;
        append(N.Code, Child.Code);
        N.Paths = std::move(Child.Paths);
        N.Condition = Child.Condition;
        N.Switch = Child.Switch;
        return true;
      }
    }
    bool Changed = false;
    for (auto &P : N.Paths) {
      if (P.To == Id || !privateToParent(P.To))
        continue;
      auto &Child = Nodes[P.To];
      if (Child.Switch || Child.Paths.size() > 1)
        continue;
      absorb(N, P);
      Changed = true;
    }
    return Changed;
  }

  // A tests whether to run B, but some other edges enter B directly.
  // Give those edges a path past A. Only an arrival at A evaluates its
  // condition, and both of its transfers stay on that original choice.
  // B now has a single entrance and can immediately be paired with A.
  void shareChoice(llvm::ArrayRef<unsigned> Order, unsigned Id, unsigned Side) {
    auto &A = Nodes[Id];
    const unsigned Child = A.Paths[Side].To;
    auto &B = Nodes[Child];
    const unsigned Visit = Result.Flags++;
    Result.Code.emplace_back(Region::Declare, Visit);
    for (unsigned From : Order) {
      if (!Nodes[From].Live || From == Id)
        continue;
      Work += Nodes[From].Paths.size();
      for (auto &P : Nodes[From].Paths)
        if (P.To == Id || P.To == Child) {
          set(P.Code, Visit, P.To == Id);
          P.To = Id;
        }
    }
    A.Incoming += B.Incoming - 1;
    B.Incoming = 1;
    List First;
    append(First, A.Code);
    set(A.Paths[Side].Code, Visit, false);
    choice(First, A.Condition, std::move(A.Paths[0].Code),
           std::move(A.Paths[1].Code));
    choice(A.Code, {Test::Flag, Visit}, std::move(First));
    A.Condition = {Test::Flag, Visit, !Side};
  }

  // Consume a two-way fragment while its own statements and edge copies
  // are still together. Only an arm which already defines the chosen flag
  // can omit the assignment.
  void publish(List &Arm, Fragment &F, unsigned TrueTarget, unsigned Flag,
               bool Reuse = false) {
    append(Arm, F.Code);
    const bool Flip = F.Paths[0].To != TrueTarget;
    if (!Reuse)
      Arm.emplace_back(Region::Set, Flag).Condition =
          Flip ? F.Condition.inverted() : F.Condition;
    choice(Arm, {Test::Flag, Flag}, std::move(F.Paths[Flip].Code),
           std::move(F.Paths[!Flip].Code));
    disconnect(F);
  }

  // Two tests can converge on the same pair of destinations, but carry
  // different values on their edges. Snapshot the decision, never the text
  // of an expression to be evaluated again after an intervening store/call.
  bool paired(unsigned Id, llvm::ArrayRef<unsigned> Order = {}) {
    auto &N = Nodes[Id];
    if (N.Switch || N.Paths.size() != 2)
      return false;
    for (unsigned Side : {0u, 1u}) {
      const unsigned Child = N.Paths[Side].To;
      const unsigned Other = N.Paths[!Side].To;
      const bool Shared = !privateToParent(Child);
      if (Shared &&
          (Order.empty() || Child == End || Child == Entry || Id == Entry))
        continue;
      auto Binary = [&](unsigned At) {
        const auto &F = Nodes[At];
        return !F.Switch && F.Paths.size() == 2 && F.Paths[0].To != End &&
               F.Paths[1].To != End && F.Paths[0].To != F.Paths[1].To;
      };
      if (!Binary(Child))
        continue;
      const unsigned A = Nodes[Child].Paths[0].To;
      const unsigned B = Nodes[Child].Paths[1].To;
      const bool Both = Other != A && Other != B;
      if (Shared) {
        if (Both)
          continue;
        shareChoice(Order, Id, Side);
      }
      if (Both && (!privateToParent(Other) || !Binary(Other) ||
                   !llvm::all_of(Nodes[Other].Paths, [&](const Path &P) {
                     return P.To == A || P.To == B;
                   })))
        continue;
      // A chain of short-circuit tests can share one snapshot. Move its
      // declaration to the common scope instead of copying flag to flag.
      auto &First = Nodes[Child];
      // An alternate loop entry reads a mark owned by the outer scope.
      // Snapshot it, but never reuse that mark as the result of the pair.
      auto Decl = First.Code.end();
      if (First.Condition.K == Test::Flag)
        Decl = llvm::find_if(First.Code, [&](const Region &R) {
          return R.K == Region::Declare && R.Index == First.Condition.Index;
        });
      const bool Reuse = Decl != First.Code.end();
      // When both arms branch, choose the arm which already owns a
      // decision. Its sibling can publish into the same outer declaration.
      if (Both && !Reuse && Nodes[Other].Condition.K == Test::Flag)
        continue;
      const unsigned Flag = Reuse ? First.Condition.Index : Result.Flags++;
      if (Reuse) {
        N.Code.splice(N.Code.end(), First.Code, Decl);
      } else {
        N.Code.emplace_back(Region::Declare, Flag);
      }
      auto Bind = [&](Path &P) {
        auto &F = Nodes[P.To];
        publish(P.Code, F, A, Flag, Reuse && &F == &First);
        F.Live = false;
      };
      Bind(N.Paths[Side]);
      if (Both)
        Bind(N.Paths[!Side]);
      else
        set(N.Paths[!Side].Code, Flag, Other == A);
      choice(N.Code, N.Condition, std::move(N.Paths[0].Code),
             std::move(N.Paths[1].Code));
      disconnect(N);
      N.Condition = {Test::Flag, Flag};
      connect(N, A);
      connect(N, B);
      return true;
    }
    return false;
  }

  // A terminal prefix cannot fall through to its neighbour. A loop can
  // therefore guard one exit in front of another, even when they do not
  // share a successor. Prefer keeping a continuing exit as the join.
  unsigned sharedFinish(llvm::ArrayRef<unsigned> Order,
                        llvm::ArrayRef<unsigned> Exits) const {
    unsigned Finish = End, Follow = End;
    for (unsigned Id : Exits.empty() ? Order : Exits) {
      const auto &N = Nodes[Id];
      if (!N.Live || Id == Entry)
        continue;
      if (N.Paths.empty()) {
        if (N.Incoming > 1 &&
            (Finish == End || N.Incoming > Nodes[Finish].Incoming))
          Finish = Id;
      } else if (!Exits.empty() &&
                 (Follow == End || N.Incoming > Nodes[Follow].Incoming)) {
        Follow = Id;
      }
    }
    return Follow == End ? Finish : Follow;
  }

  // A shared block X which always runs on to Y can live just inside Y:
  // enter-X edges set a flag; direct-to-Y edges clear it. This also handles
  // a retry that enters at the comparison once and at the reload thereafter.
  // Both kinds of edge still publish their own copies, including X -> Y.
  bool guardSharedTail(llvm::ArrayRef<unsigned> Order, bool SplitExits,
                       llvm::ArrayRef<unsigned> Exits = {}) {
    const unsigned Finish = SplitExits ? sharedFinish(Order, Exits) : End;
    unsigned Tail = End;
    size_t Cost = std::numeric_limits<size_t>::max();
    std::vector<bool> Seen(Nodes.size());
    for (unsigned Id : Order) {
      Seen[Id] = true;
      const auto &F = Nodes[Id];
      if (!F.Live || Id == Entry || Id == Last || F.Switch ||
          F.Paths.size() > 1)
        continue;
      const unsigned Next = F.Paths.empty() ? Finish : F.Paths.front().To;
      if (Next == Entry || Next == Id || Next == End)
        continue;
      if (!Exits.empty() &&
          (!llvm::is_contained(Exits, Id) || !llvm::is_contained(Exits, Next)))
        continue;
      // A retreating edge can be the shared latch of a switch loop.
      // Try splitting the exits before moving its work above the head,
      // where it would precede the cases that supply its inputs.
      if (!SplitExits && !F.Code.empty()) {
        if (!Seen[Next])
          continue;
        // With a failing path, leave shared choices with their inputs
        // until ordinary loop exits have had a chance to join them.
        if (!Guarded.empty() && F.Incoming > 1) {
          Work += F.Code.size();
          if (llvm::any_of(F.Code,
                           [](const Region &R) { return R.K == Region::If; }))
            continue;
        }
      }
      const size_t Candidate =
          F.Code.empty() ? 0 : F.Incoming + Nodes[Next].Incoming;
      if (Candidate > Cost)
        continue;
      if (Candidate == Cost) {
        // Head can skip Action on the way to Latch, which retries at Head.
        // Guard Action before Latch, not Latch before Head: the latter
        // closes the short cycle first and nests a second loop around it.
        if (!Cost || Next != Tail || Nodes[Next].Paths.empty())
          continue;
        const auto &Retry = Nodes[Next].Paths.front();
        const auto &Head = Nodes[Retry.To];
        if (Head.Switch || Head.Paths.size() != 2 ||
            !llvm::all_of(Head.Paths, [&](const Path &P) {
              return P.To == Id || P.To == Next;
            }))
          continue;
      }
      Cost = Candidate;
      Tail = Id;
    }
    if (Tail == End)
      return false;
    auto &F = Nodes[Tail];
    // An ordinary prefix already contributes one edge into the join.
    // A terminal contributes none: all of its incoming edges are new.
    const unsigned Next = F.Paths.empty() ? Finish : F.Paths.front().To;
    auto &Join = Nodes[Next];
    unsigned Bypasses = Join.Incoming - F.Paths.size();
    unsigned Via = Next;
    List Bypass;
    // When the only other input also transfers values on a single
    // outgoing edge, let one choice cover both. In particular the
    // consumer should see both definitions on complementary paths,
    // not two independent tests separated by a potentially trapping read.
    if (Next < GuardedJoins.size() && GuardedJoins[Next] &&
        Join.Incoming == 2 && F.Paths.size() == 1 && !F.Code.empty() &&
        F.Code.back().K == Region::Copies) {
      Work += Order.size();
      for (unsigned Id : Order) {
        auto &Other = Nodes[Id];
        if (Id == Entry || Id == Tail || Id == Next || !Other.Live ||
            Other.Switch || Other.Paths.size() != 1 ||
            Other.Paths.front().To != Next || Other.Code.empty() ||
            Other.Code.back().K != Region::Copies ||
            (!Exits.empty() && !llvm::is_contained(Exits, Id)))
          continue;
        Via = Id;
        Bypasses = Other.Incoming;
        append(Bypass, Other.Code);
        Other.Live = false;
        break;
      }
    }
    // A shared prefix may be the sole entrance to the function end.
    // Keep it unconditional: a guard here suggests a missing return
    // after a non-returning call. Incoming copies still run first.
    if (!Bypasses)
      Join.Code.splice(Join.Code.begin(), F.Code);
    const bool Guard = !F.Code.empty();
    const unsigned Flag = Result.Flags;
    // A large switch can otherwise assign every tail's flag in every
    // case. Mark only the rarer route when initializing and consuming
    // the mark costs fewer writes than repeating the common value.
    const bool Sparse = Guard && std::max(F.Incoming, Bypasses) > 2;
    const bool MarkBypass = Sparse && F.Incoming > Bypasses;
    if (Guard) {
      ++Result.Flags;
      Result.Code.emplace_back(Region::Declare, Flag);
      if (Sparse)
        set(Result.Code, Flag, false);
    }
    for (unsigned Id : Order) {
      auto &N = Nodes[Id];
      if (!N.Live || Id == Tail)
        continue;
      Work += N.Paths.size();
      for (auto &P : N.Paths) {
        if (P.To != Tail && P.To != Via)
          continue;
        const bool Visit = P.To == Tail;
        if (Guard && (!Sparse || Visit != MarkBypass))
          set(P.Code, Flag, Sparse || Visit);
        P.To = Next;
      }
    }
    Join.Incoming = Bypasses + F.Incoming;
    if (Guard) {
      List Prefix;
      if (Sparse) {
        // Consume before a possible early exit or retry. Each mark is
        // immediately followed by this join on the original edge.
        auto &Marked = MarkBypass ? Bypass : F.Code;
        Marked.emplace_front(Region::Set, Flag).Condition = {Test::Constant, 0,
                                                             true};
      }
      choice(Prefix, {Test::Flag, Flag, MarkBypass}, std::move(F.Code),
             std::move(Bypass));
      Join.Code.splice(Join.Code.begin(), Prefix);
    }
    F.Live = false;
    return true;
  }

  // An outside edge can skip the head on the first iteration. Its own
  // copies run before the saved choice. Consume the shortcut immediately:
  // a retry must always start at the real head. With several entrances
  // the first trip can skip another gate. Start all gates at the head
  // and change only the one selected by the incoming edge.
  void joinEntrances(llvm::ArrayRef<unsigned> Order,
                     llvm::ArrayRef<unsigned> Member, unsigned Head,
                     unsigned Alternate, bool Sparse) {
    const unsigned Flag = Result.Flags++;
    Result.Code.emplace_back(Region::Declare, Flag);
    if (Sparse)
      set(Result.Code, Flag, true);
    for (unsigned Id : Order) {
      if (!Nodes[Id].Live || Member[Id] == Head)
        continue;
      Work += Nodes[Id].Paths.size();
      for (auto &P : Nodes[Id].Paths) {
        if (P.To != Head && P.To != Alternate)
          continue;
        if (!Sparse || P.To == Alternate)
          set(P.Code, Flag, P.To == Head);
        if (P.To == Alternate) {
          --Nodes[Alternate].Incoming;
          ++Nodes[Head].Incoming;
          P.To = Head;
        }
      }
    }

    const unsigned Original = Nodes.size();
    Nodes.emplace_back();
    auto &Gate = Nodes[Head];
    std::swap(Gate, Nodes.back());
    Gate.Incoming = std::exchange(Nodes.back().Incoming, 0);
    Gate.Condition = {Test::Flag, Flag};
    connect(Gate, Original);
    connect(Gate, Alternate);
    set(Gate.Paths.back().Code, Flag, true);
  }

  // A loop whose exit test is not at its head or latch may still have a
  // single entry. Walk predecessors of the retreating edges up to the head.
  // Reaching the function entry first means the loop has another entrance.
  // A strict postorder decrease on the remaining internal edges proves the
  // cut body acyclic; neither break nor continue can hit a nested open scope.
  enum class Cut { Unchanged, Reduced, Failed };
  Cut cutLoop(llvm::ArrayRef<unsigned> Order, bool SplitExits,
              unsigned MaxAlternates = 0) {
    std::vector<llvm::SmallVector<unsigned, 2>> Preds(Nodes.size());
    std::vector<unsigned> Position(Nodes.size());
    for (auto [I, Id] : llvm::enumerate(Order)) {
      if (!Nodes[Id].Live)
        continue;
      Position[Id] = I;
      for (const auto &P : Nodes[Id].Paths)
        if (P.To != End)
          Preds[P.To].push_back(Id);
    }
    std::vector<unsigned> Member(Nodes.size(), End);
    for (unsigned Head : Order) {
      // A redirected edge can run backwards in the original postorder
      // without being a retry. In particular, a second entrance must
      // never turn the function end into one arm of a loop header.
      if (Head == Last || !Nodes[Head].Live)
        continue;
      llvm::SmallVector<unsigned, 16> Body;
      Member[Head] = Head;
      auto Include = [&](unsigned Id) {
        if (Member[Id] != Head) {
          Member[Id] = Head;
          Body.push_back(Id);
        }
      };
      for (unsigned From : Preds[Head])
        if (Position[From] < Position[Head])
          Include(From);
      // A sole switch can retry one case at its own head and still
      // have multiple distinct exits. It needs a cut even without a
      // second block on the backedge.
      if (Body.empty() &&
          (!SplitExits || !llvm::is_contained(Preds[Head], Head)))
        continue;
      llvm::SmallVector<unsigned, 2> Alternates;
      bool TooMany = false;
      for (size_t I = 0; I < Body.size() && !TooMany; ++I) {
        if (Body[I] == Entry)
          break;
        for (unsigned From : Preds[Body[I]]) {
          if (++Work > limits::ir::kSourceRegionWork)
            return Cut::Failed;
          // Internal edges other than retries must decrease in
          // postorder. A later predecessor must enter from outside.
          if (MaxAlternates && Position[From] > Position[Head]) {
            if (Alternates.empty() || Alternates.back() != Body[I]) {
              if (Alternates.size() == MaxAlternates) {
                TooMany = true;
                break;
              }
              Alternates.push_back(Body[I]);
            }
          } else {
            Include(From);
          }
        }
      }
      if (TooMany || (Head != Entry && Member[Entry] == Head))
        continue;
      Body.push_back(Head);
      llvm::SmallVector<unsigned, 2> Exits;
      auto CollectExits = [&] {
        Exits.clear();
        for (unsigned Id : Body) {
          // Open terminal arms belong to an unfinished switch.
          if (!SplitExits && Nodes[Id].Switch)
            return false;
          for (const auto &P : Nodes[Id].Paths) {
            if (P.To == End) {
              if (!SplitExits)
                return false;
            } else if (Member[P.To] == Head) {
              if (P.To != Head && Position[P.To] >= Position[Id])
                return false;
            } else if (!llvm::is_contained(Exits, P.To)) {
              Exits.push_back(P.To);
              if (Exits.size() > 2)
                return true;
            }
          }
        }
        return true;
      };
      if (!CollectExits())
        continue;
      // A single continuation belongs after the loop, even when its
      // only predecessors are inside the loop.
      if (SplitExits && Exits.size() > 1) {
        const size_t Original = Body.size();
        // A private test beyond the retreating edges may itself lead
        // to the same exits. Extend the acyclic body only along strictly
        // decreasing edges, and only when *every* entrance is ours.
        Work += Order.size();
        for (unsigned Id : llvm::reverse(Order)) {
          if (Id == Entry || Id == Last || !Nodes[Id].Live ||
              Member[Id] == Head || Preds[Id].empty())
            continue;
          Work += Preds[Id].size();
          if (Work > limits::ir::kSourceRegionWork)
            return Cut::Failed;
          if (llvm::all_of(Preds[Id], [&](unsigned From) {
                return Member[From] == Head && Position[From] > Position[Id];
              }))
            Include(Id);
        }
        if (Body.size() != Original && !CollectExits())
          continue;
      }
      if (Exits.size() > 2) {
        // Collapse a shared exit prefix before moving unrelated tails.
        // Recompute the loop on the smaller graph, never reuse stale edges.
        if (guardSharedTail(Order, SplitExits, Exits))
          return Cut::Reduced;
        continue;
      }
      const unsigned Flag = Result.Flags;
      if (Exits.size() == 2)
        ++Result.Flags;
      for (unsigned Id : Body)
        for (auto &P : Nodes[Id].Paths) {
          if (P.To == End)
            continue;
          if (P.To == Head) {
            P.Code.emplace_back(Region::Continue);
          } else if (Member[P.To] != Head) {
            if (Exits.size() == 2)
              set(P.Code, Flag, P.To == Exits.front());
            P.Code.emplace_back(Region::Break);
          } else {
            continue;
          }
          --Nodes[P.To].Incoming;
          P.To = End;
        }
      for (unsigned Alternate : Alternates) {
        Body.push_back(Nodes.size());
        joinEntrances(Order, Member, Head, Alternate, Alternates.size() > 1);
      }
      {
        llvm::SaveAndRestore<unsigned> Scope(Entry, Head);
        if (!contract(Body, /*FindLoops=*/false))
          return Cut::Failed;
      }
      Nodes.resize(Nodes.size() - Alternates.size());
      auto &Header = Nodes[Head];
      List Statements;
      append(Statements, Header.Code);
      if (!Statements.empty() && Statements.back().K == Region::Continue)
        Statements.pop_back();
      if (Exits.size() == 2) {
        Header.Code.emplace_back(Region::Declare, Flag);
        Header.Condition = {Test::Flag, Flag};
      }
      Header.Code.emplace_back(Region::Loop)
          .Arms.push_back(std::move(Statements));
      for (unsigned Exit : Exits)
        connect(Header, Exit);
      return Cut::Reduced;
    }
    return Cut::Unchanged;
  }

  // An acyclic prefix can leave for one shared finish from many places.
  // Spell each transfer as a break *after* its own copies. This keeps the
  // local values of independent arms inside their defining control paths
  // instead of sinking both arms into a sequence of correlated flags.
  Cut cutFinish(llvm::ArrayRef<unsigned> Order, bool SplitExits) {
    unsigned Finish = End;
    std::vector<bool> Seen(Nodes.size());
    for (unsigned Id : Order) {
      const auto &N = Nodes[Id];
      if (!N.Live)
        continue;
      if (!SplitExits && N.Switch)
        return Cut::Unchanged;
      // A switch relays outer breaks as it closes. A cycle, however,
      // would give those breaks a different enclosing loop.
      for (const auto &P : N.Paths)
        if (P.To == End ? !SplitExits : !Seen[P.To])
          return Cut::Unchanged;
      Seen[Id] = true;
      if (N.Paths.empty() && N.Incoming > 1) {
        if (Finish != End && !SplitExits)
          return Cut::Unchanged;
        // Other shared terminals may remain inside the prefix, provided
        // the inner contraction accounts for all of them.
        if (Finish == End || Id == Last ||
            (Finish != Last && Nodes[Finish].Incoming < N.Incoming))
          Finish = Id;
      }
    }
    // A scope needs a conditional exit. Splitting the joins of two
    // unconditional shared tails leaves two disconnected terminal nodes
    // instead of a useful early break.
    if (Finish == End || (Last != End && Finish != Last) ||
        llvm::none_of(Order, [&](unsigned Id) {
          const auto &F = Nodes[Id];
          return F.Live && F.Paths.size() == 2 &&
                 (F.Paths[0].To == Finish || F.Paths[1].To == Finish);
        }))
      return Cut::Unchanged;
    Nodes[Finish].Live = false;
    for (unsigned Id : Order)
      if (Nodes[Id].Live)
        for (auto &P : Nodes[Id].Paths)
          if (P.To == Finish) {
            P.Code.emplace_back(Region::Break);
            P.To = End;
          }
    if (!contract(Order, /*FindLoops=*/false))
      return Cut::Failed;
    auto &Code = Nodes[Entry].Code;
    List Prefix;
    append(Prefix, Code);
    if (!Prefix.empty() && Prefix.back().K == Region::Break)
      Prefix.pop_back();
    auto &Scope = Code.emplace_back(Region::DoWhile);
    Scope.Condition = {Test::Constant, 0, true};
    Scope.Arms.push_back(std::move(Prefix));
    append(Code, Nodes[Finish].Code);
    return Cut::Reduced;
  }

  // Reads on two different paths may each trap before publishing a
  // value to a common join. Giving those paths separate saved conditions
  // can make the use appear reachable along neither definition. Group
  // the reads under one choice, without assuming that either must trap.
  void joinGuardedInputs(llvm::SmallVectorImpl<unsigned> &Order) {
    if (Guarded.empty() || Guarded[Entry].KeepGuard)
      return;

    // First mark the paths that need not cross a guarded read.
    const unsigned N = Guarded.size();
    std::vector<unsigned> Owner(N, End), Queue{Entry};
    auto Shared = [&](unsigned Id) {
      const auto &B = Guarded[Id];
      // A bare copy edge has no reader or condition to pair.
      return B.KeepGuard && !B.Switch && (!B.Empty || B.Edges.size() > 1) &&
             Nodes[Id].Incoming > 1;
    };
    unsigned Inputs = 0;
    Owner[Entry] = Entry;
    for (size_t I = 0; I < Queue.size(); ++I) {
      const auto &B = Guarded[Queue[I]];
      if (B.KeepGuard) {
        if (Shared(Queue[I]))
          ++Inputs;
        continue;
      }
      Work += B.Edges.size();
      for (auto E : B.Edges)
        if (Owner[E.Target] == End) {
          Owner[E.Target] = Entry;
          Queue.push_back(E.Target);
        }
    }
    if (Inputs < 2 || Queue.size() == N)
      return;

    // Find the last value transfer every path makes before reaching
    // ordinary flow. A back edge, a second entrance or different exits
    // prevent the match. Work in the original postorder.
    std::vector<unsigned> Exit(N, End), Join(N, End);
    for (unsigned I : Order) {
      const auto &B = Guarded[I];
      if (Owner[I] == Entry && !B.KeepGuard) {
        Exit[I] = I;
        continue;
      }
      if (B.Edges.empty())
        continue;
      auto Consumer = [&](auto E) {
        if (Owner[E.Target] == Entry)
          return End;
        if (Join[E.Target] != End)
          return Join[E.Target];
        return E.HasCopies ? E.Target : End;
      };
      unsigned To = Exit[B.Edges.front().Target];
      unsigned Value = Consumer(B.Edges.front());
      if (To == End)
        continue;
      Work += B.Edges.size();
      for (auto E : B.Edges) {
        if (Exit[E.Target] != To ||
            (Owner[E.Target] == Entry && Guarded[E.Target].KeepGuard)) {
          To = Value = End;
          break;
        }
        if (Value != Consumer(E))
          Value = End;
      }
      Exit[I] = To;
      Join[I] = Value;
    }

    // A single entrance can keep its original guard. Only join two
    // shared readers for the same publication and never pair a reader
    // twice. Avoid adding a choice around two plain fallthroughs.
    std::vector<unsigned> Gate(N, End);
    for (unsigned A : Queue) {
      if (!Shared(A) || Join[A] == End)
        continue;
      auto &Other = Owner[Join[A]];
      if (Other == End) {
        Other = A;
        continue;
      }
      if (Gate[Other] != End ||
          (Guarded[A].Edges.size() == 1 && Guarded[Other].Edges.size() == 1))
        continue;
      const unsigned Flag = Result.Flags++;
      Result.Code.emplace_back(Region::Declare, Flag);
      Gate[A] = Gate[Other] = Nodes.size();
      Order.push_back(Nodes.size());
      auto &F = Nodes.emplace_back();
      F.Condition = {Test::Flag, Flag};
      connect(F, A);
      connect(F, Other);
      GuardedJoins.resize(N);
      GuardedJoins[Exit[A]] = true;
    }
    if (Nodes.size() == N)
      return;

    // Select the arm after each edge's own transfers. Only this
    // private test intervenes before its original destination.
    for (unsigned I = 0; I < N; ++I) {
      Work += Nodes[I].Paths.size();
      for (auto &P : Nodes[I].Paths) {
        if (P.To == End || Gate[P.To] == End)
          continue;
        auto &F = Nodes[Gate[P.To]];
        set(P.Code, F.Condition.Index, F.Paths.front().To == P.To);
        --Nodes[P.To].Incoming;
        ++F.Incoming;
        P.To = Gate[P.To];
      }
    }
  }

  // Two dispatches can reach the same tests on their way to a retry
  // or finish. Select the test on entry, then overwrite that choice
  // with its result. Never repeat a test, copy or any part of an arm.
  bool mergeTests(llvm::ArrayRef<unsigned> Order) {
    llvm::SmallDenseMap<std::pair<unsigned, unsigned>, unsigned, 8> Seen;
    for (unsigned Id : Order) {
      auto &N = Nodes[Id];
      if (!N.Live || N.Switch || N.Paths.size() != 2 || Id == Entry ||
          N.Incoming < 2)
        continue;
      const unsigned Y = N.Paths[0].To, Z = N.Paths[1].To;
      if (Y == End || Z == End || Y == Id || Z == Id || Y == Z)
        continue;
      const std::pair<unsigned, unsigned> Ends = std::minmax(Y, Z);
      auto [I, New] = Seen.try_emplace(Ends, Id);
      if (New)
        continue;
      if (Tests == Pairs::Unseen) {
        Tests = Pairs::Found;
        return false;
      }
      const unsigned Peer = I->second;
      auto &Other = Nodes[Peer];
      const unsigned Flag = Result.Flags++;
      Result.Code.emplace_back(Region::Declare, Flag);
      for (unsigned Parent : Order) {
        auto &P = Nodes[Parent];
        if (!P.Live)
          continue;
        Work += P.Paths.size();
        for (auto &Edge : P.Paths)
          if (Edge.To == Id || Edge.To == Peer) {
            set(Edge.Code, Flag, Edge.To == Id);
            Edge.To = Id;
          }
      }
      List Here, There;
      publish(Here, N, Y, Flag);
      publish(There, Other, Y, Flag);
      N.Incoming += Other.Incoming;
      Other.Live = false;
      choice(N.Code, {Test::Flag, Flag}, std::move(Here), std::move(There));
      N.Condition = {Test::Flag, Flag};
      connect(N, Y);
      connect(N, Z);
      return true;
    }
    return false;
  }

  bool contract(llvm::ArrayRef<unsigned> Input, bool FindLoops,
                bool JoinEntries = false) {
    // Keep the original postorder, but do not repeatedly visit the many
    // statements already absorbed into a small set of live fragments.
    llvm::SmallVector<unsigned, 32> Order(Input.begin(), Input.end());
    if (FindLoops)
      joinGuardedInputs(Order);
    bool AllowPaired = false, SplitExits = false;
    while (true) {
      bool Changed = false;
      Work += Order.size();
      llvm::erase_if(Order, [&](unsigned Id) { return !Nodes[Id].Live; });
      for (unsigned Id : Order) {
        auto &N = Nodes[Id];
        if (!N.Live)
          continue;
        while (
            simple(Id) ||
            (AllowPaired && (paired(Id) || (SplitExits && twoWaySwitch(Id))))) {
          if (++Work > limits::ir::kSourceRegionWork)
            return false;
          Changed = true;
        }
      }
      if (Work > limits::ir::kSourceRegionWork)
        return false;
      if (Nodes[Entry].Paths.empty())
        return llvm::none_of(
            Order, [&](unsigned Id) { return Id != Entry && Nodes[Id].Live; });
      if (Changed)
        continue;
      if (!AllowPaired) {
        if (FindLoops) {
          switch (cutLoop(Order, SplitExits)) {
          case Cut::Reduced:
            continue;
          case Cut::Failed:
            return false;
          case Cut::Unchanged:
            break;
          }
        }
        AllowPaired = true;
        continue;
      }
      if (FindLoops) {
        const auto Finish = cutFinish(Order, SplitExits);
        if (Finish != Cut::Unchanged)
          return Finish == Cut::Reduced;
      }
      // Prefer a simple join over a flag carried around a loop.
      AllowPaired = false;
      // Two dispatches may share the very same retry and finish tests.
      // Keep these together before moving either destination. As with
      // guard motion, never separate this work from a failing input.
      if (JoinEntries && Scope == LocalScope::Function && Guarded.empty() &&
          Tests != Pairs::Found && mergeTests(Order))
        continue;
      if (guardSharedTail(Order, SplitExits))
        continue;
      if (FindLoops) {
        switch (cutLoop(Order, SplitExits, /*MaxAlternates=*/1)) {
        case Cut::Reduced:
          continue;
        case Cut::Failed:
          return false;
        case Cut::Unchanged:
          break;
        }
      }
      // Split switch exits only when ordinary joins have stalled. A
      // transparent edge or common latch may eliminate the need for a
      // saved choice (and for another scope) altogether.
      if (SplitExits && llvm::none_of(Order, [&](unsigned Id) {
            return Nodes[Id].Live && paired(Id, Order);
          })) {
        // Two dispatches can share several actions of the same loop.
        // Prefer keeping a shared return to moving these actions behind
        // a ladder of saved decisions. Bound that ladder like any guard.
        if (JoinEntries &&
            cutLoop(Order, /*SplitExits=*/true,
                    limits::ir::kSourceRegionGuardDepth) == Cut::Reduced)
          continue;
        return false;
      }
      SplitExits = true;
    }
  }

  bool assemble(llvm::ArrayRef<Block> Blocks, llvm::ArrayRef<unsigned> Order,
                bool DuplicateReturns) {
    // The last register move (or a split PHI edge) often precedes a
    // shared return. Keep these two together, instead of saving a separate
    // guard at every exit just to select the final return value.
    auto CanReturn = [&](const Block &B) {
      return DuplicateReturns &&
             (B.ReturnOnly ||
              (B.ReturnPrefix && !B.Switch && B.Edges.size() == 1 &&
               Blocks[B.Edges.front().Target].ReturnOnly));
    };
    for (unsigned Id : Order) {
      auto &N = Nodes[Id];
      const auto &B = Blocks[Id];
      if (Id != Entry && CanReturn(B)) {
        N.Live = false;
        continue;
      }
      if (!B.Empty)
        N.Code.emplace_back(Region::Body, Id);
      N.Condition = {Test::Branch, Id};
      N.Switch = B.Switch;
      for (const auto &E : B.Edges) {
        auto &P = N.Paths.emplace_back(E.Target);
        if (E.HasCopies)
          P.Code.emplace_back(Region::Copies, Id, E.Target);
        const auto &Next = Blocks[E.Target];
        if (CanReturn(Next)) {
          if (!Next.Empty)
            P.Code.emplace_back(Region::Body, E.Target);
          if (!Next.ReturnOnly) {
            const auto &Last = Next.Edges.front();
            if (Last.HasCopies)
              P.Code.emplace_back(Region::Copies, E.Target, Last.Target);
            P.Code.emplace_back(Region::Body, Last.Target);
          }
          P.To = End;
        } else {
          ++Nodes[E.Target].Incoming;
        }
      }
    }
    if (!contract(Order, /*FindLoops=*/true,
                  /*JoinEntries=*/!DuplicateReturns))
      return false;
    append(Result.Code, Nodes[Entry].Code);
    if (Scope == LocalScope::Function)
      Sections.run(Result.Code, Guarded);
    // A sibling arm cannot see block-local values. Keep transfers
    // behind their original guards when any input can fail early.
    return Sections.finish(Result.Code,
                           Scope == LocalScope::Function && Guarded.empty());
  }

public:
  Planner(size_t Count, unsigned Entry, LocalScope Scope)
      : Nodes(Count), Entry(Entry), Scope(Scope) {}

  std::optional<Plan> run(llvm::ArrayRef<Block> Blocks) {
    // Postorder makes a long line of diamonds one bottom-up pass. Use the
    // function's successor order, never a hash table's iteration order.
    std::vector<unsigned> Order;
    std::vector<bool> Visited(Blocks.size());
    llvm::SmallVector<std::pair<unsigned, size_t>, 32> Stack;
    Stack.emplace_back(Entry, 0);
    Visited[Entry] = true;
    while (!Stack.empty()) {
      auto &[Id, Index] = Stack.back();
      const auto &B = Blocks[Id];
      if (Index == B.Edges.size()) {
        if ((!B.Switch && B.Edges.size() > 2) ||
            (B.Edges.empty() ? B.Empty || B.Switch : B.ReturnOnly))
          return std::nullopt;
        if (B.KeepGuard)
          Guarded = Blocks;
        if (B.MustBeLast) {
          if (Last != End || !B.Edges.empty() || B.ReturnOnly)
            return std::nullopt;
          Last = Id;
        }
        Order.push_back(Id);
        Stack.pop_back();
        continue;
      }
      const auto To = B.Edges[Index++].Target;
      if (To >= Blocks.size() || ++Work > limits::ir::kSourceRegionWork)
        return std::nullopt;
      if (!Visited[To]) {
        Visited[To] = true;
        Stack.emplace_back(To, 0);
      }
    }
    if (Order.size() != Blocks.size())
      return std::nullopt;

    // A short return is usually clearer on its incoming edges. But it
    // may be the join that lets two other shared tails converge. Keep
    // that join if splitting it loses the plan. Use a saved decision for
    // parallel tests only if we actually found such a pair and neither
    // layout worked. Reuse the validated order and a single work budget.
    const bool HasReturns =
        llvm::any_of(Blocks, [](const Block &B) { return B.ReturnOnly; });
    auto Retry = [&] {
      if (Work >= limits::ir::kSourceRegionWork)
        return false;
      Nodes.clear();
      GuardedJoins.clear();
      Nodes.resize(Blocks.size());
      Result = {};
      return assemble(Blocks, Order, /*DuplicateReturns=*/false);
    };
    if (!assemble(Blocks, Order, /*DuplicateReturns=*/HasReturns) &&
        (!HasReturns || !Retry())) {
      if (Tests != Pairs::Found)
        return std::nullopt;
      Tests = Pairs::Join;
      if (!Retry())
        return std::nullopt;
    }
    simplifyPrivateDecisions(Result);
    if (Scope == LocalScope::Function)
      Sections.finishLoops(Result.Code);
    return std::move(Result);
  }
};

} // namespace

std::optional<Plan> build(llvm::ArrayRef<Block> Blocks, unsigned Entry,
                          LocalScope Scope) {
  if (Entry >= Blocks.size() || Blocks.size() > limits::ir::kSourceRegionBlocks)
    return std::nullopt;
  return Planner(Blocks.size(), Entry, Scope).run(Blocks);
}

} // namespace neverd::source_regions
