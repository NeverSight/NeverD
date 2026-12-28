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

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceRegions.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/loader/SourceUnwind.h"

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

class HighRegions {
  const HighSourceFlowGraph &Graph;
  const MovingBranchObserver &BeforeMove;
  std::vector<ExprPtr> Flags;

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
      const auto &Node = Graph.Nodes[T.Index + 1];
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
          (S.Kind == StmtKind::IfElse || S.Kind == StmtKind::DoWhile))))
      BeforeMove(*From, S);
  }

  std::vector<HighStmt> materialize(const Region::List &Code) const {
    std::vector<HighStmt> Out;
    Out.reserve(Code.size());
    for (const auto &R : Code) {
      if (R.K == Region::Declare)
        continue; // HighIR locals are declared by their uses.
      HighStmt &S = Out.emplace_back();
      switch (R.K) {
      case Region::Body:
        S = *Graph.Nodes[R.Index + 1].Statement;
        break;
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
        const auto &Original = *Graph.Nodes[R.Index + 1].Statement;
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
        if (R.K == Region::DoWhile)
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
      case Region::Declare:
      case Region::Copies:
        llvm_unreachable("not a HighIR region operation");
      }
    }
    if (Out.size() >= 2) {
      auto &Copy = Out[Out.size() - 2];
      if (foldHighBooleanExit(Copy, Out.back())) {
        Copy = std::move(Out.back());
        Out.pop_back();
      }
    }
    return Out;
  }

public:
  HighRegions(const HighSourceFlowGraph &Graph,
              const MovingBranchObserver &BeforeMove)
      : Graph(Graph), BeforeMove(BeforeMove) {}

  bool rewrite(HighFunc &Function) {
    if (!Graph.Diagnostics.Complete || !Graph.Entry ||
        Graph.Nodes.size() - 1 > limits::ir::kSourceRegionBlocks)
      return false;
    // Node zero is not a statement. A reachable implicit end of function
    // cannot simply become an empty arm of an earlier conditional.
    std::vector<Block> Blocks(Graph.Nodes.size() - 1);
    for (size_t I = 1; I < Graph.Nodes.size(); ++I) {
      const auto &Node = Graph.Nodes[I];
      auto &B = Blocks[I - 1];
      B.Empty = controlOnly(Node);
      B.Switch = Node.Statement && Node.Statement->Kind == StmtKind::Switch;
      for (auto To : Node.Successors) {
        if (!To)
          return false;
        B.Edges.push_back({static_cast<unsigned>(To - 1)});
      }
      if (const auto *S = Node.Statement; S && S->Kind == StmtKind::Return)
        B.ReturnOnly = !S->RetVal || S->RetVal->Kind == ExprKind::Const ||
                       S->RetVal->Kind == ExprKind::Var;
    }
    auto Plan = build(Blocks, Graph.Entry - 1);
    if (!Plan || !allocateFlags(Function, Plan->Flags))
      return false;
    Function.Body = materialize(Plan->Code);
    return true;
  }
};
} // namespace

bool recoverHighSourceRegions(HighFunc &Function,
                              const MovingBranchObserver &BeforeMove) {
  // A plain frame description adds no handler edge to the statement graph.
  // Leave the record attached; both output and navigation still need it.
  if (Function.Body.size() > limits::ir::kSourceRegionBlocks ||
      (Function.ExceptionMetadata &&
       !isPlainSourceUnwind(*Function.ExceptionMetadata)) ||
      Function.HasUnresolvedSEHFrame ||
      !Function.CxxContinuationTargets.empty() ||
      !Function.ConversionFailure.empty())
    return false;
  size_t Count = 0;
  bool HasJump = false, HasSwitch = false, HasLoop = false, Supported = true;
  walkStmts(Function.Body, [&](const HighStmt &S) {
    ++Count;
    HasJump |= S.Kind == StmtKind::Goto && S.GotoTarget != InvalidVA;
    HasSwitch |= S.Kind == StmtKind::Switch;
    HasLoop |= S.Kind == StmtKind::While;
    Supported &= S.Kind != StmtKind::SEHTry && S.Kind != StmtKind::CxxTry &&
                 S.Kind != StmtKind::ItaniumTry && !S.AbnormalExit &&
                 !S.LeavesTry && S.CxxContinuationReturnTargets.empty();
  });
  if (!Supported)
    return false;
  if (!HasJump) {
    // Local latch recovery needs no control graph, even for long runs
    // of independent retries.
    bool Changed = HasLoop && recoverHighLoopLatches(Function, BeforeMove);
    if (Count > limits::ir::kSourceRegionBlocks)
      return Changed;
    if (!HasLoop && HasSwitch && recoverHighReturnSwitch(Function))
      return true;
    return flattenHighReturnGuards(Function) || Changed;
  }
  if (Count > limits::ir::kSourceRegionBlocks)
    return false;
  const auto Graph = buildHighRegionGraph(Function);
  return HighRegions(Graph, BeforeMove).rewrite(Function);
}

} // namespace neverd
