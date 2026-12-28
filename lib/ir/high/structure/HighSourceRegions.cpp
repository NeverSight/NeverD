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

#include "HighCFSimplifyDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/loader/SourceUnwind.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <climits>
#include <cstdint>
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

class HighRegions {
  const HighSourceFlowGraph &Graph;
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
  HighRegions(const HighSourceFlowGraph &Graph,
              const MovingBranchObserver &BeforeMove)
      : Graph(Graph), BeforeMove(BeforeMove) {}

  bool rewrite(HighFunc &Function, unsigned OriginalDepth = 0) {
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
        if (N.Statement && N.Statement != &Function.Body.back() &&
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
          if (S == &Function.Body.back() && S->Kind == StmtKind::Return)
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
    if (!allocateFlags(Function, Plan->Flags))
      return false;
    auto Body = materialize(Plan->Code);
    for (const auto *S : TrailingReturn)
      Body.push_back(*S);
    Function.Body = std::move(Body);
    return true;
  }
};
} // namespace

bool recoverHighSourceRegions(HighFunc &Function,
                              const MovingBranchObserver &BeforeMove) {
  // A plain frame description adds no handler edge to the statement graph.
  // Leave the record attached; both output and navigation still need it.
  if (Function.Body.size() >= limits::ir::kHighSourceFlowMaxNodes ||
      (Function.ExceptionMetadata &&
       !isPlainSourceUnwind(*Function.ExceptionMetadata)) ||
      Function.HasUnresolvedSEHFrame ||
      !Function.CxxContinuationTargets.empty() ||
      !Function.ConversionFailure.empty())
    return false;
  size_t Count = 0;
  bool HasCopies = false;
  bool HasJump = false, HasSwitch = false, HasLoop = false, Supported = true;
  walkStmts(Function.Body, [&](const HighStmt &S) {
    ++Count;
    HasCopies |= S.IsPhiCopy;
    HasJump |= S.Kind == StmtKind::Goto && S.GotoTarget != InvalidVA;
    HasSwitch |= S.Kind == StmtKind::Switch;
    HasLoop |= S.Kind == StmtKind::While;
    Supported &= S.Kind != StmtKind::SEHTry && S.Kind != StmtKind::CxxTry &&
                 S.Kind != StmtKind::ItaniumTry && !S.AbnormalExit &&
                 !S.LeavesTry && S.CxxContinuationReturnTargets.empty();
  });
  if (!Supported)
    return false;
  auto Layout = [&] {
    if (HasJump) {
      if (Count >= limits::ir::kHighSourceFlowMaxNodes)
        return false;
      const auto Graph = buildHighRegionGraph(Function);
      return HighRegions(Graph, BeforeMove).rewrite(Function);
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
    const auto Graph = buildHighRegionGraph(Function);
    return HighRegions(Graph, BeforeMove).rewrite(Function, Depth) || Changed;
  };
  bool Changed = Layout();
  // No branch can enter between the transfer and the return. In an
  // unfinished plan even the last statement can still be a target.
  if (HasCopies && (!HasJump || Changed) && !Function.ReturnsNoValue)
    Changed |= foldHighExitCopies(Function);
  return Changed;
}

} // namespace neverd
