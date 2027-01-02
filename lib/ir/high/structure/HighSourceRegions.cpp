//===- HighSourceRegions.cpp - Structure residual source control ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The late HighIR body already contains the copies, loads and stores each
/// edge must perform. Recover regions over those statements, not the earlier
/// machine CFG. Reuse the source-flow owner's label and loop-scope decisions.
///
//===----------------------------------------------------------------------===//

#include "HighSourceRegions.h"

#include "../HighExprUseCounts.h"
#include "HighCFSimplifyDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"
#include "neverd/ir/high/HighExprVisits.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/loader/ExceptionEntryPoints.h"
#include "neverd/loader/SourceUnwind.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {
using namespace source_regions;

bool controlOnly(const HighSourceFlowNode &Node) {
  const auto *S = Node.Statement;
  if (!S)
    return true; // Trailing do-while test.
  switch (S->Kind) {
  case StmtKind::Nop:
  case StmtKind::Block:
  case StmtKind::If:
  case StmtKind::IfElse:
  case StmtKind::While:
  case StmtKind::For:
  case StmtKind::Switch:
  case StmtKind::DoWhile:
  case StmtKind::Continue:
  case StmtKind::Break:
    return true;
  case StmtKind::Goto:
    return S->GotoTarget != InvalidVA;
  default:
    return false;
  }
}

// A structured body may not have a single residual jump. In that
// case keep the existing spelling unless a new plan actually shortens
// the deepest path. A chain printed as else-if has just one level.
unsigned nesting(llvm::ArrayRef<HighStmt> Body) {
  unsigned Max = 0;
  for (const auto &S : Body) {
    auto Visit = [&](const auto &Arm, bool Joined = false) {
      if (!Arm.empty())
        Max = std::max(Max, unsigned(!Joined) + nesting(Arm));
    };
    auto CanJoin = [](llvm::ArrayRef<HighStmt> Arm) {
      return Arm.size() == 1 && (Arm.front().Kind == StmtKind::If ||
                                 Arm.front().Kind == StmtKind::IfElse);
    };
    const bool JoinElse = CanJoin(S.ElseBody);
    Visit(S.Body, !S.ElseBody.empty() && !JoinElse && CanJoin(S.Body));
    Visit(S.ElseBody, JoinElse);
    for (const auto &C : S.Cases)
      Visit(C.Body);
    Visit(S.DefaultBody);
  }
  return Max;
}

unsigned nesting(const Region::List &Code) {
  unsigned Max = 0;
  for (const auto &R : Code) {
    bool Joined = false;
    for (const auto &Arm : llvm::reverse(R.Arms)) {
      if (Arm.empty())
        continue;
      bool Join = R.K == Region::If && !R.Arms[1].empty() && !Joined &&
                  Arm.size() == 1 && Arm.front().K == Region::If;
      Max = std::max(Max, unsigned(!Join) + nesting(Arm));
      Joined |= Join;
    }
  }
  return Max;
}

// Only the part before the first implicit entry can change. If the
// entries are inside the last loop, keep its header and re-enter it
// explicitly instead of falling through into a handler.
struct OrdinaryPrefix {
  std::vector<HighStmt> &Body;
  size_t End;
  const HighStmt *Header = nullptr;
  const HighStmt *Continuation = nullptr;

  HighStmt Reset{};
  bool Rotated = false;

  bool isolate(HighSourceFlowGraph &G, HighFunc &Function);
  bool includesPrologue() const { return Reset.Kind == StmtKind::Assign; }
};

class HighRegions {
  HighSourceFlowGraph &Graph;
  const MovingBranchObserver &BeforeMove;
  std::vector<ExprPtr> Flags;
  struct Run {
    size_t First;
    size_t Last;
  };
  std::vector<Run> Runs;

  // Both the IR identity and the name after phi coalescing must be fresh,
  // including with respect to the results of a multi-output intrinsic.
  bool allocateFlags(const HighFunc &Function, unsigned Count) {
    if (!Count)
      return true;
    int LastId = limits::kVarRenameIdBase - 1, LastTag = -1;
    Arch TheArch = Arch::Unknown;
    auto Note = [&](const MedVar &V) {
      LastId = std::max(LastId, V.Id);
      LastTag = std::max<int>(LastTag, V.RenameTag);
      TheArch = V.TheArch;
    };
    HighExprSet Visited;
    auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
      if (!E || !Visited.insert(E.get()).second)
        return;
      if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi)
        Note(E->Var);
      for (const auto &Out : E->IntrinsicOutputs)
        Note(Out);
      for (const auto &Op : E->Operands)
        Self(Self, Op);
      Self(Self, E->IndirectTarget);
    };
    walkStmts(Function.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) { Visit(Visit, E); });
    });
    if (Count > unsigned(INT_MAX - LastId) ||
        Count > unsigned(INT16_MAX - LastTag))
      return false;
    for (unsigned I = 0; I < Count; ++I) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = ++LastId;
      V.RenameTag = ++LastTag;
      V.TheArch = TheArch;
      V.Size = 1;
      Flags.push_back(HighExpr::makeVar(V, NdType::makeInt(1, false)));
    }
    return true;
  }

  void setCondition(Test T, HighStmt &S, ExprPtr &E) const {
    if (T.K == Test::Constant) {
      E = HighExpr::makeConst(!T.Invert, 1);
      return;
    }
    const HighStmt *From = nullptr;
    if (T.K == Test::Flag) {
      E = Flags[T.Index];
    } else {
      const auto &Node = Graph.Nodes[Runs[T.Index].Last];
      E = Node.Test;
      From = Node.Statement;
      if (From) {
        S.Addr = From->Addr;
        S.NonEntryInstruction = From->NonEntryInstruction;
      }
    }
    // A branch tests its full operand. Assigning a wide operand directly to
    // a byte would turn values such as 0x100 into false.
    if (T.Invert)
      E = HighExpr::makeUnary(NdOp::BOOL_NOT, E);
    else if (S.Kind == StmtKind::Assign && T.K == Test::Branch &&
             (!E->Type || E->Type->Size != 1))
      E = HighExpr::makeUnary(NdOp::BOOL_NOT,
                              HighExpr::makeUnary(NdOp::BOOL_NOT, E));
    if (From && BeforeMove &&
        (S.Kind == StmtKind::Assign ||
         (From->Kind == StmtKind::If &&
          (S.Kind == StmtKind::IfElse || S.Kind == StmtKind::While ||
           S.Kind == StmtKind::DoWhile))))
      BeforeMove(*From, S);
  }

  std::vector<HighStmt> materialize(const Region::List &Code) const {
    std::vector<HighStmt> Out;
    Out.reserve(Code.size());
    for (const auto &R : Code) {
      if (R.K == Region::Declare)
        continue; // HighIR locals are declared by their uses.
      if (R.K == Region::Body) {
        const auto [First, Last] = Runs[R.Index];
        for (auto I = First;; I = Graph.Nodes[I].Successors.front()) {
          const auto &Node = Graph.Nodes[I];
          if (!controlOnly(Node))
            Out.push_back(*Node.Statement);
          if (I == Last)
            break;
        }
        continue;
      }
      HighStmt &S = Out.emplace_back();
      switch (R.K) {
      case Region::If:
        S.Body = materialize(R.Arms[0]);
        S.ElseBody = materialize(R.Arms[1]);
        if (S.Body.empty() && S.ElseBody.empty()) {
          S.Kind = StmtKind::ExprStmt;
          setCondition(R.Condition, S, S.Val);
        } else {
          S.Kind = S.ElseBody.empty() ? StmtKind::If : StmtKind::IfElse;
          setCondition(R.Condition, S, S.Cond);
        }
        break;
      case Region::Switch: {
        const auto &Original = *Graph.Nodes[Runs[R.Index].Last].Statement;
        S.Kind = StmtKind::Switch;
        S.Addr = Original.Addr;
        S.NonEntryInstruction = Original.NonEntryInstruction;
        S.SwitchExpr = Original.SwitchExpr;
        size_t Arm = 0;
        for (const auto &C : Original.Cases) {
          auto &Label = S.Cases.emplace_back();
          Label.Value = C.Value;
          Label.FallsThrough = C.FallsThrough;
          if (!C.FallsThrough)
            Label.Body = materialize(R.Arms[Arm++]);
        }
        S.DefaultBody = materialize(R.Arms.back());
        break;
      }
      case Region::Loop:
      case Region::DoWhile:
        S.Kind = R.K == Region::Loop ? StmtKind::While : StmtKind::DoWhile;
        if (R.K == Region::DoWhile || R.Condition.K != Test::Constant)
          setCondition(R.Condition, S, S.Cond);
        S.Body = materialize(R.Arms.front());
        break;
      case Region::Break:
        S.Kind = StmtKind::Break;
        break;
      case Region::Continue:
        S.Kind = StmtKind::Continue;
        break;
      case Region::Set:
        S.Kind = StmtKind::Assign;
        S.KeepsName = true;
        S.Dst = Flags[R.Index];
        setCondition(R.Condition, S, S.Val);
        break;
      case Region::Body:
      case Region::Declare:
      case Region::Copies:
        llvm_unreachable("not a HighIR region operation");
      }
    }
    return Out;
  }

public:
  HighRegions(HighSourceFlowGraph &Graph,
              const MovingBranchObserver &BeforeMove)
      : Graph(Graph), BeforeMove(BeforeMove) {}

  bool rewrite(HighFunc &Function, unsigned OriginalDepth = 0,
               OrdinaryPrefix *Prefix = nullptr) {
    auto &Dest = Prefix ? Prefix->Body : Function.Body;
    const size_t End = Prefix ? Prefix->End : Dest.size();
    if (!Graph.Diagnostics.Complete || !Graph.Entry)
      return false;
    // One node in the flow oracle is one statement. The planner needs
    // blocks, not a new control decision for every register assignment.
    // Only join a node to its sole, unconditional predecessor. A test or
    // a second entrance always starts a new run on the incoming edge.
    std::vector<unsigned> Incoming(Graph.Nodes.size());
    Incoming[Graph.Entry] = 2;
    for (const auto &Node : Graph.Nodes) {
      const bool Branch =
          Node.Successors.size() != 1 ||
          (Node.Statement && Node.Statement->Kind == StmtKind::Switch);
      for (size_t To : Node.Successors)
        Incoming[To] += Branch ? 2 : 1;
    }
    // A final return can survive even after every arm has grown its
    // own exit. Keep that detached suffix after the complete plan, with
    // no invented edge into it. This is never valid for a fallthrough.
    llvm::SmallVector<const HighStmt *, 3> TrailingReturn;
    size_t Covered = 0;
    std::vector<unsigned> Start(Graph.Nodes.size());
    for (size_t I = 1; I < Graph.Nodes.size(); ++I) {
      if (Incoming[I] == 1)
        continue;
      if (!Incoming[I]) {
        // A switch whose cases all leave can strand a copy of the
        // returned value inside a loop. The exact graph accounts for
        // every case, default and jump. Do not drop an entry anchor,
        // another statement, or the final return of the function.
        const auto &N = Graph.Nodes[I];
        // A jump into a post-tested body can leave the empty entry
        // unreachable. The body has another incoming edge. Preserve
        // the separate latch, which still evaluates the real test.
        if (N.Statement && N.Statement->Kind == StmtKind::DoWhile &&
            !N.Statement->sourceAddress() && !N.Test &&
            Incoming[N.Successors.front()] > 1) {
          ++Covered;
          continue;
        }
        if (N.Statement && N.Statement != &Dest[End - 1] &&
            isUnanchoredValueReturn(*N.Statement)) {
          ++Covered;
          continue;
        }
        if (Incoming[0])
          return false;
        // Keep the whole detached suffix, including its source anchors.
        // No path may enter halfway through it or miss a real operation.
        size_t At = I;
        for (;;) {
          const auto &Tail = Graph.Nodes[At];
          const auto *S = Tail.Statement;
          if (!S)
            return false;
          TrailingReturn.push_back(S);
          ++Covered;
          if (S == &Dest[End - 1] && S->Kind == StmtKind::Return)
            break;
          if ((S->Kind != StmtKind::Nop && S->Kind != StmtKind::Block) ||
              !S->Body.empty() || Tail.Successors.size() != 1 ||
              Incoming[Tail.Successors.front()] != 1)
            return false;
          At = Tail.Successors.front();
        }
        continue;
      }
      if (Runs.size() == limits::ir::kSourceRegionBlocks)
        return false;
      Start[I] = Runs.size();
      Runs.push_back({I, I});
    }

    // Node zero means falling off the end of the function. Retain a
    // distinct terminal marker and remove it only at the very end of
    // the outer sequence, never inside an earlier arm.
    const bool Fallthrough = Incoming[0] != 0;
    Start[0] = Runs.size();
    std::vector<Block> Blocks(Runs.size() + Fallthrough);
    if (Fallthrough)
      Blocks.back().MustBeLast = true;
    llvm::SmallVector<unsigned, 8> Stops;
    for (auto &Run : Runs) {
      auto &B = Blocks[Start[Run.First]];
      unsigned Statements = 0;
      const HighStmt *LastEffect = nullptr;
      while (true) {
        const auto &Node = Graph.Nodes[Run.Last];
        ++Covered;
        if (!controlOnly(Node)) {
          ++Statements;
          LastEffect = Node.Statement;
        }
        if (Node.Successors.size() != 1 || !Node.Successors.front() ||
            Incoming[Node.Successors.front()] != 1)
          break;
        Run.Last = Node.Successors.front();
      }
      const auto &Node = Graph.Nodes[Run.Last];
      B.Empty = Statements == 0;
      B.Switch = Node.Statement && Node.Statement->Kind == StmtKind::Switch;
      if (!B.Switch && Node.Successors.size() == 1 && Node.Successors.front() &&
          LastEffect &&
          (LastEffect->Kind == StmtKind::Call ||
           LastEffect->Kind == StmtKind::Assign ||
           LastEffect->Kind == StmtKind::ExprStmt)) {
        const auto &Call = LastEffect->Kind == StmtKind::Call
                               ? LastEffect->CallExpr
                               : LastEffect->Val;
        if (Call && Call->Kind == ExprKind::Call && !Call->IsIndirectCall &&
            !Call->SourceCallHint && Call->IntrinsicId == Intrinsic::None &&
            highStmtEndsItsBlock(*LastEffect))
          Stops.push_back(Start[Run.First]);
      }
      for (size_t To : Node.Successors)
        B.Edges.push_back({Start[To]});
      if (const auto *S = Node.Statement;
          Statements == 1 && S && S->Kind == StmtKind::Return)
        B.ReturnOnly = !S->RetVal || S->RetVal->Kind == ExprKind::Const ||
                       S->RetVal->Kind == ExprKind::Var;
    }
    // A disconnected cycle of single-successor statements has no start.
    if (Covered != Graph.Nodes.size() - 1)
      return false;
    // A non-returning call at the end of a run cannot select the next
    // normal exit. Keep the call itself, and the original join and all of
    // its live entries. Do not cut the sole entrance to a suffix.
    for (unsigned Id : Stops) {
      const size_t To = Graph.Nodes[Runs[Id].Last].Successors.front();
      if (Incoming[To] > 1) {
        --Incoming[To];
        Blocks[Id].Edges.clear();
      }
    }
    // Keep the join of "if (test) action; return literal;". Copying
    // the return onto both edges would split this small diamond into
    // two exits even when it was already structured. The branch adds
    // two to Incoming and the single action adds one.
    for (const auto &Guard : Blocks) {
      if (Guard.Switch || Guard.Edges.size() != 2)
        continue;
      for (unsigned I : {0u, 1u}) {
        unsigned Exit = Guard.Edges[I].Target;
        unsigned Work = Guard.Edges[1 - I].Target;
        if (!Blocks[Exit].ReturnOnly || Blocks[Work].Empty ||
            Blocks[Work].Switch || Blocks[Work].Edges.size() != 1 ||
            Blocks[Work].Edges.front().Target != Exit ||
            Runs[Work].First != Runs[Work].Last ||
            Incoming[Runs[Work].First] != 2 || Incoming[Runs[Exit].First] != 3)
          continue;
        const auto &Value = Graph.Nodes[Runs[Exit].Last].Statement->RetVal;
        if (Value && Value->Kind == ExprKind::Const)
          Blocks[Exit].ReturnOnly = false;
      }
    }
    auto Plan = build(Blocks, Start[Graph.Entry]);
    if (!Plan)
      return false;
    if (Fallthrough) {
      if (Plan->Code.empty() || Plan->Code.back().K != Region::Body ||
          Plan->Code.back().Index != Start[0])
        return false;
      Plan->Code.pop_back();
    }
    // Keep a jump-free body unless the new layout gets shallower,
    // at a cost of at most one saved decision per level removed.
    if (OriginalDepth) {
      const unsigned Planned = nesting(Plan->Code);
      if (Planned >= OriginalDepth || Planned + Plan->Flags > OriginalDepth)
        return false;
    }
    const bool FirstTrip = Prefix && Prefix->includesPrologue();
    if (!allocateFlags(Function, Plan->Flags + FirstTrip))
      return false;
    if (FirstTrip) {
      // The extra test belongs to the new entry, not a source branch.
      // Choose its name with all the other temporaries, only on success.
      Prefix->Reset.Dst = Graph.Nodes[Graph.Entry].Test = Flags.back();
    }
    auto Body = materialize(Plan->Code);
    for (const auto *S : TrailingReturn)
      Body.push_back(*S);
    if (Prefix && Prefix->Header && Fallthrough)
      Body.emplace_back().Kind = StmtKind::Continue;
    for (size_t I = End; I < Dest.size(); ++I)
      Body.push_back(std::move(Dest[I]));
    Dest = std::move(Body);
    if (Prefix && Prefix->Rotated)
      Function.Body.erase(Function.Body.end() - 2);
    if (FirstTrip) {
      // Reset has already been copied into the loop. Initialize it once
      // outside, without moving the original header across a landing pad.
      auto Outer = std::move(Function.Body.back());
      Prefix->Reset.Val = HighExpr::makeConst(1, 1);
      Function.Body.clear();
      Function.Body.push_back(std::move(Prefix->Reset));
      Function.Body.push_back(std::move(Outer));
    }
    return true;
  }
};

// A record of calls to the panic runtime need not describe a handler
// in this frame. Keep all calls and metadata; only the ordinary graph
// can change, and only if the frame itself has no language dispatch.
bool panicCallsOnly(const ExceptionFunction &EH) {
  if (!EH.Rust || EH.Rust->UsesMSVCTables || EH.Rust->Panics.empty() ||
      !EH.Rust->LandingPads.empty() || EH.hasLanguageTable())
    return false;
  ExceptionFunction Frame = EH;
  Frame.Rust.reset();
  return isPlainSourceUnwind(Frame);
}

// Check every edge before narrowing the graph. A prefix at function
// scope must be closed, except for its ordinary continuation. Inside
// an endless loop the only allowed crossing is through its header.
bool OrdinaryPrefix::isolate(HighSourceFlowGraph &G, HighFunc &Function) {
  if (!G.Diagnostics.Complete || !G.Entry)
    return false;
  llvm::SmallPtrSet<const HighStmt *, 32> Inside;
  bool HasJump = false;
  for (size_t I = 0; I < End; ++I)
    walkStmt(Body[I], [&](const HighStmt &S) {
      Inside.insert(&S);
      HasJump |= S.Kind == StmtKind::Goto && S.GotoTarget != InvalidVA;
    });
  if (!HasJump)
    return false;

  // A jump from the prologue can skip the start of the loop on the
  // first trip. If the prologue ends with that jump, rotate a loop
  // with an unlabelled header instead of moving initialization under
  // a flag. Otherwise the retry work can look reachable before its
  // inputs have been set.
  size_t Bypass = 0;
  bool Entered = false;
  if (Header) {
    for (size_t I = 1; I < G.Nodes.size(); ++I) {
      const auto &N = G.Nodes[I];
      if (!N.Statement || N.Statement->Kind != StmtKind::Goto ||
          Inside.contains(N.Statement) || N.Successors.size() != 1 ||
          !Inside.contains(G.Nodes[N.Successors.front()].Statement))
        continue;
      Entered = true;
      if (!Header->sourceAddress() && !Header->LoopHeaderAddr &&
          Function.Body.size() > 1 &&
          N.Statement == &Function.Body[Function.Body.size() - 2]) {
        Bypass = I;
        break;
      }
    }
  }
  llvm::SmallPtrSet<const HighStmt *, 32> Prologue;
  if (Entered && !Bypass) {
    for (size_t I = 0; I + 1 < Function.Body.size(); ++I)
      walkStmt(Function.Body[I],
               [&](const HighStmt &S) { Prologue.insert(&S); });
    if (!Prologue.contains(G.Nodes[G.Entry].Statement))
      return false;
    Reset.Kind = StmtKind::Assign;
    Reset.KeepsName = true;
    Reset.Val = HighExpr::makeConst(0, 1);
  }

  std::vector<size_t> Map(G.Nodes.size());
  size_t Size = 1, Loop = 0, Next = G.Nodes.size();
  for (size_t I = 1; I < G.Nodes.size(); ++I) {
    const auto *S = G.Nodes[I].Statement;
    if (!S)
      return false;
    if (S == Header)
      Loop = I;
    if (S == Continuation)
      Next = I;
    if (Inside.contains(S) || Prologue.contains(S)) {
      if (S->Kind == StmtKind::ItaniumTry)
        return false;
      Map[I] = Size++;
    }
  }
  size_t Start = 0;
  const size_t Pivot = Bypass ? G.Nodes[Bypass].Successors.front() : 0;
  if (Header) {
    if (!Loop || G.Nodes[Loop].Successors.size() != 1)
      return false;
    Start = G.Nodes[Loop].Successors.front();
    if (!Map[Start] || !Inside.contains(G.Nodes[Start].Statement))
      return false;
    if (!includesPrologue()) {
      if (Map[G.Entry])
        return false;
      G.Entry = Bypass ? Pivot : Start;
    }
  }
  G.Entry = Map[G.Entry];
  if (!G.Entry)
    return false;
  for (size_t I = 1; I < G.Nodes.size(); ++I) {
    auto &N = G.Nodes[I];
    for (auto &To : N.Successors) {
      if (!Map[I]) {
        // Apart from the old header and its initial bypass there is
        // no way in. In particular, a handler cannot enter a rotated
        // loop at the old header or need the removed jump as a label.
        if (Map[To] && I != Loop && I != Bypass)
          return false;
        if (Bypass && (To == Loop ||
                       (To == Bypass && N.Statement->Kind == StmtKind::Goto)))
          return false;
        continue;
      }
      // The continuation stays in place. Its unmapped edge becomes
      // the planner's single fallthrough, never a loop retry.
      if (!Map[To] && To != Next) {
        // A break or a fallthrough to a landing pad is not a retry.
        if (!Loop || To != Loop)
          return false;
        if (Bypass || Prologue.contains(N.Statement))
          To = Start;
      }
      // After rotation a retry does its original work before reaching
      // the new head. Only that last edge ends the current iteration.
      if (Bypass && To == Pivot)
        To = Loop;
      To = Map[To];
    }
    if (Map[I] && Map[I] != I)
      G.Nodes[Map[I]] = std::move(N);
  }
  Rotated = Bypass != 0;
  G.Nodes.resize(Size);
  if (includesPrologue()) {
    // First time: clear the fresh decision before taking any original
    // branch. On every retry go directly to the original loop body.
    const size_t Initial = G.Nodes.size();
    G.Nodes.push_back({&Reset, {}, {G.Entry}, {std::nullopt}});
    G.Entry = G.Nodes.size();
    G.Nodes.push_back({nullptr, {}, {Initial, Map[Start]}, {true, false}});
  }
  return true;
}

// A checked failure sentinel can initialize the result before guarded work:
//   if (ok) { ...; r = value; } else { r = failure; }
//   [publish r;] if (r == failure) ...
// The earlier write is to an unaliased merge name, not its eventual home.
// Neither the guard nor the computation may read the previous value.
std::optional<HighStmt> initializeCheckedResult(HighStmt *Previous,
                                                HighStmt &Choice,
                                                llvm::ArrayRef<HighStmt> Rest) {
  if (Choice.Kind != StmtKind::IfElse || Choice.Body.size() < 2 ||
      Choice.ElseBody.size() != 1 || Rest.empty())
    return {};
  auto &Init = Choice.ElseBody.front();
  const auto &Set = Choice.Body.back();
  if (!Init.IsPhiCopy || !Set.IsPhiCopy || Init.Kind != StmtKind::Assign ||
      Set.Kind != StmtKind::Assign || Init.KeepsName || Set.KeepsName ||
      !Init.Val || Init.Val->Kind != ExprKind::Const || !Init.Dst ||
      Init.Dst->Kind != ExprKind::Var ||
      (Init.Dst->Var.Kind != MedVar::Temp && Init.Dst->Var.Kind != MedVar::Reg))
    return {};
  const auto Key = highSourceLocalIdentity(Init.Dst->Var);
  const auto Word = [&](const ExprPtr &E) {
    return E && E->Type && E->Type->Kind == NdTypeKind::Int &&
           E->Type->Size == Init.Dst->Var.Size;
  };
  const auto Result = [&](const ExprPtr &E) {
    return Word(E) && E->Kind == ExprKind::Var &&
           highSourceLocalIdentity(E->Var) == Key;
  };
  if (!Word(Init.Dst) || !Word(Init.Val) || !Result(Set.Dst) || !Word(Set.Val))
    return {};
  if (Rest.front().Kind == StmtKind::Store && Result(Rest.front().StoreVal))
    Rest = Rest.drop_front();
  if (Rest.empty() || Rest.front().Kind != StmtKind::If)
    return {};
  const auto &Test = Rest.front().Cond;
  if (!Test || Test->Kind != ExprKind::BinOp || Test->Op != NdOp::INT_EQUAL)
    return {};
  auto Left = Test->Operands[0], Right = Test->Operands[1];
  if (Left->Kind == ExprKind::Const)
    std::swap(Left, Right);
  if (Left->Kind == ExprKind::Cast && Word(Left))
    Left = Left->Operands.front();
  if (!Result(Left) || !Word(Right) || Right->Kind != ExprKind::Const ||
      Right->ConstVal != Init.Val->ConstVal)
    return {};

  // Coalesced SSA versions can have different ids but one source name.
  HighExprSet Seen;
  llvm::SmallVector<const HighExpr *, 8> Work;
  auto Enqueue = [&](const ExprPtr &E) {
    if (firstVisitThroughOwner(E, Seen))
      Work.push_back(E.get());
  };
  // Keep a captured predicate call next to the branch that tests it.
  // Only the private constant crosses the capture, never the call.
  const bool Captured =
      Previous && Previous->Kind == StmtKind::Assign && !Previous->IsPhiCopy &&
      Previous->Dst && Previous->Dst->Kind == ExprKind::Var &&
      highSourceLocalIdentity(Previous->Dst->Var) != Key && Previous->Val &&
      Previous->Val->Kind == ExprKind::Call &&
      Choice.Cond->Kind == ExprKind::BinOp &&
      llvm::any_of(Choice.Cond->Operands, [&](const ExprPtr &Operand) {
        return Operand->Kind == ExprKind::Var &&
               Operand->Var == Previous->Dst->Var;
      });
  if (Captured)
    Enqueue(Previous->Val);
  Enqueue(Choice.Cond);
  for (const auto &S : Choice.Body) {
    if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var ||
        (&S != &Set && highSourceLocalIdentity(S.Dst->Var) == Key))
      return {};
    Enqueue(S.Val);
  }
  while (!Work.empty()) {
    const auto *E = Work.pop_back_val();
    if ((E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) &&
        highSourceLocalIdentity(E->Var) == Key)
      return {};
    E->forEachChildExpr(Enqueue);
  }
  Init.IsPhiCopy = false;
  if (Captured)
    std::swap(*Previous, Init);
  auto Prefix = std::move(Init);
  Choice.ElseBody.clear();
  Choice.Kind = StmtKind::If;
  return Prefix;
}

// Split out each initializer once. A label-free sequence needs neither
// extra blocks nor a shift of the whole suffix at every matched choice.
bool initializeCheckedResults(std::vector<HighStmt> &Body) {
  std::vector<HighStmt> Flat;
  size_t From = 0;
  for (size_t I = 0; I + 1 < Body.size(); ++I) {
    if (Body[I].Kind != StmtKind::IfElse)
      continue;
    auto Prefix =
        initializeCheckedResult(I ? &Body[I - 1] : nullptr, Body[I],
                                llvm::ArrayRef(Body).drop_front(I + 1));
    if (!Prefix)
      continue;
    if (Flat.empty())
      Flat.reserve(Body.size() + 1);
    while (From < I)
      Flat.push_back(std::move(Body[From++]));
    Flat.push_back(std::move(*Prefix));
  }
  if (Flat.empty())
    return false;
  while (From < Body.size())
    Flat.push_back(std::move(Body[From++]));
  Body = std::move(Flat);
  return true;
}

// if (n > 0) { i = 0; do { ...; i = next; } while (next != n); }
// A unit increment reaches a positive signed bound before wrapping.
// Keep all body operations in place, including the update on the last trip.
bool guardedCount(const HighStmt &S) {
  return S.Kind == StmtKind::If && S.ElseBody.empty() && S.Body.size() == 2 &&
         S.Body.front().Kind == StmtKind::Assign &&
         S.Body.back().Kind == StmtKind::DoWhile;
}

ExprPtr countedLimit(const HighStmt &Guard) {
  const auto &Init = Guard.Body.front();
  const auto &Loop = Guard.Body.back();
  auto Scalar = [](const ExprPtr &E) {
    return E && E->Kind == ExprKind::Var &&
           (E->Var.Kind == MedVar::Temp || E->Var.Kind == MedVar::Reg ||
            E->Var.Kind == MedVar::Param) &&
           E->Type && E->Type->Kind == NdTypeKind::Int && E->Var.Size &&
           E->Type->Size == E->Var.Size;
  };
  if (!Init.IsPhiCopy || !Scalar(Init.Dst) ||
      Init.Dst->Var.Kind == MedVar::Param || !Init.Val ||
      Init.Val->Kind != ExprKind::Const || Init.Val->ConstVal ||
      Loop.Body.size() < 2 || Loop.Addr)
    return {};
  const auto Index = varKey(Init.Dst->Var);
  const auto Width = Init.Dst->Var.Size;
  auto Word = [=](const ExprPtr &E) {
    return E && E->Type && E->Type->Kind == NdTypeKind::Int &&
           E->Type->Size == Width;
  };
  auto Test = [](ExprPtr E, NdOp Op, NdOp Inverse) -> ExprPtr {
    if (E && E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
        E->Operands.size() == 1) {
      E = E->Operands[0];
      Op = Inverse;
    }
    return E && E->Kind == ExprKind::BinOp && E->Op == Op &&
                   E->Operands.size() == 2
               ? E
               : nullptr;
  };
  auto Start = Test(Guard.Cond, NdOp::INT_SLESS, NdOp::INT_SLESSEQUAL);
  auto End = Test(Loop.Cond, NdOp::INT_NOTEQUAL, NdOp::INT_EQUAL);
  if (!Start || !End)
    return {};
  const bool Reversed = Start->Op == NdOp::INT_SLESSEQUAL;
  const auto &Bound = Start->Operands[!Reversed];
  const auto &Zero = Start->Operands[Reversed];
  if (!Scalar(Bound) || !Word(Bound) || varKey(Bound->Var) == Index ||
      !Word(Zero) || Zero->Kind != ExprKind::Const || Zero->ConstVal)
    return {};
  // A low view can carry the same word, but a truncation changes how
  // many trips it takes to meet the limit.
  auto Name = [&](ExprPtr E) -> ExprPtr {
    if (Word(E) && E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
        E->Operands.size() == 2 && E->Operands[1]->Kind == ExprKind::Const &&
        !E->Operands[1]->ConstVal)
      E = E->Operands[0];
    return Scalar(E) && Word(E) ? E : nullptr;
  };
  const auto &Latch = Loop.Body.back();
  if (Latch.Kind != StmtKind::Assign || !Scalar(Latch.Dst) ||
      !Word(Latch.Dst) || varKey(Latch.Dst->Var) != Index)
    return {};
  auto Next = Name(Latch.Val);
  auto L = Name(End->Operands[0]), R = Name(End->Operands[1]);
  if (!Next || !L || !R)
    return {};
  if (varKey(R->Var) == varKey(Bound->Var))
    std::swap(L, R);
  if (varKey(L->Var) != varKey(Bound->Var) ||
      varKey(R->Var) != varKey(Next->Var))
    return {};

  // Follow reaching definitions backward through a straight-line body.
  // Neither the incoming index nor the limit may be assigned in it.
  for (const auto &S : llvm::reverse(llvm::ArrayRef(Loop.Body).drop_back())) {
    if ((S.Val && !S.Val->IntrinsicOutputs.empty()) ||
        (S.CallExpr && !S.CallExpr->IntrinsicOutputs.empty()))
      return {};
    if (S.Kind == StmtKind::Nop || S.Kind == StmtKind::Call ||
        S.Kind == StmtKind::Store ||
        (S.Kind == StmtKind::Block && S.Body.empty()))
      continue;
    if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var ||
        varKey(S.Dst->Var) == Index || varKey(S.Dst->Var) == varKey(Bound->Var))
      return {};
    if (!Next || varKey(S.Dst->Var) != varKey(Next->Var))
      continue;
    if (!Word(S.Dst) || !Word(S.Val))
      return {};
    if (S.Val->Kind == ExprKind::BinOp && S.Val->Op == NdOp::INT_ADD &&
        S.Val->Operands.size() == 2) {
      auto Current = Name(S.Val->Operands[0]);
      const auto &Step = S.Val->Operands[1];
      if (!Current || varKey(Current->Var) != Index || !Word(Step) ||
          Step->Kind != ExprKind::Const || Step->ConstVal != 1)
        return {};
      Next.reset();
    } else if (!(Next = Name(S.Val)))
      return {};
  }
  return Next ? nullptr : Bound;
}

bool recoverGuardedCounts(HighFunc &Function,
                          const MovingBranchObserver &BeforeMove) {
  llvm::SmallVector<std::pair<HighStmt *, ExprPtr>, 4> Matches;
  walkStmts(Function.Body, [&](HighStmt &S) {
    if (guardedCount(S))
      if (auto Bound = countedLimit(S))
        Matches.emplace_back(&S, Bound);
  });
  if (Matches.empty())
    return false;
  // Initializing the private induction copy on the zero-trip path is
  // harmless only if its sole read is the unit step just proved.
  HighVarCounts Reads;
  HighExprUseVisits Visits;
  walkStmts(Function.Body, [&](const HighStmt &S) {
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      countExprVarUsesUpToTwo(E, Reads, Visits);
    });
  });
  bool Changed = false;
  for (auto &[Guard, Bound] : Matches) {
    auto &Index = Guard->Body.front().Dst;
    if (Reads.lookup(varKey(Index->Var)) != 1)
      continue;
    auto &Loop = Guard->Body.back();
    Loop.Kind = StmtKind::While;
    Loop.Cond = HighExpr::makeBinop(NdOp::INT_SLESS, Index, Bound);
    Loop.NonEntryInstruction = Guard->sourceAddress();
    if (BeforeMove)
      BeforeMove(*Guard, Loop);
    Guard->Kind = StmtKind::Block;
    Guard->Cond.reset();
    Changed = true;
  }
  return Changed;
}

// A loop tests the first item before entering and the next one at its
// latch. Keep both reads, including the final read of the sentinel. Only
// a private counter initialization may also run on the zero-trip path.
bool recoverSentinelWalk(HighFunc &Function,
                         const MovingBranchObserver &BeforeMove) {
  auto Exit = [](const HighStmt &S) {
    return S.Kind == StmtKind::Return && !S.RetVal;
  };
  auto Anchor = [](const HighStmt &S) {
    return S.Kind == StmtKind::Nop ||
           (S.Kind == StmtKind::Block && S.Body.empty());
  };
  auto Test = [](const HighStmt &S) {
    return S.Kind == StmtKind::If && S.Cond && S.ElseBody.empty();
  };
  // Follow the success arms down to the last test. Every alternative
  // must return. Falling through the last test must do nothing but return
  // too; otherwise the initial zero and the final zero differ.
  auto Part = llvm::ArrayRef(Function.Body);
  llvm::SmallVector<size_t, 4> Guards;
  while (!Part.empty() && Exit(Part.back())) {
    size_t I = Part.size() - 1;
    bool HasWork = false;
    while (I && !Test(Part[I - 1])) {
      const auto &S = Part[--I];
      if (Anchor(S))
        continue;
      if (S.Kind != StmtKind::Assign && S.Kind != StmtKind::Store &&
          S.Kind != StmtKind::ExprStmt && S.Kind != StmtKind::Call)
        return false;
      HasWork = true;
    }
    if (!I || Part[I - 1].Body.empty())
      return false;
    Guards.push_back(--I);
    Part = Part[I].Body;
    if (HasWork && !Exit(Part.back()))
      return false;
  }
  if (Guards.empty() || Part.empty() || !Test(Part.back()))
    return false;
  const auto &Guard = Part.back();
  const auto &Arm = Guard.Body;
  if (Arm.size() < 3 || !Exit(Arm.back()) || Arm.back().Addr ||
      !llvm::all_of(llvm::ArrayRef(Arm).drop_front().drop_back(2), Anchor))
    return false;
  const auto &Init = Arm.front();
  const auto &Loop = Arm[Arm.size() - 2];
  auto Local = [](const ExprPtr &E) {
    return E && E->Kind == ExprKind::Var &&
           (E->Var.Kind == MedVar::Temp || E->Var.Kind == MedVar::Reg) &&
           E->Type && E->Type->Kind == NdTypeKind::Int &&
           E->Type->Size == E->Var.Size;
  };
  auto Nonzero = [&](ExprPtr E) -> ExprPtr {
    auto Op = NdOp::INT_NOTEQUAL;
    if (E && E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT) {
      E = E->Operands[0];
      Op = NdOp::INT_EQUAL;
    }
    if (!E || E->Kind != ExprKind::BinOp || E->Op != Op ||
        !Local(E->Operands[0]) || E->Operands[1]->Kind != ExprKind::Const ||
        E->Operands[1]->ConstVal)
      return {};
    return E->Operands[0];
  };
  if (Init.Kind != StmtKind::Assign || !Init.IsPhiCopy || Init.KeepsName ||
      !Local(Init.Dst) || !Init.Val || Init.Val->Kind != ExprKind::Const ||
      Init.Val->ConstVal || Loop.Kind != StmtKind::DoWhile || Loop.Addr ||
      Loop.Body.empty())
    return false;
  const auto First = Nonzero(Guard.Cond);
  const auto Next = Nonzero(Loop.Cond);
  const auto &Copy = Loop.Body.back();
  if (!First || !Next || First->Var.Size != Next->Var.Size ||
      highSourceLocalIdentity(First->Var) ==
          highSourceLocalIdentity(Init.Dst->Var) ||
      Copy.Kind != StmtKind::Assign || !Local(Copy.Dst) || !Local(Copy.Val) ||
      Copy.Dst->Var.Size != First->Var.Size ||
      highSourceLocalIdentity(Copy.Dst->Var) !=
          highSourceLocalIdentity(First->Var) ||
      !Copy.Val->structuralEq(*Next))
    return false;
  // A continue could reach the old test without making the copy.
  bool Bypasses = false;
  walkStmts(Loop.Body, [&](const HighStmt &S) {
    Bypasses |= S.Kind == StmtKind::Continue;
  });
  if (Bypasses)
    return false;

  auto &Body = Function.Body;
  std::vector<HighStmt> Flat;
  for (size_t At : Guards) {
    for (size_t I = 0; I < At; ++I)
      Flat.push_back(std::move(Body[I]));
    auto &Early = Flat.emplace_back(std::move(Body[At]));
    Early.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Early.Cond);
    auto Success = std::exchange(Early.Body, {});
    for (size_t I = At + 1; I < Body.size(); ++I)
      Early.Body.push_back(std::move(Body[I]));
    Body = std::move(Success);
  }
  auto &Head = Body.back();
  auto &While = Head.Body[Head.Body.size() - 2];
  While.Kind = StmtKind::While;
  While.Cond = Head.Cond;
  While.NonEntryInstruction = Head.sourceAddress();
  if (BeforeMove)
    BeforeMove(Head, While);
  for (auto &S : llvm::MutableArrayRef(Body).drop_back())
    Flat.push_back(std::move(S));
  for (auto &S : Head.Body)
    Flat.push_back(std::move(S));
  Body = std::move(Flat);
  return true;
}

// if (n <= 0) { *base = 0; return k; }
// end = base + n * size; p = base;
// do { ...; p += size; ...; } while (p != end); *end = 0; return k;
// For a signed positive word n and a one- or two-byte element, n*size
// is strictly smaller than the modulus of a word. The cursor therefore
// reaches end for the first time after n steps, even across address zero.
bool recoverTerminatedSpan(HighFunc &Function,
                           const MovingBranchObserver &BeforeMove) {
  auto &Body = Function.Body;
  if (Body.size() < 6)
    return false;
  const size_t I = Body.size() - 6;
  auto &Guard = Body[I];
  auto &End = Body[I + 1];
  auto &Init = Body[I + 2];
  auto &Loop = Body[I + 3];
  auto &Stop = Body[I + 4];
  auto &Exit = Body.back();
  auto Binary = [](const ExprPtr &E, NdOp Op) {
    return E && E->Kind == ExprKind::BinOp && E->Op == Op &&
           E->Operands.size() == 2;
  };
  if (Guard.Kind != StmtKind::If || !Guard.ElseBody.empty() ||
      !Binary(Guard.Cond, NdOp::INT_SLESSEQUAL) ||
      End.Kind != StmtKind::Assign || !Binary(End.Val, NdOp::INT_ADD) ||
      Init.Kind != StmtKind::Assign || !Init.IsPhiCopy ||
      Loop.Kind != StmtKind::DoWhile || Loop.Addr ||
      Exit.Kind != StmtKind::Return || !Exit.RetVal ||
      Exit.RetVal->Kind != ExprKind::Const)
    return false;
  auto Early = llvm::ArrayRef(Guard.Body);
  while (!Early.empty() && Early.front().Kind == StmtKind::Block &&
         Early.front().Body.empty())
    Early = Early.drop_front();
  if (Early.size() != 2 || Early.back().Kind != StmtKind::Return ||
      !Early.back().RetVal || !Early.back().RetVal->structuralEq(*Exit.RetVal))
    return false;
  const auto &Count = Guard.Cond->Operands[0];
  const auto &Zero = Guard.Cond->Operands[1];
  const auto &Base = Init.Val;
  const auto &Cursor = Init.Dst;
  const auto &Limit = End.Dst;
  if (!Count || Count->Kind != ExprKind::Var ||
      Count->Var.Kind != MedVar::Param)
    return false;
  const auto Width = Count->Var.Size;
  auto Word = [=](const ExprPtr &E) {
    return E && E->Type && E->Type->Size == Width;
  };
  auto Number = [&](const ExprPtr &E, uint64_t N) {
    return Word(E) && E->Kind == ExprKind::Const && E->ConstVal == N;
  };
  auto Variable = [&](const ExprPtr &E) {
    return Word(E) && E->Kind == ExprKind::Var && E->Var.Size == Width;
  };
  auto Name = [&](const ExprPtr &E, const ExprPtr &V) {
    return Variable(E) && E->Var == V->Var;
  };
  if ((Width != 4 && Width != 8) || !Word(Count) ||
      Count->Type->Kind != NdTypeKind::Int || !Number(Zero, 0) ||
      !Variable(Base) || Base->Var.Kind != MedVar::Param || !Word(End.Val) ||
      !Name(End.Val->Operands[0], Base) || !Variable(Cursor) ||
      (Cursor->Var.Kind != MedVar::Reg && Cursor->Var.Kind != MedVar::Temp) ||
      Cursor->Type->Kind != NdTypeKind::Int || !Variable(Limit) ||
      Limit->Var.Kind != MedVar::Temp || Limit->Type->Kind != NdTypeKind::Int ||
      varKey(Cursor->Var) == varKey(Limit->Var))
    return false;
  const auto &Size = End.Val->Operands[1];
  unsigned Step = 1;
  if (Binary(Size, NdOp::INT_MULT) && Word(Size) &&
      Name(Size->Operands[0], Count) && Number(Size->Operands[1], 2))
    Step = 2;
  else if (!Name(Size, Count))
    return false;
  const auto Terminates = [&](const HighStmt &S, const ExprPtr &At) {
    if (S.Kind != StmtKind::Store || S.ObservedStore ||
        S.MemoryOrdering != NdMemoryOrdering::None ||
        S.MemoryAddressSpace != NdMemoryAddressSpace::Default || !S.StoreVal ||
        S.StoreVal->Kind != ExprKind::Const || S.StoreVal->ConstVal ||
        !S.StoreVal->Type || S.StoreVal->Type->Size != Step ||
        !Word(S.StoreAddr))
      return false;
    const auto &Address = S.StoreAddr;
    return Name(Address, At) ||
           (Address->Kind == ExprKind::BitCast &&
            Address->Operands.size() == 1 && Name(Address->Operands[0], At));
  };
  if (!Terminates(Early.front(), Base) || !Terminates(Stop, Limit))
    return false;
  auto Test = Loop.Cond;
  if (Test && Test->Kind == ExprKind::UnaryOp && Test->Op == NdOp::BOOL_NOT &&
      Test->Operands.size() == 1 &&
      Binary(Test->Operands.front(), NdOp::INT_EQUAL))
    Test = Test->Operands.front();
  else if (!Binary(Test, NdOp::INT_NOTEQUAL))
    return false;
  if (!Name(Test->Operands[0], Cursor) || !Name(Test->Operands[1], Limit))
    return false;
  // The cursor becomes an element index. The last two operations must
  // advance it and write the element at its *old* address. No other
  // operation can observe either private name.
  if (Loop.Body.size() < 2)
    return false;
  auto &Advance = Loop.Body[Loop.Body.size() - 2];
  auto &Write = Loop.Body.back();
  if (Advance.Kind != StmtKind::Assign || !Name(Advance.Dst, Cursor) ||
      !Binary(Advance.Val, NdOp::INT_ADD) || !Word(Advance.Val) ||
      !Name(Advance.Val->Operands[0], Cursor) ||
      !Number(Advance.Val->Operands[1], Step) ||
      Write.Kind != StmtKind::Store || Write.ObservedStore ||
      Write.MemoryOrdering != NdMemoryOrdering::None ||
      Write.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Write.StoreVal || !Write.StoreVal->Type ||
      Write.StoreVal->Type->Size != Step || !Word(Write.StoreAddr))
    return false;
  auto Address = Write.StoreAddr;
  if (Address->Kind == ExprKind::BitCast && Address->Operands.size() == 1)
    Address = Address->Operands[0];
  if (!Binary(Address, NdOp::INT_SUB) || !Word(Address) ||
      !Name(Address->Operands[0], Cursor) ||
      !Number(Address->Operands[1], Step))
    return false;
  HighVarCounts Uses;
  HighExprUseVisits Visits;
  countExprVarUsesUpToTwo(Write.StoreVal, Uses, Visits);
  for (const auto &S : llvm::ArrayRef(Loop.Body).drop_back(2)) {
    if ((S.Val && !S.Val->IntrinsicOutputs.empty()) ||
        (S.CallExpr && !S.CallExpr->IntrinsicOutputs.empty()))
      return false;
    forEachExpr(
        S, [&](const ExprPtr &E) { countExprVarUsesUpToTwo(E, Uses, Visits); });
    if (S.Kind == StmtKind::Call || S.Kind == StmtKind::Store ||
        S.Kind == StmtKind::Nop ||
        (S.Kind == StmtKind::Block && S.Body.empty()))
      continue;
    if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var ||
        S.Dst->Var.Kind == MedVar::Param)
      return false;
  }
  if (Uses.count(varKey(Cursor->Var)) || Uses.count(varKey(Limit->Var)))
    return false;
  // Address arithmetic is modulo the target word. Keep the signed
  // comparison separate: a negative bound writes just the terminator.
  const auto U = NdType::makeInt(Width, false);
  auto Offset = HighExpr::makeBitCast(Cursor, U);
  if (Step != 1)
    Offset = HighExpr::makeBinop(NdOp::INT_MULT, Offset,
                                 HighExpr::makeConst(Step, Width));
  auto Element = HighExpr::makeBinop(NdOp::INT_ADD,
                                     HighExpr::makeBitCast(Base, U), Offset);
  Init.Val = Zero;
  Loop.Kind = StmtKind::While;
  Loop.Cond = HighExpr::makeBinop(NdOp::INT_SLESS, Cursor, Count);
  Loop.NonEntryInstruction = Guard.sourceAddress();
  Advance.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, Cursor, HighExpr::makeConst(1, Width));
  Write.StoreAddr = Stop.StoreAddr = std::move(Element);
  std::swap(Advance, Write);
  if (BeforeMove)
    BeforeMove(Guard, Loop);
  Body.erase(Body.begin() + I, Body.begin() + I + 2);
  return true;
}
// A leading check may guard the operands of a compound rejection.
// Rejoin the two exits only for a copied literal return. Two different
// native exits still deserve separate locations. Logical OR keeps the
// right-hand tests (including calls or loads) behind the first check.
bool recoverCompoundRejections(std::vector<HighStmt> &Body,
                               const MovingBranchObserver &BeforeMove) {
  auto Rejects = [](const HighStmt &S) {
    return S.Kind == StmtKind::If && S.Cond && S.Body.size() == 1 &&
           S.ElseBody.empty() && S.Body.front().Kind == StmtKind::Return &&
           S.Body.front().RetVal &&
           S.Body.front().RetVal->Kind == ExprKind::Const;
  };
  auto Join = [&](HighStmt &First, const HighStmt &Second) {
    if (!Rejects(Second) || Second.Cond->Kind != ExprKind::BinOp ||
        Second.Cond->Op != NdOp::BOOL_AND ||
        Second.Body.front().sourceAddress() || !Rejects(First) ||
        !First.Body.front().sourceAddress() ||
        (First.Cond->Kind == ExprKind::BinOp &&
         (First.Cond->Op == NdOp::BOOL_OR ||
          First.Cond->Op == NdOp::BOOL_AND)) ||
        !First.Body.front().RetVal->structuralEq(*Second.Body.front().RetVal))
      return false;
    auto Joined = First;
    Joined.Cond = HighExpr::makeBinop(NdOp::BOOL_OR, First.Cond, Second.Cond);
    if (BeforeMove) {
      BeforeMove(First, Joined);
      BeforeMove(Second, Joined);
    }
    First = std::move(Joined);
    return true;
  };
  size_t Kept = 0;
  for (auto &S : Body) {
    if (Kept && Join(Body[Kept - 1], S))
      continue;
    if (&S != &Body[Kept])
      Body[Kept] = std::move(S);
    ++Kept;
  }
  if (Kept == Body.size())
    return false;
  Body.resize(Kept);
  return true;
}

} // namespace

bool recoverHighSourceRegions(HighFunc &Function,
                              const MovingBranchObserver &BeforeMove,
                              const std::set<va_t> &Dispatchers) {
  if (Function.Body.size() >= limits::ir::kHighSourceFlowMaxNodes ||
      Function.HasUnresolvedSEHFrame ||
      !Function.CxxContinuationTargets.empty() ||
      !Function.ConversionFailure.empty())
    return false;

  const auto &EH = Function.ExceptionMetadata;
  // EXIDX_CANTUNWIND is a barrier to unwinding through the frame. It
  // supplies no handler entry *within* the frame. This is a property of
  // the ordinary source graph, not permission to unwind or drop the record.
  const bool Plain =
      !EH || isPlainSourceUnwind(*EH) ||
      (EH->Encoding == ExceptionEncoding::ARMEHABICantUnwind && EH->ARMEHABI &&
       EH->ARMEHABI->Kind == ARMEHABIEntryKind::CantUnwind &&
       EH->describesUnwindOnly());
  std::set<va_t> Entries;
  if (!Dispatchers.empty()) {
    if (!EH || !EH->Itanium || !EH->Itanium->IsCallSiteAddressForm ||
        EH->ParseStatus != ExceptionParseStatus::Complete ||
        EH->Itanium->ParseStatus != ExceptionParseStatus::Complete ||
        (Function.StructuredExceptionRegions &&
         Function.UnstructuredExceptionRegions) ||
        (EH->Personality != ExceptionPersonality::GxxPersonalityV0 &&
         EH->Personality != ExceptionPersonality::GccPersonalityV0 &&
         EH->Personality != ExceptionPersonality::RustEhPersonality))
      return false;
    Entries = Dispatchers;
    // The normalized table can name additional entries even if no
    // remaining call has an explicit exceptional edge to them.
    visitExceptionEntryPoints(
        *EH, [&](va_t Entry, ExceptionEntryKind) { Entries.insert(Entry); });
  } else if (!Plain && !panicCallsOnly(*EH)) {
    return false;
  }

  const HighStmt *First = nullptr;
  size_t Count = 0, End = Function.Body.size();
  bool HasCopies = false, HasTry = false, HasGuardedCount = false;
  size_t FirstJump = Function.Body.size();
  bool HasSwitch = false, HasLoop = false, Supported = true;
  for (size_t I = 0; I < Function.Body.size(); ++I) {
    walkStmt(Function.Body[I], [&](const HighStmt &S) {
      ++Count;
      HasCopies |= S.IsPhiCopy;
      HasGuardedCount |= guardedCount(S);
      HasTry |= S.Kind == StmtKind::ItaniumTry;
      if (S.Kind == StmtKind::Goto && S.GotoTarget != InvalidVA)
        FirstJump = std::min(FirstJump, I);
      HasSwitch |= S.Kind == StmtKind::Switch;
      HasLoop |= S.Kind == StmtKind::While;
      Supported &= S.Kind != StmtKind::SEHTry && S.Kind != StmtKind::CxxTry &&
                   !S.AbnormalExit && !S.LeavesTry &&
                   S.CxxContinuationReturnTargets.empty();
      if (!Entries.empty() &&
          (Entries.erase(S.Addr) || Entries.count(S.LoopHeaderAddr) ||
           Entries.count(S.NonEntryInstruction)) &&
          !First) {
        First = &S;
        End = I;
      }
    });
  }
  if (!Supported || !Entries.empty() || (HasTry && !First) ||
      (Function.StructuredExceptionRegions && !HasTry))
    return false;
  const bool HasJump = FirstJump < Function.Body.size();
  if (!Plain) {
    if (!HasJump || Count >= limits::ir::kHighSourceFlowMaxNodes)
      return false;
    if (!First) {
      auto G = buildHighRegionGraph(Function);
      return HighRegions(G, BeforeMove).rewrite(Function);
    }
    auto Recover = [&](OrdinaryPrefix Prefix) {
      auto G = buildHighRegionGraph(Function);
      return Prefix.isolate(G, Function) &&
             HighRegions(G, BeforeMove).rewrite(Function, 0, &Prefix);
    };
    auto &Outer = Function.Body[End];
    if (End + 1 == Function.Body.size() && Outer.Kind == StmtKind::While &&
        isEndlessLoop(Outer)) {
      for (size_t I = 0; I < Outer.Body.size(); ++I) {
        if (&Outer.Body[I] != First)
          continue;
        bool Changed = Recover({Outer.Body, I, &Outer});
        // The loop still owns the handlers. Plan its prologue separately:
        // after rotation or a first-trip rewrite its statements may have
        // moved. Only the loop itself may follow this sequence.
        if (FirstJump < End) {
          auto &Body = Function.Body;
          Changed |= Recover({Body, Body.size() - 1, nullptr, &Body.back()});
        }
        return Changed;
      }
    }
    return Recover({Function.Body, End});
  }
  auto Rewrite = [&](unsigned Depth) {
    auto Graph = buildHighRegionGraph(Function);
    if (!HighRegions(Graph, BeforeMove).rewrite(Function, Depth))
      return false;
    // A complete ordinary plan has consumed the jumps. Both a jump and
    // a deep choice can leave a new exit at the head of a loop.
    recoverHighLoopTests(Function, BeforeMove);
    return true;
  };
  auto Layout = [&] {
    if (HasJump) {
      if (Count >= limits::ir::kHighSourceFlowMaxNodes)
        return false;
      return Rewrite(0);
    }
    // Local loop tests need no control graph, even for long runs
    // of independent retries.
    bool Changed = HasLoop && recoverHighLoopTests(Function, BeforeMove);
    if (Count > limits::ir::kSourceRegionBlocks)
      return Changed;
    if (!HasLoop && HasSwitch && recoverHighReturnSwitch(Function))
      return true;
    if (Count < limits::ir::kSourceRegionGuardDepth)
      return Changed;
    unsigned Depth = nesting(Function.Body);
    if (flattenHighReturnGuards(
            Function, Depth > limits::ir::kSourceRegionSectionDepth)) {
      Changed = true;
      Depth = nesting(Function.Body);
    }
    if (Count < limits::ir::kSourceRegionSectionSize)
      return Changed;
    if (Depth <= limits::ir::kSourceRegionSectionDepth)
      return Changed;
    return Rewrite(Depth) || Changed;
  };
  bool Changed = Layout();
  // No branch can enter between the transfer and the return. In an
  // unfinished plan even the last statement can still be a target.
  if (!HasJump || Changed) {
    if (HasCopies && !HasJump && Plain) {
      auto Initialize = [&](std::vector<HighStmt> &Body) {
        Changed |= initializeCheckedResults(Body);
      };
      Initialize(Function.Body);
      walkStmts(Function.Body, [&](HighStmt &S) {
        Initialize(S.Body);
        Initialize(S.ElseBody);
        for (auto &C : S.Cases)
          Initialize(C.Body);
        Initialize(S.DefaultBody);
      });
    }
    // Moving a trailing break to the latch may just have created the
    // guarded do-while. Test the final shape, not only the original one.
    if (HasCopies && (HasGuardedCount || Changed))
      Changed |= recoverGuardedCounts(Function, BeforeMove);
    if (HasCopies && !HasJump)
      Changed |= recoverTerminatedSpan(Function, BeforeMove);
    if (HasCopies && !HasJump && Plain && Function.ReturnsNoValue)
      Changed |= recoverSentinelWalk(Function, BeforeMove);
    Changed |= flattenHighFailureGuards(Function);
    if (HasCopies && !Function.ReturnsNoValue)
      Changed |= foldHighExitCopies(Function);
    if (Plain && Count <= limits::ir::kSourceRegionBlocks)
      Changed |= recoverCompoundRejections(Function.Body, BeforeMove);
  }
  return Changed;
}

} // namespace neverd
