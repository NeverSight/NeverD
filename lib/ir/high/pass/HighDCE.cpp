//===- HighDCE.cpp - Dead code elimination for HighIR ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Multi-phase dead code elimination for HighIR: cycle breaking,
/// unreachable code removal, iterative liveness-based DCE, and variable
/// renaming.
///
/// Related files:
///   HighCopyProp.cpp       — copy propagation and alias resolution
///   HighDeadStoreElim.cpp  — consecutive / redundant stack store elimination
///   HighDCEDetail.h        — shared declarations
///
//===----------------------------------------------------------------------===//

#include "HighDCEDetail.h"
#include "HighFrameAddress.h"
#include "HighRuntimeEntries.h"
#include "HighSemanticSimplifier.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighExprVisits.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/IntrinsicValueEffects.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <optional>
#include <unordered_set>
#include <vector>

#define DEBUG_TYPE "neverd-high-dce"

namespace neverd {

static bool isLocalExpr(const HighExpr &E) {
  return E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi;
}

//===----------------------------------------------------------------------===//
// Expression cycle detection and breaking
//===----------------------------------------------------------------------===//

// The active path and worklist drain after each root. Keep their storage for
// the next statement. A leaf cannot close a cycle or contain a back edge.
static bool breakStmtCycles(std::vector<HighStmt> &Stmts) {
  struct Frame {
    HighExpr *Expr;
    size_t NextOperand = 0;
  };
  llvm::SmallVector<Frame> Work;
  HighExprSet Path, Safe;
  bool Broken = false;
  const auto enter = [&](ExprPtr &Slot) {
    HighExpr *Expr = Slot.get();
    if (!Expr || (Expr->Operands.empty() && !Expr->IndirectTarget) ||
        Safe.count(Expr))
      return;
    if (!Path.insert(Expr).second) {
      Slot = HighExpr::makeConst(0, 8);
      Broken = true;
      return;
    }
    Work.push_back({Expr});
  };
  walkStmts(Stmts, [&](HighStmt &S) {
    forEachExpr(S, [&](ExprPtr &Root) {
      enter(Root);
      while (!Work.empty()) {
        Frame &Current = Work.back();
        HighExpr *Expr = Current.Expr;
        if (Current.NextOperand < Expr->Operands.size()) {
          enter(Expr->Operands[Current.NextOperand++]);
        } else if (Current.NextOperand == Expr->Operands.size() &&
                   Expr->IndirectTarget) {
          ++Current.NextOperand;
          enter(Expr->IndirectTarget);
        } else {
          Path.erase(Expr);
          Safe.insert(Expr);
          Work.pop_back();
        }
      }
    });
  });
  return Broken;
}

//===----------------------------------------------------------------------===//
// Shared DCE utilities
//===----------------------------------------------------------------------===//

static bool isLocalValueAssignment(const HighStmt &S) {
  return S.Kind == StmtKind::Assign && S.Dst && S.Val && isLocalExpr(*S.Dst);
}

static bool assignmentCanBeRemoved(const HighStmt &S) {
  return isLocalValueAssignment(S) && S.Body.empty() && S.ElseBody.empty() &&
         S.Cases.empty() && S.DefaultBody.empty() && S.EHClauseBodies.empty();
}

// One deletion loop only erases/moves statements. Its expressions are
// immutable, so classify shared RHS nodes once instead of walking their DAG at
// every use and again when deleting an assignment. Propagating effects through
// reverse edges also handles cycles without giving an unfinished traversal a
// pure result.
namespace {
/// Reads of this function's own frame. Those bytes exist for as long as it
/// runs, so reading them cannot fault, and the unused reload of a saved
/// register must not keep that register's save alive. Other reads stay
/// observable.
class PrivateFrameReads {
  const HighFunc *Func;
  Arch Architecture = Arch::Unknown;
  VarKeyMap<int64_t> Offsets;
  size_t Budget = ::neverd::limits::ir::
      kHighDeadStoreElimElimUnreadPrivateFrameStoresBudget;
  bool Indexed = false;

  std::optional<int64_t> offset(const ExprPtr &E) {
    const auto Known = [&](const MedVar &V,
                           unsigned) -> std::optional<int64_t> {
      const auto It = Offsets.find(VK(V));
      return It == Offsets.end() ? std::nullopt
                                 : std::optional<int64_t>(It->second);
    };
    return high_detail::frameAddressOffsetFrom(E, *Func, Architecture, Budget,
                                               0, Known);
  }

  // A temporary carries no target, and a function's locals can all be
  // temporaries: the first register any expression names gives the target.
  void findArchitecture() {
    HighExprSet Seen;
    llvm::SmallVector<const ExprPtr *> Pending;
    walkStmts(Func->Body, [&](const HighStmt &S) {
      if (Architecture != Arch::Unknown)
        return;
      forEachExpr(S, [&](const ExprPtr &Root) {
        if (Architecture != Arch::Unknown)
          return;
        Pending.push_back(&Root);
        while (!Pending.empty()) {
          const ExprPtr &E = *Pending.pop_back_val();
          if (!firstVisitThroughOwner(E, Seen))
            continue;
          if (E->Kind == ExprKind::Var && E->Var.TheArch != Arch::Unknown) {
            Architecture = E->Var.TheArch;
            return;
          }
          E->forEachChildExpr(
              [&](const ExprPtr &Child) { Pending.push_back(&Child); });
        }
      });
    });
  }

  // Stack adjustments form long chains of single definitions, so resolve them
  // once in statement order instead of walking the chain from every read.
  void index() {
    Indexed = true;
    findArchitecture();
    if (Architecture == Arch::Unknown)
      return;
    VarKeyMap<unsigned> Definitions;
    walkStmts(Func->Body, [&](const HighStmt &S) {
      const HighExpr *Call =
          S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
      if (Call && Call->Kind == ExprKind::Call)
        for (const MedVar &Output : Call->IntrinsicOutputs)
          ++Definitions[VK(Output)];
      if (S.Kind != StmtKind::Assign || !S.Dst || !isLocalExpr(*S.Dst))
        return;
      ++Definitions[VK(S.Dst->Var)];
    });
    walkStmts(Func->Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
          S.Dst->Kind != ExprKind::Var || Definitions[VK(S.Dst->Var)] != 1)
        return;
      if (const auto At = offset(S.Val))
        Offsets.emplace(VK(S.Dst->Var), *At);
    });
  }

public:
  explicit PrivateFrameReads(const HighFunc *Func) : Func(Func) {}

  bool contains(const HighExpr &Load) {
    if (!Func || Func->FrameSize <= 0 || !Load.Type || !Load.Type->Size ||
        Load.Operands.size() != 1)
      return false;
    if (!Indexed)
      index();
    if (Architecture == Arch::Unknown)
      return false;
    const auto At = offset(Load.Operands[0]);
    return At && *At >= -Func->FrameSize &&
           *At + int64_t(Load.Type->Size) <= Func->FrameHeadroom;
  }
};

class AssignmentEffects {
  // A plain value has no children to propagate effects from. Do not
  // allocate reverse edges for operands with a known empty effect.
  static bool plainValue(const HighExpr &E) {
    return (E.Kind == ExprKind::Const || E.Kind == ExprKind::Var ||
            E.Kind == ExprKind::Undef) &&
           E.Operands.empty() && !E.IndirectTarget &&
           E.MemoryOrdering == NdMemoryOrdering::None &&
           E.MemoryAddressSpace == NdMemoryAddressSpace::Default;
  }

  struct Node {
    const HighExpr *Expr;
    llvm::SmallVector<size_t, 2> Parents;
    bool Observable = false;
  };
  llvm::DenseMap<const HighExpr *, size_t> Indices;
  std::vector<Node> Nodes;
  bool HasAssignments = false;

  size_t intern(const HighExpr *Expr) {
    auto [It, Inserted] = Indices.try_emplace(Expr, Nodes.size());
    if (Inserted)
      Nodes.push_back({Expr, {}, false});
    return It->second;
  }

public:
  explicit AssignmentEffects(const std::vector<HighStmt> &Stmts,
                             const HighFunc *Func = nullptr) {
    PrivateFrameReads FrameReads(Func);
    walkStmts(Stmts, [&](const HighStmt &S) {
      HasAssignments |= S.Kind == StmtKind::Assign;
      // Deleting the last child can make a parent assignment removable in a
      // later iteration. Its RHS is immutable too and needs a classification.
      if (isLocalValueAssignment(S) && !plainValue(*S.Val))
        intern(S.Val.get());
    });
    std::vector<size_t> Work;
    for (size_t I = 0; I < Nodes.size(); ++I) {
      const HighExpr *E = Nodes[I].Expr;
      const bool DiscardableRead =
          E->Kind == ExprKind::Call && E->Type &&
          E->Type->Kind == NdTypeKind::Int && E->Operands.empty() &&
          E->IntrinsicOutputs.empty() && !E->IndirectTarget &&
          !E->IsIndirectCall &&
          intrinsicHasDiscardableStateRead(E->IntrinsicId, 1, E->Type->Size);
      if ((E->Kind == ExprKind::Call && !DiscardableRead) ||
          (E->Kind == ExprKind::Load && !FrameReads.contains(*E)) ||
          E->Kind == ExprKind::Store ||
          E->MemoryOrdering != NdMemoryOrdering::None ||
          E->MemoryAddressSpace != NdMemoryAddressSpace::Default) {
        Nodes[I].Observable = true;
        Work.push_back(I);
        // This node already makes every parent observable. Its children cannot
        // change that answer; classify them only if another assignment or
        // non-observable parent needs their own answer. Liveness still follows
        // all children of every retained assignment below.
        continue;
      }
      E->forEachChildExpr([&](const ExprPtr &Child) {
        if (Child && !plainValue(*Child)) {
          const size_t Index = intern(Child.get());
          Nodes[Index].Parents.push_back(I);
        }
      });
    }
    for (size_t I = 0; I < Work.size(); ++I)
      for (size_t Parent : Nodes[Work[I]].Parents)
        if (!Nodes[Parent].Observable) {
          Nodes[Parent].Observable = true;
          Work.push_back(Parent);
        }
  }

  bool hasAssignments() const { return HasAssignments; }

  bool removable(const HighStmt &S) const {
    if (!assignmentCanBeRemoved(S))
      return false;
    if (plainValue(*S.Val))
      return true;
    const auto It = Indices.find(S.Val.get());
    return It != Indices.end() && !Nodes[It->second].Observable;
  }
};
} // namespace

using LiveKeys = llvm::SmallDenseSet<DenseVarKey, 16>;

static void collectLiveRefs(const std::vector<HighStmt> &Stmts, LiveKeys &Live,
                            const AssignmentEffects &Effects,
                            const MedVar *SourceCapture = nullptr) {
  // Swift's logical error slot is captured at entry even if the machine body
  // overwrites its register on every path. The current projection proof owns
  // this value; deleting it must not invalidate an otherwise complete entry.
  if (SourceCapture)
    Live.insert(VK(*SourceCapture));
  // Keep definition-to-expression edges instead of expanding every definition
  // into a separate set of all the variables below its RHS. Reachability on
  // this combined variable/expression graph visits a shared live node once.
  // A scalar SSA name usually has one definition. Joined PHI copies retain
  // all their incoming definitions, including repeated expression roots.
  llvm::SmallDenseMap<DenseVarKey, llvm::SmallVector<const ExprPtr *, 1>, 8>
      Definitions;
  llvm::SmallVector<const ExprPtr *, 16> Expressions;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (Effects.removable(S)) {
      // PHI edge copies may define the same local on several paths. Union all
      // dependencies instead of selecting a traversal-dependent definition.
      Definitions[VK(S.Dst->Var)].push_back(&S.Val);
    } else {
      // Calls, memory effects and control-flow expressions are observable
      // roots. A variable referenced only by other dead assignments is not.
      forEachExpr(S, [&](const ExprPtr &E) { Expressions.push_back(&E); });
    }
  });
  auto FollowDefinitions = [&](DenseVarKey Key) {
    if (auto It = Definitions.find(Key); It != Definitions.end())
      Expressions.insert(Expressions.end(), It->second.begin(),
                         It->second.end());
  };
  for (DenseVarKey Key : Live)
    FollowDefinitions(Key);
  HighExprSet Seen;
  while (!Expressions.empty()) {
    const ExprPtr &E = *Expressions.back();
    Expressions.pop_back();
    if (!firstVisitThroughOwner(E, Seen))
      continue;
    if (isLocalExpr(*E) && Live.insert(VK(E->Var)).second)
      FollowDefinitions(VK(E->Var));
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Expressions.push_back(&Child); });
  }
}

static bool isDeadAssign(const HighStmt &S, const LiveKeys &Refs,
                         const AssignmentEffects &Effects) {
  return Effects.removable(S) && Refs.count(VK(S.Dst->Var)) == 0;
}

static bool isSelfAssign(const HighStmt &S) {
  if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
    return false;
  if (!isLocalExpr(*S.Dst) || !isLocalExpr(*S.Val))
    return false;
  return VK(S.Dst->Var) == VK(S.Val->Var);
}

/// The two address evaluations must agree even after the load defines Key.
/// Count expanded visits as structuralEq below compares a tree, including
/// both occurrences of a shared operand.
static bool repeatableAddress(const HighExpr &E, const VarKey &Key,
                              unsigned Depth, size_t &Remaining) {
  if (!Remaining || Depth > ::neverd::limits::ir::kMaxHighDCEReadDepth ||
      E.Kind == ExprKind::Undef || E.Kind == ExprKind::Phi ||
      E.IndirectTarget ||
      (E.Kind == ExprKind::Var &&
       (E.Var.Kind == MedVar::Unspecified || VK(E.Var) == Key)))
    return false;
  --Remaining;
  for (const auto &Child : E.Operands)
    if (!Child || !repeatableAddress(*Child, Key, Depth + 1, Remaining))
      return false;
  return true;
}

/// Whether \p Store writes back, unchanged, the bytes \p Load, the statement
/// before it, read from the same address: `t = *(A); *(A) = t;`, as a stack
/// probe (`or [rsp], 0`) lifts. Preserve atomic and non-default memory
/// accesses, and any write that tests whether the page is writable.
static bool restoresLoadedBytes(const HighStmt &Load, const HighStmt &Store) {
  if (Load.Kind != StmtKind::Assign || !Load.Dst || !Load.Val ||
      !isLocalExpr(*Load.Dst) || !Load.Dst->Type || Store.ObservedStore ||
      Store.MemoryOrdering != NdMemoryOrdering::None ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const HighExpr &Read = *Load.Val;
  if (Read.Kind != ExprKind::Load || Read.Operands.size() != 1 ||
      !Read.Operands[0] || !Read.Type ||
      Read.Type->Size != Load.Dst->Type->Size ||
      Read.MemoryOrdering != NdMemoryOrdering::None ||
      Read.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  // A memory assignment names the destination as a load of that cell.
  const bool Assignment = Store.Kind == StmtKind::Assign;
  if (Assignment) {
    if (!Store.Dst || Store.Dst->Kind != ExprKind::Load ||
        Store.Dst->Operands.size() != 1 ||
        Store.Dst->MemoryOrdering != NdMemoryOrdering::None ||
        Store.Dst->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
  } else if (Store.Kind != StmtKind::Store) {
    return false;
  }

  const ExprPtr &Address =
      Assignment ? Store.Dst->Operands.front() : Store.StoreAddr;
  const ExprPtr &Value = Assignment ? Store.Val : Store.StoreVal;
  const ExprPtr &Written = Assignment ? Store.Dst : Store.StoreVal;
  const VarKey Loaded = VK(Load.Dst->Var);
  if (!Address || !Value || !Value->Type || !Written || !Written->Type ||
      !Read.Type->Size || Written->Type->Size != Read.Type->Size ||
      Value->Type->Size != Read.Type->Size || !isLocalExpr(*Value) ||
      VK(Value->Var) != Loaded)
    return false;
  const auto Stable = [&](const ExprPtr &E) {
    size_t Remaining = ::neverd::limits::ir::kHighDCEStoreBackAddressVisits;
    return repeatableAddress(*E, Loaded, 0, Remaining) &&
           !containsNonMovableEffect(E);
  };
  const auto &From = Read.Operands.front();
  return Stable(From) &&
         (From == Address || (Stable(Address) && From->structuralEq(*Address)));
}

static std::unordered_set<va_t>
referencedStatementEntries(const std::vector<HighStmt> &Stmts) {
  std::unordered_set<va_t> Entries;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto && S.GotoTarget != 0 &&
        S.GotoTarget != InvalidVA)
      Entries.insert(S.GotoTarget);
    // An __except arm with an empty body is printed as a goto to its
    // handler, which the exception dispatcher enters.
    for (const HighEHClause &Clause : S.EHClauses)
      if (Clause.Kind == HighEHClauseKind::SEHExcept && Clause.HandlerVA != 0 &&
          Clause.HandlerVA != InvalidVA)
        Entries.insert(Clause.HandlerVA);
    for (const HighEHClause &Clause : S.EHClauses)
      Entries.insert(Clause.ContinuationVAs.begin(),
                     Clause.ContinuationVAs.end());
  });
  return Entries;
}

/// The addresses in \p Func that a jump or the exception runtime enters.
static std::unordered_set<va_t> statementEntries(const HighFunc &Func) {
  std::unordered_set<va_t> Entries = referencedStatementEntries(Func.Body);
  const std::set<va_t> Runtime = runtimeEntries(Func);
  Entries.insert(Runtime.begin(), Runtime.end());
  return Entries;
}

static bool eliminateDeadAssigns(std::vector<HighStmt> &Stmts,
                                 const LiveKeys &Refs,
                                 const std::unordered_set<va_t> &Entries,
                                 const AssignmentEffects &Effects) {
  // A jump or exception dispatch directly to the write can bypass the
  // load. In that case the local can hold a different value on entry.
  // Compact in place so a run of redundant stores compares against the
  // last surviving load without shifting the suffix after every store.
  size_t Kept = 0;
  for (auto &S : Stmts) {
    if (Kept && restoresLoadedBytes(Stmts[Kept - 1], S) &&
        (S.Addr == Stmts[Kept - 1].Addr || !Entries.count(S.Addr)))
      continue;
    if (&S != &Stmts[Kept])
      Stmts[Kept] = std::move(S);
    ++Kept;
  }
  bool Changed = Kept != Stmts.size();
  Stmts.resize(Kept);
  if (!Entries.empty()) {
    for (size_t I = 0; I < Stmts.size();) {
      const size_t First = I++;
      const va_t Entry = Stmts[First].Addr;
      while (I < Stmts.size() && Stmts[I].Addr == Entry)
        ++I;
      if (!Entries.count(Entry))
        continue;
      bool AllDead = true;
      for (size_t J = First; J < I; ++J)
        AllDead &=
            isSelfAssign(Stmts[J]) || isDeadAssign(Stmts[J], Refs, Effects);
      if (!AllDead)
        continue;
      // A dead value does not make its branch entry dead. Keep that exact
      // position as an empty statement block while discarding the expression.
      // Several consecutive assignments can come from one instruction: keep
      // only one entry, and let any surviving statement own its original label.
      // Nops are removed by a later pass; an empty block also emits a valid
      // statement when the label is the last entry in its containing body.
      auto &S = Stmts[First];
      S = HighStmt{};
      S.Kind = StmtKind::Block;
      S.Addr = Entry;
      Changed = true;
    }
  }
  Stmts.erase(std::remove_if(Stmts.begin(), Stmts.end(),
                             [&](const HighStmt &S) {
                               if (isSelfAssign(S)) {
                                 Changed = true;
                                 return true;
                               }
                               if (isDeadAssign(S, Refs, Effects)) {
                                 Changed = true;
                                 return true;
                               }
                               return false;
                             }),
              Stmts.end());
  for (auto &S : Stmts) {
    if (!S.Body.empty() && eliminateDeadAssigns(S.Body, Refs, Entries, Effects))
      Changed = true;
    if (!S.ElseBody.empty() &&
        eliminateDeadAssigns(S.ElseBody, Refs, Entries, Effects))
      Changed = true;
    for (auto &C : S.Cases)
      if (eliminateDeadAssigns(C.Body, Refs, Entries, Effects))
        Changed = true;
    if (!S.DefaultBody.empty() &&
        eliminateDeadAssigns(S.DefaultBody, Refs, Entries, Effects))
      Changed = true;
    for (auto &Clause : S.EHClauseBodies)
      if (eliminateDeadAssigns(Clause, Refs, Entries, Effects))
        Changed = true;
  }
  return Changed;
}

//===----------------------------------------------------------------------===//
// Phase 0: Remove unreachable code after terminators
//===----------------------------------------------------------------------===//

// A jump to the original test enters the while even when recovery
// gave its enclosing statement a different address.
template <typename Predicate>
static bool hasStatementEntry(const HighStmt &S, Predicate Matches) {
  return Matches(S.Addr) ||
         (S.Kind == StmtKind::While && Matches(S.LoopHeaderAddr));
}

static bool removeUnreachableCode(std::vector<HighStmt> &Stmts,
                                  const std::unordered_set<va_t> &Entries) {
  auto Entered = [&](const HighStmt &S) {
    return hasStatementEntry(S, [&](va_t Addr) { return Entries.count(Addr); });
  };
  bool HasEntries = false;
  bool FallsThrough = true;
  size_t Kept = 0;
  for (size_t I = 0; I < Stmts.size(); ++I) {
    auto &S = Stmts[I];
    bool HasEntry = Entered(S);
    HasEntry |= removeUnreachableCode(S.Body, Entries);
    HasEntry |= removeUnreachableCode(S.ElseBody, Entries);
    for (auto &C : S.Cases)
      HasEntry |= removeUnreachableCode(C.Body, Entries);
    HasEntry |= removeUnreachableCode(S.DefaultBody, Entries);
    // Exception bodies retain their existing cleanup policy, but an entry
    // inside one still makes the containing statement reachable.
    for (const auto &Clause : S.EHClauseBodies)
      walkStmts(Clause,
                [&](const HighStmt &Nested) { HasEntry |= Entered(Nested); });
    HasEntries |= HasEntry;

    // A terminator ends fallthrough, not incoming branches. Resume at the
    // next referenced entry, including an entry nested in a statement tree.
    if (!FallsThrough && !HasEntry)
      continue;
    FallsThrough = S.Kind != StmtKind::Return && S.Kind != StmtKind::Break &&
                   S.Kind != StmtKind::Continue && S.Kind != StmtKind::Goto &&
                   !switchAlwaysReturns(S) && !isEndlessLoop(S);
    if ((S.Kind == StmtKind::Call && isTerminatingHighCall(S.CallExpr)) ||
        ((S.Kind == StmtKind::Assign || S.Kind == StmtKind::ExprStmt) &&
         isTerminatingHighCall(S.Val)))
      FallsThrough = false;
    if (Kept != I)
      Stmts[Kept] = std::move(S);
    ++Kept;
  }
  Stmts.resize(Kept);
  return HasEntries;
}

// Folding a branch can leave a structured region after an unconditional
// jump. A backedge wholly inside that region cannot enter it. Conversely,
// one branch from a sibling into *any* nested statement keeps the whole
// region. Work only on the outer sequence: no implicit switch fallthrough
// or loop entry, and no dispatcher roots.
static void removeClosedBranches(std::vector<HighStmt> &Stmts) {
  const auto Candidate = [&](size_t I) {
    return I && Stmts[I - 1].Kind == StmtKind::Goto &&
           (Stmts[I].Kind == StmtKind::If || Stmts[I].Kind == StmtKind::IfElse);
  };
  size_t First = 1;
  while (First < Stmts.size() && !Candidate(First))
    ++First;
  if (First >= Stmts.size())
    return;

  llvm::DenseMap<va_t, const HighStmt *> Owner;
  for (auto &Root : Stmts) {
    bool OtherEntry = false;
    walkStmt(Root, [&](const HighStmt &S) {
      if (!S.EHClauses.empty() || !S.CxxContinuationReturnTargets.empty() ||
          S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::CxxTry)
        OtherEntry = true;
      if (S.Kind != StmtKind::Goto)
        return;
      if (!S.GotoTarget || S.GotoTarget == InvalidVA) {
        OtherEntry = true;
        return;
      }
      auto [It, New] = Owner.try_emplace(S.GotoTarget, &Root);
      if (!New && It->second != &Root)
        It->second = nullptr;
    });
    if (OtherEntry)
      return;
  }
  // Do not move any root while the index borrows its identity.
  llvm::SmallVector<size_t, 2> Closed;
  for (size_t I = First; I < Stmts.size(); ++I) {
    if (!Candidate(I))
      continue;
    auto &Root = Stmts[I];
    bool External = false;
    walkStmt(Root, [&](const HighStmt &S) {
      External |= hasStatementEntry(S, [&](va_t Addr) {
        auto It = Owner.find(Addr);
        return It != Owner.end() && It->second != &Root;
      });
    });
    if (!External)
      Closed.push_back(I);
  }
  if (!Closed.empty()) {
    auto Next = Closed.begin();
    size_t Kept = Closed.front();
    for (size_t I = Kept; I < Stmts.size(); ++I)
      if (Next != Closed.end() && I == *Next)
        ++Next;
      else
        Stmts[Kept++] = std::move(Stmts[I]);
    Stmts.resize(Kept);
  }
}

void removeUnreachableCode(std::vector<HighStmt> &Stmts) {
  const auto Entries = referencedStatementEntries(Stmts);
  removeUnreachableCode(Stmts, Entries);
  removeClosedBranches(Stmts);
}

//===----------------------------------------------------------------------===//
// Pre-DCE: Quick dead assignment elimination pass
//===----------------------------------------------------------------------===//

static void preDCE(std::vector<HighStmt> &Stmts,
                   const std::unordered_set<va_t> &Entries,
                   const MedVar *SourceCapture = nullptr,
                   const HighFunc *Func = nullptr) {
  size_t Before = Stmts.size();
  const AssignmentEffects Effects(Stmts, Func);
  if (!Effects.hasAssignments())
    return;
  for (int PreIter = 0;
       PreIter < ::neverd::limits::ir::kHighDCEPreDCEPreIterLimit; ++PreIter) {
    LiveKeys Refs;
    collectLiveRefs(Stmts, Refs, Effects, SourceCapture);
    if (!eliminateDeadAssigns(Stmts, Refs, Entries, Effects))
      break;
  }
  if (Stmts.size() < Before)
    LLVM_DEBUG(llvm::dbgs() << "    pre-dce: " << Before << " -> "
                            << Stmts.size() << " stmts\n");
}

void eliminateUnusedValues(std::vector<HighStmt> &Stmts) {
  coalesceBranchEntryStatements(Stmts);
  preDCE(Stmts, referencedStatementEntries(Stmts));
}

void eliminateUnusedValues(HighFunc &Func) {
  coalesceBranchEntryStatements(Func.Body);
  preDCE(Func.Body, statementEntries(Func),
         Func.SwiftErrorEntry ? &Func.SwiftErrorEntry->Input : nullptr, &Func);
}

//===----------------------------------------------------------------------===//
// Phase 7: Eliminate gotos that jump to the next while-loop header
//===----------------------------------------------------------------------===//

/// Whether falling into \p Loop is what a jump to \p Target does. At the
/// header, both evaluate the test; a jump to the body's first statement
/// skips it, which only an always-true loop does anyway.
static bool entersLoopAsFallthrough(const HighStmt &Loop, va_t Target) {
  if (Loop.LoopHeaderAddr == Target)
    return true;
  return !Loop.Body.empty() && Loop.Body[0].Addr == Target && Loop.Cond &&
         Loop.Cond->Kind == ExprKind::Const && Loop.Cond->ConstVal != 0;
}

void eliminateGotoToLoop(std::vector<HighStmt> &Stmts) {
  // Drops the jump at \p Index of \p Body.  One that another jump enters
  // leaves an empty block behind, so the label keeps its place.
  std::optional<std::unordered_set<va_t>> Entries;
  const auto DropJump = [&](std::vector<HighStmt> &Body, size_t Index) {
    const va_t Addr = Body[Index].Addr;
    if (Addr != 0 && Addr != InvalidVA) {
      if (!Entries)
        Entries = referencedStatementEntries(Stmts);
      if (Entries->count(Addr)) {
        Body[Index] = HighStmt{};
        Body[Index].Kind = StmtKind::Block;
        Body[Index].Addr = Addr;
        return;
      }
    }
    Body.erase(Body.begin() + static_cast<long>(Index));
  };
  const auto FallsInto = [](const HighStmt &Jump, const HighStmt &Loop) {
    return Jump.Kind == StmtKind::Goto && Jump.GotoTarget != 0 &&
           Jump.GotoTarget != InvalidVA &&
           entersLoopAsFallthrough(Loop, Jump.GotoTarget);
  };
  for (size_t I = 0; I + 1 < Stmts.size(); ++I)
    if (Stmts[I + 1].Kind == StmtKind::While &&
        FallsInto(Stmts[I], Stmts[I + 1]))
      DropJump(Stmts, I);
  for (size_t I = 0; I + 1 < Stmts.size(); ++I) {
    if (Stmts[I + 1].Kind != StmtKind::While)
      continue;
    const HighStmt &Loop = Stmts[I + 1];
    auto StripBodyGoto = [&](std::vector<HighStmt> &Body) {
      if (!Body.empty() && FallsInto(Body.back(), Loop))
        DropJump(Body, Body.size() - 1);
    };
    if (Stmts[I].Kind == StmtKind::If || Stmts[I].Kind == StmtKind::IfElse) {
      StripBodyGoto(Stmts[I].Body);
      StripBodyGoto(Stmts[I].ElseBody);
    }
  }
}

//===----------------------------------------------------------------------===//
// Phase 8b: Eliminate dead constant conditions
//===----------------------------------------------------------------------===//

static bool followingHasObservableWork(const std::vector<HighStmt> &Stmts,
                                       size_t After) {
  const size_t Begin = After + 1;
  for (size_t K = Begin;
       K < Stmts.size() &&
       K - Begin <=
           ::neverd::limits::ir::kHighDCEFollowingHasObservableWorkKBeginLimit;
       ++K) {
    const HighStmt &S = Stmts[K];
    if (S.Kind == StmtKind::Store || S.Kind == StmtKind::If ||
        S.Kind == StmtKind::IfElse || S.Kind == StmtKind::CxxTry ||
        S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::While ||
        S.Kind == StmtKind::Goto || S.Kind == StmtKind::Return)
      break;
    if (S.Kind == StmtKind::Call)
      return true;
    if (S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Call)
      return true;
  }
  return false;
}

/// Whether a goto enters one of \p Stmts or a statement nested in them.
static bool entersAny(const std::vector<HighStmt> &Stmts,
                      const std::unordered_set<va_t> &Entries) {
  for (const HighStmt &S : Stmts) {
    if (S.Addr && S.Addr != InvalidVA && Entries.count(S.Addr))
      return true;
    if (entersAny(S.Body, Entries) || entersAny(S.ElseBody, Entries) ||
        entersAny(S.DefaultBody, Entries))
      return true;
    for (const auto &C : S.Cases)
      if (entersAny(C.Body, Entries))
        return true;
    for (const auto &Clause : S.EHClauseBodies)
      if (entersAny(Clause, Entries))
        return true;
  }
  return false;
}

/// The value a test's condition always has: an integer constant, possibly
/// under `!`. A cast could truncate a nonzero constant to zero, and C reads
/// the floating constant -0.0 as false; neither is known here.
static std::optional<bool> knownCondition(const HighExpr *E) {
  bool Negated = false;
  while (E && E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
         !E->Operands.empty()) {
    E = E->Operands[0].get();
    Negated = !Negated;
  }
  if (!E || E->Kind != ExprKind::Const ||
      (E->Type && E->Type->Kind == NdTypeKind::Float))
    return std::nullopt;
  return (E->ConstVal != 0) != Negated;
}

static void eliminateDeadConditions(std::vector<HighStmt> &Stmts,
                                    const std::unordered_set<va_t> &Entries) {
  // A removed test that a goto enters keeps its position as an empty block,
  // as dead assignments do.
  auto Anchor = [&](size_t I) {
    const va_t Addr = Stmts[I].Addr;
    if (!Addr || Addr == InvalidVA || !Entries.count(Addr))
      return false;
    Stmts[I] = HighStmt{};
    Stmts[I].Kind = StmtKind::Block;
    Stmts[I].Addr = Addr;
    return true;
  };
  for (size_t I = 0; I < Stmts.size();) {
    auto &S = Stmts[I];
    if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) &&
        S.Body.empty() && S.ElseBody.empty() &&
        !(S.Cond && highEvaluationActs(*S.Cond))) {
      // A skip-goto that lost its `goto` is `if (c) {} work;`. Erasing it
      // leaves `work` unconditional. invertSkipGotos still owns that shape.
      if (!followingHasObservableWork(Stmts, I)) {
        if (Anchor(I)) {
          ++I;
          continue;
        }
        Stmts.erase(Stmts.begin() + static_cast<long>(I));
        continue;
      }
    }
    const bool Test = S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse;
    const std::optional<bool> Known =
        Test ? knownCondition(S.Cond.get()) : std::nullopt;
    // A condition that never holds runs the other branch, and its body
    // never runs, unless a goto enters it.
    if (Known && !*Known && !entersAny(S.Body, Entries)) {
      std::vector<HighStmt> ElseBody;
      if (S.Kind == StmtKind::IfElse)
        ElseBody = std::move(S.ElseBody);
      if (Anchor(I))
        ++I;
      else
        Stmts.erase(Stmts.begin() + static_cast<long>(I));
      Stmts.insert(Stmts.begin() + static_cast<long>(I), ElseBody.begin(),
                   ElseBody.end());
      continue;
    }
    // A condition that always holds runs its body; the other branch never
    // runs, unless a goto enters it. An empty test may be a skip-goto that
    // lost its `goto`, which always skips the work after it; invertSkipGotos
    // owns that shape.
    if (Known && *Known && !(S.Body.empty() && S.ElseBody.empty()) &&
        !entersAny(S.ElseBody, Entries)) {
      std::vector<HighStmt> Body = std::move(S.Body);
      if (Anchor(I))
        ++I;
      else
        Stmts.erase(Stmts.begin() + static_cast<long>(I));
      Stmts.insert(Stmts.begin() + static_cast<long>(I), Body.begin(),
                   Body.end());
      continue;
    }
    eliminateDeadConditions(S.Body, Entries);
    eliminateDeadConditions(S.ElseBody, Entries);
    for (auto &C : S.Cases)
      eliminateDeadConditions(C.Body, Entries);
    eliminateDeadConditions(S.DefaultBody, Entries);
    ++I;
  }
}

//===----------------------------------------------------------------------===//
// Phase 13: Iterative liveness-based DCE with expression inlining
//===----------------------------------------------------------------------===//

static void iterativeDCE(HighFunc &Func,
                         const std::unordered_set<va_t> &Entries) {
  for (int Outer = 0;
       Outer < ::neverd::limits::ir::kHighDCEIterativeDCEOuterLimit; ++Outer) {
    LLVM_DEBUG(llvm::dbgs() << "      dce iter " << Outer << "/6 (" << Func.Name
                            << ", " << Func.Body.size() << " stmts)\n");
    bool DCEChanged = false;
    {
      // Copy propagation can expose a private-frame address after pre-DCE.
      // Every phase must classify that read with the same frame contract.
      const AssignmentEffects Effects(Func.Body, &Func);
      if (!Effects.hasAssignments()) {
        // No definition can be removed or inlined. Keep the expression
        // simplification of the last iteration, including calls and returns.
        simplifyAllExprs(Func.Body);
        return;
      }
      for (int Iter = 0;
           Iter < ::neverd::limits::ir::kHighDCEIterativeDCEIterLimit; ++Iter) {
        LiveKeys Refs;
        collectLiveRefs(Func.Body, Refs, Effects,
                        Func.SwiftErrorEntry ? &Func.SwiftErrorEntry->Input
                                             : nullptr);
        if (!eliminateDeadAssigns(Func.Body, Refs, Entries, Effects))
          break;
        DCEChanged = true;
      }
    }
    VarKeyMap<ExprPtr> InlineDefs;
    HighVarCounts InlineDefCount;
    HighVarCounts InlineUseCount;
    HighExprUseVisits Visits;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
          S.Dst->Kind == ExprKind::Var) {
        auto Key = VK(S.Dst->Var);
        InlineDefCount[Key]++;
        if (S.Val->Kind != ExprKind::Call)
          InlineDefs[Key] = S.Val;
      }
      forEachRhsExpr(S, [&](const ExprPtr &E) {
        countExprVarUsesUpToTwo(E, InlineUseCount, Visits);
      });
    });
    for (auto It = InlineDefs.begin(); It != InlineDefs.end();) {
      // Prove effects only for candidates whose counts permit inlining.
      // containsNonMovableEffect also owns ordered-memory admission.
      if (InlineDefCount.lookup(It->first) != 1 ||
          InlineUseCount.lookup(It->first) != 1 ||
          containsNonMovableEffect(It->second))
        It = InlineDefs.erase(It);
      else
        ++It;
    }
    const bool HadCandidates = !InlineDefs.empty();
    const bool InlineChanged =
        HadCandidates && inlineSingleDefs(Func.Body, InlineDefs);
    const bool Simplified = simplifyAllExprs(Func.Body);
    // Keep the original no-candidate stopping point. Otherwise a rejected
    // candidate is not progress: another round needs an actual IR change.
    // Simplification can make an earlier rejected candidate safe to inline.
    if (!DCEChanged && (!HadCandidates || (!InlineChanged && !Simplified)))
      break;
  }
}

//===----------------------------------------------------------------------===//
// eliminateDeadStmts -- the main multi-phase DCE entry point
//===----------------------------------------------------------------------===//

void MedToHighConverter::eliminateDeadStmts(
    HighFunc &Func, detail::HighSemanticSimplifier &Semantics) {
  const char *Detail = std::getenv("NEVERD_HIGHIR_DETAIL");
  const bool WantDetail = Detail && Detail[0] == '1' && Detail[1] == '\0';
  using Clock = std::chrono::steady_clock;
  const auto TStart = Clock::now();

  ExprRecurseDepth = 0;
  breakStmtCycles(Func.Body);
  coalesceBranchEntryStatements(Func.Body);
  auto Entries = statementEntries(Func);
  bool HasAlternateEntry = false;
  // A block no branch reaches is still entered from outside the CFG: an
  // __except handler or landing pad runs from the exception dispatcher.  It
  // sits after the function's return, so it must count as an entry or it
  // is deleted as code after a terminator.
  // Its first instructions may be copies that folded away; put an empty
  // anchor at its start address before the first surviving statement, so the
  // entry keeps its code, its label, and its address range for the EH
  // structurer.
  if (CurMed) {
    // What the runtime brings where it resumes the function is entered so too.
    for (va_t Target : CurMed->SEHHandlerUnwindTargets)
      if (llvm::any_of(Func.Body, [&](const HighStmt &S) {
            return S.Addr == sehResumeEntry(Target);
          })) {
        HasAlternateEntry = true;
        Entries.insert(sehResumeEntry(Target));
      }
    bool SharedEntryMissing = false;
    std::optional<std::unordered_set<va_t>> AnchoredEntries;
    for (size_t B = 1; B < CurMed->Blocks.size(); ++B) {
      const MedBlock &Block = CurMed->Blocks[B];
      // The dispatcher can also enter a block that ordinary code
      // reaches. Keep the incoming values on each of those edges.
      const bool Shared = CurMed->hasOwnPredecessor(Block);
      if ((Shared && Block.ExceptionalPreds.empty()) || Block.StartAddr == 0 ||
          Block.StartAddr == InvalidVA || Block.EndAddr <= Block.StartAddr)
        continue;
      HasAlternateEntry = true;
      Entries.insert(Block.StartAddr);
      // DCE runs repeatedly; an anchor from an earlier round, possibly
      // wrapped since, already carries the address.
      // This loop only inserts anchors. Index the existing nested addresses
      // once, on demand, and add each new anchor before checking another
      // block. The index never survives a statement rewrite or DCE round.
      if (!AnchoredEntries) {
        AnchoredEntries.emplace();
        walkStmts(Func.Body,
                  [&](const HighStmt &S) { AnchoredEntries->insert(S.Addr); });
      }
      if (AnchoredEntries->count(Block.StartAddr))
        continue;
      // A shared pad can be nested in its ordinary predecessor's arm.
      // Use the same boundary check as for the final printed entry.
      if (Shared) {
        SharedEntryMissing = true;
        continue;
      }
      auto First = std::find_if(
          Func.Body.begin(), Func.Body.end(), [&](const HighStmt &S) {
            return S.Addr >= Block.StartAddr && S.Addr < Block.EndAddr;
          });
      if (First == Func.Body.end() || First->Addr == Block.StartAddr)
        continue;
      HighStmt Anchor;
      Anchor.Kind = StmtKind::Block;
      Anchor.Addr = Block.StartAddr;
      Func.Body.insert(First, std::move(Anchor));
      AnchoredEntries->insert(Block.StartAddr);
    }
    if (SharedEntryMissing)
      anchorDispatcherEntries(Func);
  }

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 0: unreachable (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  removeUnreachableCode(Func.Body, Entries);
  if (!HasAlternateEntry)
    removeClosedBranches(Func.Body);

  preDCE(Func.Body, Entries,
         Func.SwiftErrorEntry ? &Func.SwiftErrorEntry->Input : nullptr, &Func);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 1: alias (" << Func.Name << ", "
                          << Func.Body.size() << " stmts)\n");
  resolveRegAliases(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 2: copy chain (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  foldCopyChains(Func);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 3: phi copy prop (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  propagatePhiCopies(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 4: multi-use fold (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  foldMultiUseCopies(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 5: inline sdsu (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  inlineSingleDefSingleUse(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 6: loop copy prop (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  scopedCopyPropagation(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 7: goto elim (" << Func.Name << ", "
                          << Func.Body.size() << " stmts)\n");
  eliminateGotoToLoop(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 8: expr simplify (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  simplifyAllExprs(Func.Body);
  // While names are still SSA, the word identities may read through a
  // local to the one word it holds. Phase 13 removes the definitions that
  // leaves dead.
  if (Semantics.SSANames)
    foldWordIdentities(Func.Body, HighSSAWords(Func.Body));

  eliminateDeadConditions(Func.Body, statementEntries(Func));

  // A call argument equal to a stored value does not make the memory write
  // dead: the callee or a later load may still observe the frame slot.

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 10: consec dead store ("
                          << Func.Name << ", " << Func.Body.size()
                          << " stmts)\n");
  elimConsecutiveDeadStores(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 11: reg alias copy elim ("
                          << Func.Name << ", " << Func.Body.size()
                          << " stmts)\n");
  eliminateRegAliasCopies(Func);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 12: loop alias (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  eliminateLoopAliases(Func.Body);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 13: iterative DCE (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  const auto TIter = Clock::now();
  const bool ForwardedAcrossJoins =
      forwardPrivateFrameLoads(Func, TargetArch, /*AcrossJoins=*/true);
  iterativeDCE(Func, Entries);
  const auto TPost = Clock::now();

  // A shared epilogue can retain load temporaries and PHI chains for saved
  // registers until DCE. Revisit home-slot preservation after those reads
  // disappear, while addresses still have their original SSA identities.
  stripPrologueEpilogue(Func);
  if (Image)
    elimUndefinedEntryScratchStores(Func, TargetArch, Image->abiFormat());
  elimUnreadPrivateFrameStores(Func, TargetArch);
  narrowSourceConcatLocals(Func);
  // Removing a vector carrier can expose a second, narrower scalar copy
  // view. Re-prove that view with the same bounds before assigning names.
  narrowSourceConcatLocals(Func);
  narrowUnreadRegisterBytes(Func, TargetArch);
  zeroUndemandedUnknownBytes(Func, TargetArch);

  LLVM_DEBUG(llvm::dbgs() << "    dce phase 14: var rename (" << Func.Name
                          << ", " << Func.Body.size() << " stmts)\n");
  renameVars(Func);
  Semantics.SSANames = false;

  postRenameCleanup(Func);

  // Run semantic rewriting after every pass that substitutes expressions.
  // Its result is a shared DAG; feeding it back through alias propagation can
  // replace one of its own leaves with the DAG that contains it and create a
  // cycle.  At this point expressions are fully assembled.  Normalize any
  // cycle exposed by sharing before the C analyses traverse the result.
  LLVM_DEBUG(llvm::dbgs() << "    dce phase 15: semantic simplify ("
                          << Func.Name << ", " << Func.Body.size()
                          << " stmts)\n");
  // The proof across joins builds a flow graph per function. Repeat it only
  // to follow up on rewrites its phase-13 run made: DCE and renaming alone
  // rarely give it anything new.
  forwardPrivateFrameLoads(Func, TargetArch,
                           /*AcrossJoins=*/ForwardedAcrossJoins);
  const bool Simplified = simplifyAllExprs(Func.Body);
  if (SymbolicSimplification)
    Semantics.simplify(Func.Body, SemanticThreadLimit, runtimeEntries(Func));
  const bool CyclesBroken = breakStmtCycles(Func.Body);
  // Symbolic word arithmetic may publish a negated sum for a difference.
  // Restore source comparisons without substituting any local definitions
  // back into the shared expression graph. Expressions the pass above left
  // unchanged, and nothing changed since, would come out unchanged again.
  if (Simplified || SymbolicSimplification || CyclesBroken)
    simplifyAllExprs(Func.Body);
  // Semantic rewriting can make the scalar definitions that held an MBA
  // expansion dead. Remove them without feeding the shared result back through
  // copy propagation, which could create a cycle in the expression DAG.
  if (const AssignmentEffects Effects(Func.Body, &Func);
      Effects.hasAssignments()) {
    for (int Iter = 0;
         Iter < ::neverd::limits::ir::
                    kHighDCEMedToHighConverterEliminateDeadStmtsIterLimit;
         ++Iter) {
      LiveKeys Refs;
      collectLiveRefs(Func.Body, Refs, Effects,
                      Func.SwiftErrorEntry ? &Func.SwiftErrorEntry->Input
                                           : nullptr);
      if (!eliminateDeadAssigns(Func.Body, Refs, statementEntries(Func),
                                Effects))
        break;
    }
  }
  eliminateDeadConditions(Func.Body, statementEntries(Func));
  // The last liveness pass can delete a frame read that still kept its
  // initialization live during the earlier private-store cleanup.
  elimUnreadPrivateFrameStores(Func, TargetArch);

  if (WantDetail) {
    const auto TEnd = Clock::now();
    auto ElapsedMs = [](Clock::time_point Start, Clock::time_point End) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(End - Start)
          .count();
    };
    syncWarning() << "m2h-dce-phase: " << Func.Name
                  << " [pre=" << ElapsedMs(TStart, TIter)
                  << "ms iterative=" << ElapsedMs(TIter, TPost)
                  << "ms post=" << ElapsedMs(TPost, TEnd) << "ms]\n";
  }
}

} // namespace neverd
