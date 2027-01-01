//===- HighCopyProp.cpp - Copy propagation and alias resolution ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Copy propagation, alias resolution, and expression inlining passes for
/// HighIR dead-code elimination.  Phases extracted from the monolithic DCE
/// pipeline:
///
///   Phase 1  — resolveRegAliases (zext/sext of same register)
///   Phase 2  — foldCopyChains (single-def copy chain folding)
///   Phase 3  — propagatePhiCopies (phi-style copy propagation)
///   Phase 4  — foldMultiUseCopies (multi-use copy folding)
///   Phase 5  — inlineSingleDefSingleUse (single-def single-use inlining)
///   Phase 6  — scopedCopyPropagation (scope-aware, outside loops)
///   Phase 11 — eliminateRegAliasCopies
///   Phase 12 — eliminateLoopAliases
///
/// Shared helpers: resolveCopyChains, rewriteRhsVars, countExprVarUsesUpToTwo,
/// inlineSingleDefs.
///
/// See also:
///   HighDCE.cpp         — iterative DCE, expression simplification, rename
///   HighDCEDetail.h     — shared declarations
///
//===----------------------------------------------------------------------===//

#include "../HighFaults.h"
#include "HighDCEDetail.h"
#include "HighRuntimeEntries.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighExprVisits.h"
#include "neverd/ir/high/MedToHigh.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <functional>
#include <set>
#include <unordered_set>
#include <utility>

namespace neverd {

//===----------------------------------------------------------------------===//
// Shared helpers
//===----------------------------------------------------------------------===//

bool containsNonMovableEffect(const ExprPtr &E) {
  llvm::SmallVector<const HighExpr *, 8> Worklist;
  if (E)
    Worklist.push_back(E.get());
  HighExprSet Seen;
  while (!Worklist.empty()) {
    const HighExpr *Current = Worklist.back();
    Worklist.pop_back();
    if (!Seen.insert(Current).second)
      continue;
    if (Current->Kind == ExprKind::Load || Current->Kind == ExprKind::Store ||
        Current->Kind == ExprKind::Call ||
        Current->Kind == ExprKind::EntryRegister ||
        Current->IntrinsicId != Intrinsic::None ||
        !Current->IntrinsicOutputs.empty() || Current->Op == NdOp::ATOMIC_ADD ||
        Current->Op == NdOp::ATOMIC_XCHG ||
        Current->Op == NdOp::ATOMIC_CMPXCHG ||
        Current->MemoryOrdering != NdMemoryOrdering::None ||
        Current->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return true;
    Current->forEachChildExpr(
        [&](const ExprPtr &Operand) { Worklist.push_back(Operand.get()); });
  }
  return false;
}

/// Whether \p Is holds for \p E or for an expression below it.
template <typename Predicate>
static bool anyExpr(const HighExpr *E, const Predicate &Is) {
  llvm::SmallVector<const HighExpr *, 8> Worklist{E};
  HighExprSet Seen;
  while (!Worklist.empty()) {
    const HighExpr *Current = Worklist.back();
    Worklist.pop_back();
    if (!Current || !Seen.insert(Current).second)
      continue;
    if (Is(*Current))
      return true;
    Current->forEachChildExpr(
        [&](const ExprPtr &Operand) { Worklist.push_back(Operand.get()); });
  }
  return false;
}

/// A call that may do something. The builtin that names the return address
/// (MedOp::ReturnAddressRead) only reads.
static bool isEffectfulCall(const HighExpr &E) {
  return E.Kind == ExprKind::Call && E.CallTarget != "__builtin_return_address";
}
bool containsCall(const HighExpr *E) { return anyExpr(E, isEffectfulCall); }

/// What \p Value converts, or takes a part of: neither does anything itself.
static ExprPtr convertedValue(ExprPtr Value) {
  while (Value && !Value->Operands.empty() &&
         (Value->Kind == ExprKind::Cast || Value->Kind == ExprKind::BitCast ||
          (Value->Kind == ExprKind::UnaryOp && Value->Operands.size() == 1) ||
          (Value->Kind == ExprKind::BinOp && Value->Op == NdOp::SUBBYTES &&
           Value->Operands.size() == 2 && Value->Operands[1] &&
           Value->Operands[1]->Kind == ExprKind::Const)))
    Value = Value->Operands[0];
  return Value;
}

bool keepObservedRead(HighStmt &S) {
  ExprPtr Value = convertedValue(S.Val);
  if (!Value || Value->Kind != ExprKind::Load || !Value->SourceObservedLoad)
    return false;
  S.Kind = StmtKind::ExprStmt;
  S.Val = std::move(Value);
  S.Dst = nullptr;
  return true;
}

bool keepOnlyEffects(HighStmt &S) {
  ExprPtr Value = convertedValue(S.Val);
  if (Value && isEffectfulCall(*Value)) {
    S.Kind = StmtKind::Call;
    S.CallExpr = std::move(Value);
    S.Dst = nullptr;
    S.Val = nullptr;
    return true;
  }
  if (!anyExpr(S.Val.get(), [](const HighExpr &X) {
        return isEffectfulCall(X) || X.Kind == ExprKind::Store;
      }))
    return false;
  S.Kind = StmtKind::ExprStmt;
  S.Dst = nullptr;
  return true;
}

void resolveCopyChains(VarKeyMap<ExprPtr> &Map) {
  for (auto &[Key, Val] : Map) {
    VarKeySet Visited{Key};
    auto Cur = Val;
    while (Cur && Cur->Kind == ExprKind::Var) {
      auto CurKey = VK(Cur->Var);
      auto It = Map.find(CurKey);
      if (It == Map.end() || Visited.count(CurKey))
        break;
      Visited.insert(CurKey);
      Cur = It->second;
    }
    Val = Cur;
  }
}

/// Taking the address of a local exposes that storage. Taking the address
/// of a load instead uses its pointer by value.
template <typename Visit>
static void forEachAddressedLocal(const HighExpr &E, Visit Record) {
  if (E.Kind != ExprKind::Addr)
    return;
  for (const auto &Op : E.Operands)
    if (Op && (Op->Kind == ExprKind::Var || Op->Kind == ExprKind::Phi))
      Record(VK(Op->Var));
}

// Source SSA operations become ordinary mutable assignments after PHIs are
// lowered. A one-definition expression can still read a loop-carried value;
// duplicating that expression after an edge write changes its value. All copy
// and expression inlining owners use this same conservative stability proof.
void filterStableCopyCandidates(const std::vector<HighStmt> &Stmts,
                                VarKeyMap<ExprPtr> &Candidates) {
  if (Candidates.empty())
    return;
  constexpr size_t NoDependency = ~size_t{0};
  struct User {
    size_t Index;
    size_t Next;
  };
  struct Node {
    size_t FirstUser = NoDependency;
    bool Defined = false;
    bool Unstable = false;
  };
  struct Variable {
    size_t Node;
    const HighExpr *Original = nullptr;
    size_t Replacement = NoDependency;
  };
  llvm::SmallVector<Node, 16> Nodes;
  // Only the propagation step reads these edges, in no particular order.
  // Store them together instead of growing a vector on each node.
  llvm::SmallVector<User, 16> Users;
  auto AddUser = [&](size_t Input, size_t Index) {
    if (Input == NoDependency)
      return;
    Users.push_back({Index, Nodes[Input].FirstUser});
    Nodes[Input].FirstUser = Users.size() - 1;
  };
  llvm::SmallDenseMap<DenseVarKey, Variable, 8> Variables;
  llvm::SmallDenseMap<const HighExpr *, size_t, 8> Expressions;
  llvm::SmallVector<std::pair<const HighExpr *, size_t>, 16> ExpressionsToVisit;
  struct Definition {
    VarKey Key;
    size_t Index;
    const HighExpr *Value;
  };
  llvm::SmallVector<Definition, 16> Definitions;
  llvm::SmallVector<size_t, 16> Work;
  // Each candidate gets a variable node even when it lacks a definition.
  Variables.reserve(Candidates.size());
  Nodes.reserve(Candidates.size());
  auto InternVariable = [&](VarKey Key) -> Variable & {
    auto [It, Added] = Variables.try_emplace(Key, Variable{Nodes.size()});
    if (Added)
      Nodes.emplace_back();
    return It->second;
  };
  auto MarkUnstable = [&](size_t Index) {
    if (!Nodes[Index].Unstable) {
      Nodes[Index].Unstable = true;
      Work.push_back(Index);
    }
  };
  auto IsLocal = [](const HighExpr *E) {
    return E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi;
  };
  // An intrinsic may write a local without a separate assignment. An
  // address exposes the storage itself, even when no write is visible.
  auto RecordWrites = [&](const HighExpr *E) {
    for (const MedVar &Out : E->IntrinsicOutputs)
      MarkUnstable(InternVariable(VK(Out)).Node);
    forEachAddressedLocal(
        *E, [&](VarKey Key) { MarkUnstable(InternVariable(Key).Node); });
  };
  auto IsLeaf = [](const HighExpr *E) {
    return E->Operands.empty() && !E->IndirectTarget;
  };
  auto InternLeaf = [&](const HighExpr *E) {
    RecordWrites(E);
    return IsLocal(E) ? InternVariable(VK(E->Var)).Node : NoDependency;
  };
  auto InternExpression = [&](const HighExpr *E) {
    if (IsLeaf(E))
      return InternLeaf(E);
    // An operation on a leaf and a constant has at most one dependency.
    // Use that input directly without changing the expression itself.
    if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
        !E->IndirectTarget) {
      const auto *L = E->Operands[0].get();
      const auto *R = E->Operands[1].get();
      if (L && R && IsLeaf(L) && IsLeaf(R) &&
          (L->Kind == ExprKind::Const || R->Kind == ExprKind::Const)) {
        RecordWrites(E);
        const size_t First = InternLeaf(L);
        const size_t Second = InternLeaf(R);
        return First == NoDependency ? Second : First;
      }
    }
    auto [It, Added] = Expressions.try_emplace(E, Nodes.size());
    if (Added) {
      Nodes.emplace_back();
      ExpressionsToVisit.emplace_back(E, It->second);
    }
    return It->second;
  };
  // A non-assignment may expose storage or produce an extra output, but it
  // adds no dependency between locals. Inspect its DAG without building
  // users for every operand or extending the self-read checks.
  HighExprSet Checked;
  llvm::SmallVector<const HighExpr *, 8> Other;
  auto Queue = [&](const ExprPtr &E) {
    if (IsLeaf(E.get()))
      RecordWrites(E.get());
    else if (firstVisitThroughOwner(E, Checked))
      Other.push_back(E.get());
  };
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !IsLocal(S.Dst.get())) {
      forEachExpr(S, Queue);
      while (!Other.empty()) {
        const HighExpr *E = Other.pop_back_val();
        RecordWrites(E);
        E->forEachChildExpr(Queue);
      }
      return;
    }
    const auto Key = VK(S.Dst->Var);
    const size_t Input = S.Val ? InternExpression(S.Val.get()) : NoDependency;
    auto &V = InternVariable(Key);
    V.Original = S.Val.get();
    V.Replacement = Input;
    const size_t Index = V.Node;
    if (Nodes[Index].Defined || S.IsPhiCopy || S.Dst->Kind == ExprKind::Phi)
      MarkUnstable(Index);
    Nodes[Index].Defined = true;
    if (Input != NoDependency) {
      AddUser(Input, Index);
      if (Input == Index)
        MarkUnstable(Index);
      else if (!IsLeaf(S.Val.get()))
        Definitions.push_back({Key, Index, S.Val.get()});
    }
  });
  for (const auto &[Key, Value] : Candidates) {
    // Only a resolved chain needs a separate input. Interning that
    // expression may grow Variables, so reacquire the entry afterwards.
    if (InternVariable(Key).Original != Value.get()) {
      const size_t Input = Value ? InternExpression(Value.get()) : NoDependency;
      Variables.find(Key)->second.Replacement = Input;
    }
  }
  // Connect shared expressions once. An unstable read taints the expression
  // containing it and every local assigned that expression; no expanded set
  // of all transitive variable dependencies is needed for each assignment.
  for (size_t I = 0; I < ExpressionsToVisit.size(); ++I) {
    const auto [E, Index] = ExpressionsToVisit[I];
    RecordWrites(E);
    if (IsLocal(E))
      AddUser(InternVariable(VK(E->Var)).Node, Index);
    E->forEachChildExpr([&](const ExprPtr &Operand) {
      AddUser(InternExpression(Operand.get()), Index);
    });
  }
  auto Propagate = [&] {
    while (!Work.empty()) {
      const size_t Index = Work.back();
      Work.pop_back();
      for (size_t I = Nodes[Index].FirstUser; I != NoDependency;
           I = Users[I].Next)
        MarkUnstable(Users[I].Index);
    }
  };
  Propagate();

  // A single assignment may still read its own destination. Check that
  // direct expression relation without following other variables' definitions:
  // a cycle between distinct single-definition locals is not a self-read.
  // Already unstable definitions and destinations never read in this graph
  // need no further traversal. Leaf self-reads were classified when interned.
  llvm::SmallVector<const HighExpr *, 32> Pending;
  HighExprSet Seen;
  for (const auto &[Key, Index, Value] : Definitions) {
    if (Nodes[Index].Unstable || Nodes[Index].FirstUser == NoDependency)
      continue;
    Pending.clear();
    Seen.clear();
    Pending.push_back(Value);
    while (!Pending.empty()) {
      const HighExpr *E = Pending.pop_back_val();
      if (!E || !Seen.insert(E).second)
        continue;
      if (IsLocal(E) && VK(E->Var) == Key) {
        MarkUnstable(Index);
        Propagate();
        break;
      }
      E->forEachChildExpr(
          [&](const ExprPtr &Operand) { Pending.push_back(Operand.get()); });
    }
  }
  for (auto I = Candidates.begin(); I != Candidates.end();) {
    const Variable &V = Variables.find(I->first)->second;
    const size_t Input = V.Replacement;
    if (!Nodes[V.Node].Defined || Nodes[V.Node].Unstable ||
        (Input != NoDependency && Nodes[Input].Unstable))
      I = Candidates.erase(I);
    else
      ++I;
  }
}

void rewriteRhsVars(std::vector<HighStmt> &Stmts,
                    const VarKeyMap<ExprPtr> &Candidates) {
  auto Map = Candidates;
  filterStableCopyCandidates(Stmts, Map);
  if (Map.empty())
    return;
  HighExprSet Seen;
  std::function<void(ExprPtr &)> Rewrite = [&](ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Var) {
      auto It = Map.find(VK(E->Var));
      if (It != Map.end()) {
        E = It->second;
        return;
      }
    }
    if (!Seen.insert(E.get()).second)
      return;
    for (auto &Op : E->Operands)
      Rewrite(Op);
    Rewrite(E->IndirectTarget);
  };
  walkStmts(Stmts, [&](HighStmt &S) { forEachRhsExpr(S, Rewrite); });
}

// All counts below saturate at two. A second path to an inner node must
// reach its children again, but later paths cannot affect any count. Leaves
// are already bounded by the edges of the visited parents and the roots.
template <typename CountUse>
static void visitExprUses(const ExprPtr &Root, HighExprUseVisits &Visits,
                          CountUse Count) {
  if (!Root)
    return;
  llvm::SmallVector<const ExprPtr *, 8> Work{&Root};
  while (!Work.empty()) {
    const ExprPtr &Owner = *Work.pop_back_val();
    const HighExpr *Current = Owner.get();
    if (!Current->Operands.empty() || Current->IndirectTarget) {
      // Callers may submit a root more than once. Below a root, a node
      // reached through its only owning edge is already bounded by the
      // parent's two visits. A cycle must pass a shared node or the root.
      if (&Owner == &Root || Owner.use_count() != 1) {
        auto &Seen = Visits[Current];
        if (Seen == 2)
          continue;
        ++Seen;
      }
      Current->forEachChildExpr(
          [&](const ExprPtr &Child) { Work.push_back(&Child); });
    }
    Count(*Current);
  }
}

void countExprVarUsesUpToTwo(const ExprPtr &E, HighVarCounts &Uses,
                             HighExprUseVisits &Visits) {
  visitExprUses(E, Visits, [&](const HighExpr &Current) {
    if (Current.Kind == ExprKind::Var) {
      auto &Count = Uses[VK(Current.Var)];
      Count = std::min(2, Count + 1);
    }
  });
}

bool inlineSingleDefs(std::vector<HighStmt> &Stmts,
                      const VarKeyMap<ExprPtr> &Candidates) {
  auto Defs = Candidates;
  filterStableCopyCandidates(Stmts, Defs);
  if (Defs.empty())
    return false;
  bool Changed = false;
  HighExprSet Seen;
  std::function<void(ExprPtr &)> DoInline = [&](ExprPtr &E) {
    if (!E)
      return;
    if (E->Kind == ExprKind::Var) {
      auto It = Defs.find(VK(E->Var));
      if (It != Defs.end()) {
        Changed |= E != It->second;
        E = It->second;
        return;
      }
    }
    if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
        !E->Operands.empty() && E->Operands[0]->Kind == ExprKind::Var) {
      auto It = Defs.find(VK(E->Operands[0]->Var));
      if (It != Defs.end()) {
        Changed |= E->Operands[0] != It->second;
        E->Operands[0] = It->second;
        return;
      }
    }
    if (!Seen.insert(E.get()).second)
      return;
    for (auto &Op : E->Operands)
      DoInline(Op);
    DoInline(E->IndirectTarget);
  };
  walkStmts(Stmts, [&](HighStmt &S) { forEachRhsExpr(S, DoInline); });
  return Changed;
}

//===----------------------------------------------------------------------===//
// Phase 1: Resolve register aliases (zext/sext of same register)
//===----------------------------------------------------------------------===//

void resolveRegAliases(std::vector<HighStmt> &Stmts) {
  VarKeyMap<ExprPtr> AliasMap;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var || S.Dst->Var.Kind != MedVar::Reg)
      return;
    if (S.Val->Kind == ExprKind::UnaryOp &&
        (S.Val->Op == NdOp::INT_ZEXT || S.Val->Op == NdOp::INT_SEXT) &&
        !S.Val->Operands.empty() && S.Val->Operands[0]->Kind == ExprKind::Var &&
        S.Val->Operands[0]->Var.Kind == MedVar::Reg &&
        S.Dst->Var.RegOff == S.Val->Operands[0]->Var.RegOff)
      AliasMap[VK(S.Dst->Var)] = S.Val;
    if (S.Val->Kind == ExprKind::Var && S.Val->Var.Kind == MedVar::Reg &&
        S.Dst->Var.RegOff == S.Val->Var.RegOff &&
        S.Dst->Var.Size == S.Val->Var.Size)
      AliasMap[VK(S.Dst->Var)] = S.Val;
  });
  if (!AliasMap.empty())
    rewriteRhsVars(Stmts, AliasMap);
}

//===----------------------------------------------------------------------===//
// Phase 2: Fold single-def copy chains
//===----------------------------------------------------------------------===//

static bool isVariableCopy(const HighStmt &S) {
  return S.Kind == StmtKind::Assign && S.Dst && S.Val &&
         S.Dst->Kind == ExprKind::Var && S.Val->Kind == ExprKind::Var &&
         VK(S.Dst->Var) != VK(S.Val->Var);
}

void foldCopyChains(HighFunc &Func) {
  // This pass only replaces copies in the outer list. A nested copy alone
  // does not need a whole-function definition and use count.
  if (std::none_of(Func.Body.begin(), Func.Body.end(), isVariableCopy))
    return;
  HighVarCounts VarDefCount;
  HighVarCounts VarUseCount;
  VarKeyMap<ExprPtr> VarDefValue;
  HighExprUseVisits Visits;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var) {
      auto Key = VK(S.Dst->Var);
      VarDefCount[Key]++;
      VarDefValue[Key] = S.Val;
    }
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      countExprVarUsesUpToTwo(E, VarUseCount, Visits);
    });
  });

  VarKeyMap<ExprPtr> FoldMap;
  for (auto &S : Func.Body) {
    if (!isVariableCopy(S))
      continue;
    auto SrcKey = VK(S.Val->Var);
    auto DstKey = VK(S.Dst->Var);
    if (VarDefCount.lookup(SrcKey) != 1 || VarUseCount.lookup(SrcKey) != 1)
      continue;
    auto It = VarDefValue.find(SrcKey);
    if (It == VarDefValue.end() || !It->second)
      continue;
    if (It->second->Kind == ExprKind::Call ||
        containsNonMovableEffect(It->second))
      continue;
    FoldMap[DstKey] = It->second;
  }
  filterStableCopyCandidates(Func.Body, FoldMap);
  if (!FoldMap.empty()) {
    for (auto &S : Func.Body) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
        continue;
      if (S.Dst->Kind != ExprKind::Var || S.Val->Kind != ExprKind::Var)
        continue;
      auto It = FoldMap.find(VK(S.Dst->Var));
      if (It != FoldMap.end())
        S.Val = It->second;
    }
  }
  // A replacement can still read a source from another folded copy. Recompute
  // liveness after rewriting, rather than deleting the old set of sources;
  // the shared DCE also preserves any branch entries at dead assignments.
}

//===----------------------------------------------------------------------===//
// Phase 3: Phi-style copy propagation
//===----------------------------------------------------------------------===//

void propagatePhiCopies(std::vector<HighStmt> &Stmts) {
  HighVarCounts DefCount;
  VarKeyMap<ExprPtr> CopyMap;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var) {
      auto Key = VK(S.Dst->Var);
      DefCount[Key]++;
      if (S.Val && S.Val->Kind == ExprKind::Var)
        CopyMap[Key] = S.Val;
    }
  });
  for (auto It = CopyMap.begin(); It != CopyMap.end();) {
    if (DefCount.lookup(It->first) > 1)
      It = CopyMap.erase(It);
    else
      ++It;
  }
  if (!CopyMap.empty()) {
    resolveCopyChains(CopyMap);
    rewriteRhsVars(Stmts, CopyMap);
  }
}

//===----------------------------------------------------------------------===//
// Phase 4: Multi-use copy folding
//===----------------------------------------------------------------------===//

void foldMultiUseCopies(std::vector<HighStmt> &Stmts) {
  struct Local {
    const ExprPtr *Definition = nullptr;
    bool Excluded = false;
  };
  llvm::SmallDenseMap<DenseVarKey, Local, 8> Sources;
  llvm::SmallVector<ExprPtr *, 16> Copies;
  const auto AssignsLocal = [](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var;
  };
  const auto IsCopy = [&](const HighStmt &S) {
    return AssignsLocal(S) && S.Val && S.Val->Kind == ExprKind::Var &&
           S.Val->Operands.empty() && !S.Val->IndirectTarget &&
           S.Val->IntrinsicOutputs.empty();
  };
  // Identify the actual copy slots before walking any expression graph.
  // Only locals read by such a slot can provide a replacement.
  walkStmts(Stmts, [&](HighStmt &S) {
    if (IsCopy(S)) {
      Sources.try_emplace(VK(S.Val->Var));
      Copies.push_back(&S.Val);
    }
  });
  if (Copies.empty())
    return;

  const auto Exclude = [&](const MedVar &V) {
    if (auto It = Sources.find(VK(V)); It != Sources.end())
      It->second.Excluded = true;
  };
  HighExprSet Seen;
  llvm::SmallVector<const HighExpr *, 16> Pending;
  const auto Read = [&](const ExprPtr &E) {
    if (firstVisitThroughOwner(E, Seen))
      Pending.push_back(E.get());
  };
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (AssignsLocal(S)) {
      if (auto It = Sources.find(VK(S.Dst->Var)); It != Sources.end()) {
        auto &Info = It->second;
        if (Info.Definition || !S.Val)
          Info.Excluded = true;
        else
          Info.Definition = &S.Val;
      }
    } else if (S.Dst) {
      if (S.Dst->Kind == ExprKind::Phi)
        Exclude(S.Dst->Var);
      else if (S.Dst->Kind != ExprKind::Var)
        Read(S.Dst);
    }

    // A shared variable can also occur outside the copy. Exempt just the
    // assignment slot, not all references to that expression.
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      if (&E != &S.Val || !IsCopy(S))
        Read(E);
    });
    while (!Pending.empty()) {
      const HighExpr *E = Pending.pop_back_val();
      if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi)
        Exclude(E->Var);
      for (const MedVar &Output : E->IntrinsicOutputs)
        Exclude(Output);
      E->forEachChildExpr(Read);
    }
  });
  VarKeyMap<ExprPtr> PropMap;
  for (const auto &[Key, Info] : Sources)
    if (!Info.Excluded && Info.Definition &&
        !containsNonMovableEffect(*Info.Definition))
      PropMap.emplace(Key, *Info.Definition);
  filterStableCopyCandidates(Stmts, PropMap);
  // No statement moves during the proof. Rewrite only the slots it checked.
  for (ExprPtr *Copy : Copies)
    if (auto It = PropMap.find(VK((*Copy)->Var)); It != PropMap.end())
      *Copy = It->second;
}

//===----------------------------------------------------------------------===//
// Phase 5: Inline single-def single-use expressions
//===----------------------------------------------------------------------===//

void inlineSingleDefSingleUse(std::vector<HighStmt> &Stmts) {
  VarKeyMap<ExprPtr> SingleUseDefs;
  HighVarCounts SingleDefCount;
  HighVarCounts SingleUseCount;
  HighExprUseVisits Visits;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        S.Dst->Kind == ExprKind::Var) {
      auto Key = VK(S.Dst->Var);
      SingleDefCount[Key]++;
      bool IsInlineable =
          S.Val->Kind == ExprKind::BinOp || S.Val->Kind == ExprKind::UnaryOp ||
          S.Val->Kind == ExprKind::Var || S.Val->Kind == ExprKind::Const;
      if (IsInlineable)
        SingleUseDefs[Key] = S.Val;
    }
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      countExprVarUsesUpToTwo(E, SingleUseCount, Visits);
    });
  });
  for (auto It = SingleUseDefs.begin(); It != SingleUseDefs.end();) {
    // Count first: rejected definitions need no expression-graph proof.
    // The effect predicate includes ordered and segmented memory accesses.
    if (SingleDefCount.lookup(It->first) != 1 ||
        SingleUseCount.lookup(It->first) > 1 ||
        containsNonMovableEffect(It->second))
      It = SingleUseDefs.erase(It);
    else
      ++It;
  }
  if (!SingleUseDefs.empty())
    inlineSingleDefs(Stmts, SingleUseDefs);
}

namespace {

/// How many times \p Func assigns and reads each variable, each count capped
/// at two, and the addresses a jump or the exception runtime enters.
struct AssignsAndReads {
  struct Local {
    int Defs = 0;
    int Reads = 0;
    bool Copied = false;
    bool AddressTaken = false;
    bool singleUse() const { return Defs == 1 && Reads == 1 && !AddressTaken; }
  };
  llvm::DenseMap<DenseVarKey, Local> Locals;
  std::set<va_t> Targets;
};

AssignsAndReads countAssignsAndReads(const HighFunc &Func) {
  AssignsAndReads Counts;
  Counts.Targets = runtimeEntries(Func);
  HighExprUseVisits Visits;
  auto CountReads = [&](const ExprPtr &Root) {
    visitExprUses(Root, Visits, [&](const HighExpr &E) {
      if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
        int &Count = Counts.Locals[VK(E.Var)].Reads;
        Count = std::min(2, Count + 1);
      }
      for (const MedVar &Output : E.IntrinsicOutputs)
        Counts.Locals[VK(Output)].Defs = 2;
      forEachAddressedLocal(
          E, [&](VarKey Key) { Counts.Locals[Key].AddressTaken = true; });
    });
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto && S.GotoTarget != 0 &&
        S.GotoTarget != InvalidVA)
      Counts.Targets.insert(S.GotoTarget);
    for (const HighEHClause &Clause : S.EHClauses)
      Counts.Targets.insert(Clause.HandlerVA);
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)) {
      int &Count = Counts.Locals[VK(S.Dst->Var)].Defs;
      Count = std::min(2, Count + 1);
      if (S.Val && S.Val->Kind == ExprKind::Var && S.Val->Operands.empty())
        Counts.Locals[VK(S.Val->Var)].Copied = true;
    }
    forEachRhsExpr(S, CountReads);
    // A destination in memory reads its address.
    if (S.Dst && S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      CountReads(S.Dst);
  });
  return Counts;
}

} // namespace

bool inlineAdjacentLoads(HighFunc &Func) {
  // A handler may observe which statement a faulting read belonged to.
  if (Func.StructuredExceptionRegions || Func.UnstructuredExceptionRegions)
    return false;
  const AssignsAndReads Counts = countAssignsAndReads(Func);
  const std::set<va_t> &Targets = Counts.Targets;
  // Evaluating \p Root reads memory at most: no call, store, intrinsic or
  // ordered access.
  const auto Pure = [](const ExprPtr &Root) {
    return !anyExpr(Root.get(), [](const HighExpr &E) {
      return E.Kind == ExprKind::Call || E.Kind == ExprKind::Store ||
             E.IntrinsicId != Intrinsic::None || !E.IntrinsicOutputs.empty() ||
             E.MemoryOrdering != NdMemoryOrdering::None ||
             E.MemoryAddressSpace != NdMemoryAddressSpace::Default;
    });
  };
  // The slot holding variable \p Key in \p Root, when it reads it once.
  const auto SlotOf = [](ExprPtr &Root, const VarKey &Key) -> ExprPtr * {
    llvm::SmallVector<ExprPtr *, 8> Work{&Root};
    HighExprSet Seen;
    while (!Work.empty()) {
      ExprPtr *Slot = Work.pop_back_val();
      HighExpr *E = Slot->get();
      if (!E || !Seen.insert(E).second)
        continue;
      if (E->Kind == ExprKind::Var && VK(E->Var) == Key)
        return Slot;
      for (size_t I = E->Operands.size(); I != 0; --I)
        if (!highOperandMayBeSkipped(*E, I - 1))
          Work.push_back(&E->Operands[I - 1]);
    }
    return nullptr;
  };
  // The statement \p N reads its operands before any effect of its own, so a
  // read moved into it keeps its place among the program's effects: every
  // operand is pure, or \p N is one call whose arguments are.
  auto Takes = [&](HighStmt &N, const VarKey &Key) -> ExprPtr * {
    auto CallArgument = [&](ExprPtr &Call) -> ExprPtr * {
      if (!Call || Call->Kind != ExprKind::Call)
        return nullptr;
      if (!Pure(Call->IndirectTarget))
        return nullptr;
      for (const ExprPtr &Operand : Call->Operands)
        if (!Pure(Operand))
          return nullptr;
      return SlotOf(Call, Key);
    };
    switch (N.Kind) {
    case StmtKind::Assign:
      if (!N.Dst || N.Dst->Kind != ExprKind::Var)
        return nullptr;
      if (Pure(N.Val))
        return SlotOf(N.Val, Key);
      return CallArgument(N.Val);
    case StmtKind::Call:
      return CallArgument(N.CallExpr);
    case StmtKind::Store:
      if (!Pure(N.StoreAddr) || !Pure(N.StoreVal))
        return nullptr;
      if (ExprPtr *Slot = SlotOf(N.StoreAddr, Key))
        return Slot;
      return SlotOf(N.StoreVal, Key);
    case StmtKind::Return:
      if (Pure(N.RetVal))
        return SlotOf(N.RetVal, Key);
      return CallArgument(N.RetVal);
    case StmtKind::If:
    case StmtKind::IfElse:
      return Pure(N.Cond) ? SlotOf(N.Cond, Key) : nullptr;
    case StmtKind::Switch:
      return Pure(N.SwitchExpr) ? SlotOf(N.SwitchExpr, Key) : nullptr;
    default:
      // A loop condition runs again on each pass; the read ran once.
      return nullptr;
    }
  };
  auto Entered = [&](const HighStmt &S) {
    return S.Addr != 0 && S.Addr != InvalidVA && Targets.count(S.Addr);
  };
  // A statement that writes only the support library's state, as the
  // hand-over of a Go closure's context just before its call does: a read
  // moves past it into the call.
  auto WritesOnlySupportState = [](const HighStmt &S) {
    const HighExpr *Call = S.Kind == StmtKind::Call       ? S.CallExpr.get()
                           : S.Kind == StmtKind::ExprStmt ? S.Val.get()
                                                          : nullptr;
    return Call && writesOnlySupportState(Call->IntrinsicId);
  };
  bool Changed = false;
  std::function<void(std::vector<HighStmt> &)> Visit =
      [&](std::vector<HighStmt> &L) {
        for (size_t I = 0; I + 1 < L.size();) {
          HighStmt &Def = L[I];
          size_t UseAt = I + 1;
          while (UseAt + 1 < L.size() && WritesOnlySupportState(L[UseAt]) &&
                 !Entered(L[UseAt]))
            ++UseAt;
          HighStmt &Use = L[UseAt];
          // The C writer may print a PHI copy away from its place, which
          // would move the read with it.
          const bool Candidate =
              Def.Kind == StmtKind::Assign && Def.Dst &&
              Def.Dst->Kind == ExprKind::Var && Def.Dst->Operands.empty() &&
              (Def.Dst->Var.Kind == MedVar::Reg ||
               Def.Dst->Var.Kind == MedVar::Temp) &&
              Def.Val && Def.Val->Kind == ExprKind::Load && Pure(Def.Val) &&
              Def.Dst->Type && Def.Val->Type &&
              Def.Dst->Type->Size == Def.Val->Type->Size &&
              Counts.Locals.lookup(VK(Def.Dst->Var)).singleUse() &&
              !Entered(Def) && !Entered(Use) && !Def.IsPhiCopy &&
              !Use.IsPhiCopy;
          if (Candidate)
            if (ExprPtr *Slot = Takes(Use, VK(Def.Dst->Var));
                Slot && (*Slot)->Type &&
                (*Slot)->Type->Size == Def.Val->Type->Size) {
              *Slot = Def.Val;
              L.erase(L.begin() + I);
              Changed = true;
              continue;
            }
          ++I;
        }
        for (HighStmt &S : L) {
          Visit(S.Body);
          Visit(S.ElseBody);
          for (auto &C : S.Cases)
            Visit(C.Body);
          Visit(S.DefaultBody);
        }
      };
  Visit(Func.Body);
  return Changed;
}

bool foldCopiesIntoDefinitions(HighFunc &Func) {
  // A handler may read a local whatever statement raised.
  if (Func.StructuredExceptionRegions || Func.UnstructuredExceptionRegions)
    return false;
  const AssignsAndReads Counts = countAssignsAndReads(Func);
  const std::set<va_t> &Targets = Counts.Targets;
  auto Local = [](const ExprPtr &E) {
    return E && E->Kind == ExprKind::Var && E->Operands.empty() && E->Type &&
           (E->Var.Kind == MedVar::Reg || E->Var.Kind == MedVar::Temp);
  };
  // \p S or a statement nested in it reads or writes \p Key.
  std::function<bool(const HighStmt &, const VarKey &)> Mentions =
      [&](const HighStmt &S, const VarKey &Key) {
        bool Found = false;
        auto Scan = [&](const ExprPtr &Root) {
          Found = Found || anyExpr(Root.get(), [&](const HighExpr &E) {
                    if ((E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
                        VK(E.Var) == Key)
                      return true;
                    for (const MedVar &Output : E.IntrinsicOutputs)
                      if (VK(Output) == Key)
                        return true;
                    return false;
                  });
        };
        forEachExpr(S, Scan);
        for (const auto *List : {&S.Body, &S.ElseBody, &S.DefaultBody})
          for (const HighStmt &T : *List)
            Found = Found || Mentions(T, Key);
        for (const auto &C : S.Cases)
          for (const HighStmt &T : C.Body)
            Found = Found || Mentions(T, Key);
        for (const auto &ClauseBody : S.EHClauseBodies)
          for (const HighStmt &T : ClauseBody)
            Found = Found || Mentions(T, Key);
        return Found;
      };
  // A pad can observe a local before a fault or a call returns.
  const bool HasPads = !landingPads(Func).empty();
  // Control may leave \p S other than at its end, or enter it at a label.
  std::function<bool(const HighStmt &)> Leaves = [&](const HighStmt &S) {
    if (HasPads && highStmtMayFault(S))
      return true;
    if (S.Kind == StmtKind::Goto || S.Kind == StmtKind::Return ||
        S.Kind == StmtKind::Break || S.Kind == StmtKind::Continue ||
        S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::CxxTry ||
        S.Kind == StmtKind::ItaniumTry ||
        (S.Addr != 0 && S.Addr != InvalidVA && Targets.count(S.Addr)))
      return true;
    for (const auto *List : {&S.Body, &S.ElseBody, &S.DefaultBody})
      for (const HighStmt &T : *List)
        if (Leaves(T))
          return true;
    for (const auto &C : S.Cases)
      for (const HighStmt &T : C.Body)
        if (Leaves(T))
          return true;
    return false;
  };
  bool Changed = false;
  std::function<void(std::vector<HighStmt> &)> Visit =
      [&](std::vector<HighStmt> &L) {
        for (size_t I = 0; I < L.size(); ++I) {
          HighStmt &Def = L[I];
          if (Def.Kind != StmtKind::Assign || !Local(Def.Dst) || !Def.Val)
            continue;
          const VarKey T = VK(Def.Dst->Var);
          // Only a direct copy can take this definition. Searching to the
          // end for each value consumed by a later expression is quadratic.
          // The rewrite changes destinations and erases copies, so it
          // cannot create a new source that was absent from the scan.
          const auto Uses = Counts.Locals.lookup(T);
          if (!Uses.singleUse() || !Uses.Copied)
            continue;
          // `t = e; S...; x = t;` where S neither touches x nor t, nor
          // leaves nor is entered: x takes e at once, `x = e; S...;`.  e is
          // evaluated where it was; only x's new value comes earlier, and
          // nothing before the copy reads x.
          for (size_t J = I + 1; J < L.size(); ++J) {
            HighStmt &Copy = L[J];
            if (Copy.Kind == StmtKind::Assign && Local(Copy.Dst) && Copy.Val &&
                Copy.Val->Kind == ExprKind::Var && Copy.Val->Operands.empty() &&
                VK(Copy.Val->Var) == T) {
              const VarKey X = VK(Copy.Dst->Var);
              const bool SameType =
                  Copy.Dst->Type->Kind == Def.Dst->Type->Kind &&
                  Copy.Dst->Type->Size == Def.Dst->Type->Size &&
                  Copy.Val->Type && Copy.Val->Type->Size == Def.Dst->Type->Size;
              const bool Entered = Copy.Addr != 0 && Copy.Addr != InvalidVA &&
                                   Targets.count(Copy.Addr);
              // An intervening call can read X through an earlier escape
              // without naming X in the statements between the two writes.
              if (SameType && !Entered && !(X == T) &&
                  !Counts.Locals.lookup(X).AddressTaken &&
                  std::none_of(
                      L.begin() + I + 1, L.begin() + J,
                      [&](const HighStmt &S) { return Mentions(S, X); })) {
                Def.Dst = Copy.Dst;
                L.erase(L.begin() + J);
                Changed = true;
              }
              break;
            }
            if (Mentions(Copy, T) || Leaves(Copy))
              break;
          }
        }
        for (HighStmt &S : L) {
          Visit(S.Body);
          Visit(S.ElseBody);
          for (auto &C : S.Cases)
            Visit(C.Body);
          Visit(S.DefaultBody);
        }
      };
  Visit(Func.Body);
  return Changed;
}

//===----------------------------------------------------------------------===//
// Phase 6: Scope-aware copy propagation (outside loops)
//===----------------------------------------------------------------------===//

// Structuring can share a tail expression between different arms. Unlike a
// function-wide substitution, a local alias is valid only under its own
// reaching definitions. Rebuild just the changed paths, once per scope.
static void rewriteScopedCopies(std::vector<HighStmt> &Body,
                                VarKeyMap<ExprPtr> &Copies, bool Nested) {
  filterStableCopyCandidates(Body, Copies);
  if (Copies.empty())
    return;
  llvm::SmallDenseMap<const HighExpr *, ExprPtr, 8> Rewritten;
  // A null result leaves the original node and its source identity intact.
  const auto Replace = [&](auto &&Self, const ExprPtr &E) -> ExprPtr {
    if (E->Kind == ExprKind::Var) {
      const auto It = Copies.find(VK(E->Var));
      if (It != Copies.end())
        return It->second;
    }
    if (E->Operands.empty() && !E->IndirectTarget)
      return {};
    if (auto [It, Fresh] = Rewritten.try_emplace(E.get()); !Fresh)
      return It->second;
    ExprPtr Changed;
    const auto Clone = [&]() -> HighExpr & {
      if (!Changed)
        Changed = std::make_shared<HighExpr>(*E);
      return *Changed;
    };
    for (size_t I = 0; I < E->Operands.size(); ++I)
      if (E->Operands[I])
        if (auto Operand = Self(Self, E->Operands[I]))
          Clone().Operands[I] = std::move(Operand);
    if (E->IndirectTarget)
      if (auto Target = Self(Self, E->IndirectTarget))
        Clone().IndirectTarget = std::move(Target);
    if (Changed)
      Rewritten[E.get()] = Changed;
    return Changed;
  };
  const auto Rewrite = [&](HighStmt &S) {
    forEachRhsExpr(S, [&](ExprPtr &E) {
      if (auto Value = Replace(Replace, E))
        E = std::move(Value);
    });
  };
  if (Nested)
    walkStmts(Body, Rewrite);
  else
    for (auto &S : Body)
      Rewrite(S);
}

void scopedCopyPropagation(std::vector<HighStmt> &Stmts) {
  std::function<void(std::vector<HighStmt> &, bool)> ScopeCopyProp;
  ScopeCopyProp = [&](std::vector<HighStmt> &Body, bool IsLoopBody) {
    for (auto &S : Body) {
      bool ChildIsLoop =
          (S.Kind == StmtKind::While || S.Kind == StmtKind::DoWhile);
      if (!S.Body.empty())
        ScopeCopyProp(S.Body, ChildIsLoop);
      if (!S.ElseBody.empty())
        ScopeCopyProp(S.ElseBody, false);
      for (auto &C : S.Cases)
        ScopeCopyProp(C.Body, false);
      if (!S.DefaultBody.empty())
        ScopeCopyProp(S.DefaultBody, false);
    }
    // Child scopes have their own candidates. Only the current list's
    // copies after the first statement can require the counts below.
    if (IsLoopBody || Body.size() < 2 ||
        std::none_of(Body.begin() + 1, Body.end(), isVariableCopy))
      return;
    HighVarCounts LocalDefs;
    walkStmts(Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var)
        LocalDefs[VK(S.Dst->Var)]++;
    });
    VarKeyMap<ExprPtr> LocalCopyMap;
    for (size_t I = 1; I < Body.size(); ++I) {
      auto &S = Body[I];
      if (!isVariableCopy(S))
        continue;
      auto DstKey = VK(S.Dst->Var);
      auto SrcKey = VK(S.Val->Var);
      if (LocalDefs.lookup(DstKey) != 1)
        continue;
      if (LocalDefs.lookup(SrcKey) > 1)
        continue;
      LocalCopyMap[DstKey] = S.Val;
    }
    if (LocalCopyMap.empty())
      return;
    resolveCopyChains(LocalCopyMap);
    rewriteScopedCopies(Body, LocalCopyMap, /*Nested=*/true);
  };
  ScopeCopyProp(Stmts, false);
}

//===----------------------------------------------------------------------===//
// Phase 11: Eliminate register alias copies
//===----------------------------------------------------------------------===//

void eliminateRegAliasCopies(HighFunc &Func) {
  auto IsRegAliasCopy = [](const HighStmt &S) -> bool {
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return false;
    if (S.Dst->Kind != ExprKind::Var || S.Dst->Var.Kind != MedVar::Reg)
      return false;
    if (S.Val->Kind == ExprKind::Var && S.Val->Var.Kind == MedVar::Reg &&
        S.Val->Var.RegOff == S.Dst->Var.RegOff)
      return true;
    if (S.Val->Kind == ExprKind::UnaryOp &&
        (S.Val->Op == NdOp::INT_ZEXT || S.Val->Op == NdOp::INT_SEXT) &&
        !S.Val->Operands.empty() && S.Val->Operands[0]->Kind == ExprKind::Var &&
        S.Val->Operands[0]->Var.Kind == MedVar::Reg &&
        S.Val->Operands[0]->Var.RegOff == S.Dst->Var.RegOff)
      return true;
    if (S.Val->Kind == ExprKind::UnaryOp &&
        (S.Val->Op == NdOp::INT_ZEXT || S.Val->Op == NdOp::INT_SEXT) &&
        !S.Val->Operands.empty() && S.Val->Operands[0]->Kind == ExprKind::Const)
      return false;
    return false;
  };
  if (std::none_of(Func.Body.begin(), Func.Body.end(), IsRegAliasCopy))
    return;
  HighVarCounts AllDefs;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var)
      AllDefs[VK(S.Dst->Var)]++;
  });
  VarKeyMap<ExprPtr> RegAliasMap;
  for (auto &S : Func.Body) {
    if (!IsRegAliasCopy(S))
      continue;
    auto DstKey = VK(S.Dst->Var);
    if (AllDefs.lookup(DstKey) > 1)
      continue;
    ExprPtr Src;
    if (S.Val->Kind == ExprKind::Var)
      Src = S.Val;
    else if (S.Val->Kind == ExprKind::UnaryOp && !S.Val->Operands.empty())
      Src = S.Val;
    if (Src && Src->Kind == ExprKind::Var && AllDefs.lookup(VK(Src->Var)) > 1)
      continue;
    if (Src)
      RegAliasMap[DstKey] = Src;
  }
  if (!RegAliasMap.empty()) {
    resolveCopyChains(RegAliasMap);
    rewriteRhsVars(Func.Body, RegAliasMap);
  }
}

//===----------------------------------------------------------------------===//
// Phase 12: Loop-internal alias elimination
//===----------------------------------------------------------------------===//

void eliminateLoopAliases(std::vector<HighStmt> &Stmts) {
  for (auto &S : Stmts) {
    if (S.Kind == StmtKind::While || S.Kind == StmtKind::DoWhile) {
      VarKeyMap<size_t> DefPos;
      for (size_t I = 0; I < S.Body.size(); ++I) {
        auto &BodyStmt = S.Body[I];
        if (BodyStmt.Kind == StmtKind::Assign && BodyStmt.Dst &&
            BodyStmt.Dst->Kind == ExprKind::Var) {
          auto DstKey = VK(BodyStmt.Dst->Var);
          if (DefPos.find(DstKey) == DefPos.end())
            DefPos[DstKey] = I;
        }
      }
      VarKeyMap<size_t> FirstUse;
      HighExprSet UseSeen;
      for (size_t I = 0; I < S.Body.size(); ++I) {
        auto &BodyStmt = S.Body[I];
        VarKeySet UsedVars;
        UseSeen.clear();
        std::function<void(const ExprPtr &)> CollectUsed;
        CollectUsed = [&](const ExprPtr &E) {
          if (!E || !UseSeen.insert(E.get()).second)
            return;
          if (E->Kind == ExprKind::Var)
            UsedVars.insert(VK(E->Var));
          E->forEachChildExpr(CollectUsed);
        };
        forEachRhsExpr(BodyStmt, CollectUsed);
        for (auto &Used : UsedVars)
          if (FirstUse.find(Used) == FirstUse.end())
            FirstUse[Used] = I;
      }
      VarKeyMap<ExprPtr> SafeAliases;
      for (size_t I = 0; I < S.Body.size(); ++I) {
        auto &BodyStmt = S.Body[I];
        if (BodyStmt.Kind != StmtKind::Assign || !BodyStmt.Dst || !BodyStmt.Val)
          continue;
        if (BodyStmt.Dst->Kind != ExprKind::Var ||
            BodyStmt.Dst->Var.Kind != MedVar::Reg)
          continue;
        auto DstKey = VK(BodyStmt.Dst->Var);
        auto FirstUseIt = FirstUse.find(DstKey);
        if (FirstUseIt != FirstUse.end() && FirstUseIt->second < I)
          continue;
        ExprPtr Src;
        if (BodyStmt.Val->Kind == ExprKind::Var &&
            BodyStmt.Val->Var.Kind == MedVar::Reg &&
            BodyStmt.Val->Var.RegOff == BodyStmt.Dst->Var.RegOff)
          Src = BodyStmt.Val;
        else if (BodyStmt.Val->Kind == ExprKind::UnaryOp &&
                 (BodyStmt.Val->Op == NdOp::INT_ZEXT ||
                  BodyStmt.Val->Op == NdOp::INT_SEXT) &&
                 !BodyStmt.Val->Operands.empty() &&
                 BodyStmt.Val->Operands[0]->Kind == ExprKind::Var &&
                 BodyStmt.Val->Operands[0]->Var.Kind == MedVar::Reg &&
                 BodyStmt.Val->Operands[0]->Var.RegOff ==
                     BodyStmt.Dst->Var.RegOff)
          Src = BodyStmt.Val;
        if (Src)
          SafeAliases[DstKey] = Src;
      }
      rewriteScopedCopies(S.Body, SafeAliases, /*Nested=*/false);
    }
    eliminateLoopAliases(S.Body);
    eliminateLoopAliases(S.ElseBody);
    for (auto &C : S.Cases)
      eliminateLoopAliases(C.Body);
    eliminateLoopAliases(S.DefaultBody);
  }
}

} // namespace neverd
