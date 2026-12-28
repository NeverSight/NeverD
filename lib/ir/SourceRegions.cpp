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

#include "llvm/ADT/STLExtras.h"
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

void choice(List &Into, Test TestValue, List Yes, List No = {}) {
  if (Yes.empty() && !No.empty()) {
    std::swap(Yes, No);
    TestValue = TestValue.inverted();
  }
  // Even with no copies, testing an original condition can have effects.
  if (Yes.empty() && TestValue.K == Test::Flag)
    return;
  auto &If = Into.emplace_back(Region::If);
  If.Condition = TestValue;
  If.Arms.resize(2);
  If.Arms[0] = std::move(Yes);
  If.Arms[1] = std::move(No);
}

void set(List &Into, unsigned Flag, bool Value) {
  Into.emplace_back(Region::Set, Flag).Condition = {Test::Constant, 0, !Value};
}

bool linearStep(const Region &Op) {
  return Op.K == Region::Copies || Op.K == Region::Body || Op.K == Region::Set;
}

// The short exit may select a value before rejoining, but it must not
// introduce another ladder or transfer. Keep that choice on its own edge.
bool ladderExit(const List &Arm) {
  auto Tail = llvm::find_if_not(Arm, linearStep);
  if (Tail == Arm.end())
    return true;
  return Tail->K == Region::If && std::next(Tail) == Arm.end() &&
         llvm::all_of(Tail->Arms, [](const List &Branch) {
           return llvm::all_of(Branch, linearStep);
         });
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

void flattenLadder(List &Code, List::iterator At, unsigned &Flags) {
  auto &R = *At;
  const Region *Next = &R;
  unsigned Depth = 1;
  while (auto Arm = ladderArm(*Next)) {
    ++Depth;
    Next = &Next->Arms[*Arm].back();
  }
  if (Depth < limits::ir::kSourceRegionGuardDepth)
    return;

  // The new one-pass scope can be inside a real loop. A short arm must
  // leave for the common latch; an existing break must still leave the
  // enclosing loop. Relay that transfer once, without copying the latch or
  // reevaluating its condition. Don't capture a continue (even in a switch).
  llvm::SmallVector<std::pair<List *, List::iterator>, 4> Breaks;
  struct Scope {
    List *Arm;
    bool InSwitch;
  };
  llvm::SmallVector<Scope, 8> Pending{{&R.Arms[0], false}, {&R.Arms[1], false}};
  while (!Pending.empty()) {
    auto [Arm, InSwitch] = Pending.pop_back_val();
    for (auto I = Arm->begin(); I != Arm->end(); ++I) {
      if (I->K == Region::Continue)
        return;
      if (I->K == Region::Break && !InSwitch)
        Breaks.emplace_back(Arm, I);
      // A nested loop owns both transfers. A switch owns only break;
      // a continue in a case would still reach the enclosing loop.
      if (I->K == Region::If || I->K == Region::Switch)
        for (auto &A : I->Arms)
          Pending.push_back({&A, InSwitch || I->K == Region::Switch});
    }
  }
  if (!Breaks.empty()) {
    const unsigned Exit = Flags++;
    Code.emplace(At, Region::Declare, Exit);
    Code.emplace(At, Region::Set, Exit)->Condition = {Test::Constant, 0, true};
    for (auto &[Arm, Leave] : Breaks)
      Arm->emplace(Leave, Region::Set, Exit)->Condition = {Test::Constant};
    auto TestExit = Code.emplace(std::next(At), Region::If);
    TestExit->Condition = {Test::Flag, Exit};
    TestExit->Arms.resize(2);
    TestExit->Arms[0].emplace_back(Region::Break);
  }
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
void guardExit(List &Code, List::iterator At, Region::Kind Exit) {
  auto &Choice = *At;
  for (unsigned Side : {0u, 1u}) {
    if (!llvm::all_of(Choice.Arms[Side], linearStep) ||
        llvm::none_of(Choice.Arms[!Side],
                      [](const Region &R) { return !R.Arms.empty(); }))
      continue;
    if (Side) {
      Choice.Arms[0].swap(Choice.Arms[1]);
      Choice.Condition = Choice.Condition.inverted();
    }
    Choice.Arms[0].emplace_back(Exit);
    Code.splice(std::next(At), Choice.Arms[1]);
    return;
  }
}

bool readable(List &Code, unsigned &Flags, unsigned Depth = 0,
              std::optional<Region::Kind> AtEnd = {}) {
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
      flattenLadder(Code, It, Flags);
    }
    // A real trailing condition is not an implicit exit. In particular
    // a renderer may test it inside the loop's closing brace.
    std::optional<Region::Kind> Exit;
    if (It->K == Region::Loop)
      Exit = Region::Continue;
    else if (It->K == Region::DoWhile && It->Condition.K == Test::Constant &&
             It->Condition.Invert)
      Exit = Region::Break;
    for (auto &Arm : It->Arms)
      if (!readable(Arm, Flags, Depth + 1, Exit))
        return false;
  }
  return true;
}

class Planner {
  std::vector<Fragment> Nodes;
  Plan Result;
  unsigned Entry;
  size_t Work = 0;

  bool privateToParent(unsigned Id) const {
    return Id != End && Id != Entry && Nodes[Id].Incoming == 1;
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
      auto &Switch = N.Code.emplace_back(Region::Switch, N.Condition.Index);
      for (auto &P : N.Paths) {
        if (P.To != End)
          P.Code.emplace_back(P.To == Id ? Region::Continue : Region::Break);
        Switch.Arms.push_back(std::move(P.Code));
      }
    } else if (N.Paths.size() == 2) {
      auto &Yes = N.Paths[0];
      auto &No = N.Paths[1];
      if (Yes.To == End || No.To == End) {
        const bool Flip =
            No.To == End && (Yes.To != End || No.Code.size() < Yes.Code.size());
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
        if (!privateToParent(P.To))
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

  // Two tests can converge on the same pair of destinations, but carry
  // different values on their edges. Snapshot the decision, never the text
  // of an expression to be evaluated again after an intervening store/call.
  bool paired(unsigned Id) {
    auto &N = Nodes[Id];
    if (N.Switch || N.Paths.size() != 2)
      return false;
    for (unsigned Side : {0u, 1u}) {
      const unsigned Child = N.Paths[Side].To;
      const unsigned Other = N.Paths[!Side].To;
      if (!privateToParent(Child))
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
      if (Both && (!privateToParent(Other) || !Binary(Other) ||
                   !llvm::all_of(Nodes[Other].Paths, [&](const Path &P) {
                     return P.To == A || P.To == B;
                   })))
        continue;
      // A chain of short-circuit tests can share one snapshot. Move its
      // declaration to the common scope instead of copying flag to flag.
      auto &First = Nodes[Child];
      const bool Reuse = First.Condition.K == Test::Flag;
      // When both arms branch, choose the arm which already owns a
      // decision. Its sibling can publish into the same outer declaration.
      if (Both && !Reuse && Nodes[Other].Condition.K == Test::Flag)
        continue;
      const unsigned Flag = Reuse ? First.Condition.Index : Result.Flags++;
      if (Reuse) {
        auto Decl = llvm::find_if(First.Code, [&](const Region &R) {
          return R.K == Region::Declare && R.Index == Flag;
        });
        assert(Decl != First.Code.end() && "a decision owns its declaration");
        N.Code.splice(N.Code.end(), First.Code, Decl);
      } else {
        N.Code.emplace_back(Region::Declare, Flag);
      }
      auto Bind = [&](Path &P) {
        auto &F = Nodes[P.To];
        append(P.Code, F.Code);
        const bool Flip = F.Paths[0].To != A;
        if (!Reuse || &F != &First)
          P.Code.emplace_back(Region::Set, Flag).Condition =
              Flip ? F.Condition.inverted() : F.Condition;
        choice(P.Code, {Test::Flag, Flag}, std::move(F.Paths[Flip].Code),
               std::move(F.Paths[!Flip].Code));
        disconnect(F);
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

  // A shared block X which always runs on to Y can live just inside Y:
  // enter-X edges set a flag; direct-to-Y edges clear it. This also handles
  // a retry that enters at the comparison once and at the reload thereafter.
  // Both kinds of edge still publish their own copies, including X -> Y.
  bool guardSharedTail(llvm::ArrayRef<unsigned> Order,
                       llvm::ArrayRef<unsigned> Exits = {}) {
    unsigned Tail = End;
    size_t Cost = std::numeric_limits<size_t>::max();
    for (unsigned Id : Order) {
      const auto &F = Nodes[Id];
      if (!F.Live || Id == Entry || F.Switch || F.Paths.size() != 1)
        continue;
      const unsigned Next = F.Paths.front().To;
      if (Next == Entry || Next == Id || Next == End)
        continue;
      if (!Exits.empty() &&
          (!llvm::is_contained(Exits, Id) || !llvm::is_contained(Exits, Next)))
        continue;
      const size_t Candidate =
          F.Code.empty() ? 0 : F.Incoming + Nodes[Next].Incoming;
      if (Candidate > Cost)
        continue;
      if (Candidate == Cost) {
        // Head can skip Action on the way to Latch, which retries at Head.
        // Guard Action before Latch, not Latch before Head: the latter
        // closes the short cycle first and nests a second loop around it.
        if (!Cost || Next != Tail)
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
    const unsigned Next = F.Paths.front().To;
    const bool Guard = !F.Code.empty();
    const unsigned Flag = Result.Flags;
    if (Guard) {
      ++Result.Flags;
      Result.Code.emplace_back(Region::Declare, Flag);
    }
    for (unsigned Id : Order) {
      auto &N = Nodes[Id];
      if (!N.Live || Id == Tail)
        continue;
      Work += N.Paths.size();
      for (auto &P : N.Paths) {
        if (P.To != Tail && P.To != Next)
          continue;
        if (Guard)
          set(P.Code, Flag, P.To == Tail);
        P.To = Next;
      }
    }
    auto &Join = Nodes[Next];
    Join.Incoming += F.Incoming - 1;
    if (Guard) {
      List Prefix;
      choice(Prefix, {Test::Flag, Flag}, std::move(F.Code));
      Join.Code.splice(Join.Code.begin(), Prefix);
    }
    F.Live = false;
    return true;
  }

  // A second entrance can skip a prefix on the first iteration. Route
  // just the external edges through one decision, after their own copies.
  // Taking the short entrance restores the normal start for every retry.
  // The original head lives in a temporary fragment until the body closes.
  void joinEntrances(llvm::ArrayRef<unsigned> Order,
                     llvm::ArrayRef<unsigned> Member, unsigned Head,
                     unsigned Alternate) {
    const unsigned Flag = Result.Flags++;
    Result.Code.emplace_back(Region::Declare, Flag);
    for (unsigned Id : Order) {
      if (!Nodes[Id].Live || Member[Id] == Head)
        continue;
      Work += Nodes[Id].Paths.size();
      for (auto &P : Nodes[Id].Paths) {
        if (P.To != Head && P.To != Alternate)
          continue;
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
  Cut cutLoop(llvm::ArrayRef<unsigned> Order, bool AllowAlternate = false) {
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
      if (!Nodes[Head].Live)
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
      if (Body.empty())
        continue;
      unsigned Alternate = End;
      bool TooMany = false;
      for (size_t I = 0; I < Body.size() && !TooMany; ++I) {
        if (Body[I] == Entry)
          break;
        for (unsigned From : Preds[Body[I]]) {
          if (++Work > limits::ir::kSourceRegionWork)
            return Cut::Failed;
          // Internal edges other than retries must decrease in
          // postorder. A later predecessor must enter from outside.
          if (AllowAlternate && Position[From] > Position[Head]) {
            if (Alternate != End && Alternate != Body[I]) {
              TooMany = true;
              break;
            }
            Alternate = Body[I];
          } else {
            Include(From);
          }
        }
      }
      if (TooMany || (Head != Entry && Member[Entry] == Head))
        continue;
      Body.push_back(Head);
      llvm::SmallVector<unsigned, 2> Exits;
      bool OpenScope = false;
      for (unsigned Id : Body) {
        if (Nodes[Id].Switch) {
          OpenScope = true;
          break;
        }
        for (const auto &P : Nodes[Id].Paths) {
          if (P.To == End) {
            OpenScope = true;
            break;
          }
          if (Member[P.To] == Head)
            OpenScope |= P.To != Head && Position[P.To] >= Position[Id];
          else if (!llvm::is_contained(Exits, P.To))
            Exits.push_back(P.To);
        }
        if (OpenScope || Exits.size() > 2)
          break;
      }
      if (OpenScope)
        continue;
      if (Exits.size() > 2) {
        // Collapse a shared exit prefix before moving unrelated tails.
        // Recompute the loop on the smaller graph, never reuse stale edges.
        if (guardSharedTail(Order, Exits))
          return Cut::Reduced;
        continue;
      }
      const unsigned Flag = Result.Flags;
      if (Exits.size() == 2)
        ++Result.Flags;
      for (unsigned Id : Body)
        for (auto &P : Nodes[Id].Paths) {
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
      if (Alternate != End) {
        Body.push_back(Nodes.size());
        joinEntrances(Order, Member, Head, Alternate);
      }
      {
        llvm::SaveAndRestore<unsigned> Scope(Entry, Head);
        if (!contract(Body, /*FindLoops=*/false))
          return Cut::Failed;
      }
      if (Alternate != End)
        Nodes.pop_back();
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
  Cut cutFinish(llvm::ArrayRef<unsigned> Order) {
    unsigned Finish = End;
    std::vector<bool> Seen(Nodes.size());
    for (unsigned Id : Order) {
      const auto &N = Nodes[Id];
      if (!N.Live)
        continue;
      // No new break may be captured by a switch or by an unclosed loop.
      if (N.Switch)
        return Cut::Unchanged;
      for (const auto &P : N.Paths)
        if (P.To == End || !Seen[P.To])
          return Cut::Unchanged;
      Seen[Id] = true;
      if (N.Paths.empty() && N.Incoming > 1) {
        if (Finish != End)
          return Cut::Unchanged;
        Finish = Id;
      }
    }
    // A scope needs a conditional exit. Splitting the joins of two
    // unconditional shared tails leaves two disconnected terminal nodes
    // instead of a useful early break.
    if (Finish == End || llvm::none_of(Order, [&](unsigned Id) {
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

  bool contract(llvm::ArrayRef<unsigned> Order, bool FindLoops = true) {
    bool AllowPaired = false;
    while (true) {
      bool Changed = false;
      Work += Order.size();
      for (unsigned Id : Order) {
        auto &N = Nodes[Id];
        if (!N.Live)
          continue;
        while (simple(Id) || (AllowPaired && paired(Id))) {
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
          switch (cutLoop(Order)) {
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
        const auto Finish = cutFinish(Order);
        if (Finish != Cut::Unchanged)
          return Finish == Cut::Reduced;
      }
      // Prefer a simple join over a flag carried around a loop.
      if (!guardSharedTail(Order) &&
          (!FindLoops ||
           cutLoop(Order, /*AllowAlternate=*/true) != Cut::Reduced))
        return false;
      AllowPaired = false;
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
    if (!contract(Order))
      return false;
    append(Result.Code, Nodes[Entry].Code);
    return readable(Result.Code, Result.Flags);
  }

public:
  Planner(size_t Count, unsigned Entry) : Nodes(Count), Entry(Entry) {}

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

    // A short return is usually clearer on its incoming edges. But a
    // shared return can itself be the join that lets two other shared
    // tails converge. Keep that join if splitting it loses the plan. Reuse
    // the validated order, not any contractions, and charge both attempts
    // to the same work budget.
    if (!assemble(Blocks, Order, /*DuplicateReturns=*/true)) {
      if (Work >= limits::ir::kSourceRegionWork ||
          llvm::none_of(Blocks, [](const Block &B) { return B.ReturnOnly; }))
        return std::nullopt;
      Nodes.clear();
      Nodes.resize(Blocks.size());
      Result = {};
      if (!assemble(Blocks, Order, /*DuplicateReturns=*/false))
        return std::nullopt;
    }
    return std::move(Result);
  }
};

} // namespace

std::optional<Plan> build(llvm::ArrayRef<Block> Blocks, unsigned Entry) {
  if (Entry >= Blocks.size() || Blocks.size() > limits::ir::kSourceRegionBlocks)
    return std::nullopt;
  return Planner(Blocks.size(), Entry).run(Blocks);
}

} // namespace neverd::source_regions
