//===- HighCFSimplifyIfElse.cpp - if/else structuring for HighIR
//-----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Folds `if (cond) goto L;` patterns in the flat HighIR statement list into
/// if/else trees, inferring the merge point from the destinations the two
/// branches jump to.
///
/// See also:
///   HighCFSimplify.cpp         — main simplifyControlFlow entry point
///   HighCFSimplifyDetail.h     — shared AddrMap helper
///
//===----------------------------------------------------------------------===//

#include "HighCFSimplifyDetail.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/support/Diagnostic.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neverd {

namespace {
/// Body of the function being structured. A nested statement list can be
/// entered by jumps from outside it, so proving a value unread needs the
/// whole function rather than the list being rewritten.
thread_local const std::vector<HighStmt> *IfElseFunctionBody = nullptr;
/// Addresses that start a statement of that function.  Blocks need not lie
/// in address order, so a jump lands on the statement starting at its target
/// wherever it is, never on a nearby statement of the list being rewritten.
thread_local const StatementStarts *IfElseFunctionStarts = nullptr;
/// Values found read outside the statement list that defines them while the
/// function is structured. Structuring repeats that question for the same
/// definition; a remembered reader only keeps an assignment alive.
thread_local std::set<std::tuple<int, int, int>> *IfElseReadOutside = nullptr;
/// Goto targets of the whole function being structured; nested statement
/// lists can be entered by jumps from outside them.
thread_local const std::set<va_t> *IfElseFunctionTargets = nullptr;
/// Addresses of that function that the exception dispatcher enters without a
/// jump, such as landing pads that stand outside any `try` statement.
thread_local const std::set<va_t> *IfElseDispatcherEntries = nullptr;

/// Names the dispatcher's entries while one function is rewritten.  Where the
/// tree already holds a handler as the body of its clause, the clause enters
/// it: to the code around the `try`, nothing arrives from outside.
class DispatcherEntryScope {
  std::set<va_t> Entries;
  const std::set<va_t> *Saved;

public:
  DispatcherEntryScope(const std::vector<HighStmt> &Body,
                       const std::set<va_t> &DispatcherEntries)
      : Entries(DispatcherEntries), Saved(IfElseDispatcherEntries) {
    if (!Entries.empty())
      walkStmts(Body, [&](const HighStmt &S) {
        for (size_t C = 0;
             C < S.EHClauses.size() && C < S.EHClauseBodies.size(); ++C)
          if (!S.EHClauseBodies[C].empty())
            Entries.erase(S.EHClauses[C].HandlerVA);
      });
    IfElseDispatcherEntries = &Entries;
  }
  ~DispatcherEntryScope() { IfElseDispatcherEntries = Saved; }
  DispatcherEntryScope(const DispatcherEntryScope &) = delete;
  DispatcherEntryScope &operator=(const DispatcherEntryScope &) = delete;
};

/// The addresses that a jump in \p Body or the exception dispatcher enters.
std::set<va_t> enteredAddresses(const std::vector<HighStmt> &Body) {
  std::set<va_t> Entered = gotoTargets(Body);
  if (IfElseDispatcherEntries)
    Entered.insert(IfElseDispatcherEntries->begin(),
                   IfElseDispatcherEntries->end());
  return Entered;
}

// These facts cover the entire function, including entries from a different
// statement list. Rewrites only remove addresses and references, so retaining
// the original sets during the traversal is conservative.
class ContinuationFolder {
  const MedFunc *Med;
  va_t FunctionEntry = 0;
  std::set<va_t> Targets;
  std::set<va_t> NativeEntries;
  std::unordered_map<va_t, size_t> Owners;
  std::map<va_t, ExprPtr> SimpleReturns;

  static bool plainValue(const ExprPtr &E) {
    return E && (E->Kind == ExprKind::Var || E->Kind == ExprKind::Const) &&
           E->Operands.empty() && E->MemoryOrdering == NdMemoryOrdering::None &&
           E->MemoryAddressSpace == NdMemoryAddressSpace::Default;
  }

  bool removableTransfer(const HighStmt &S) const {
    return S.Kind == StmtKind::Goto && S.GotoTarget &&
           S.GotoTarget != InvalidVA && !Targets.count(S.Addr) &&
           (!S.Addr || S.Addr != FunctionEntry) &&
           (!Med || !S.Addr || S.Addr != Med->Entry) &&
           !NativeEntries.count(S.Addr);
  }

  bool uniqueAddress(va_t Address) const {
    auto It = Owners.find(Address);
    return Address && Address != InvalidVA && It != Owners.end() &&
           It->second == 1;
  }

  bool exactContinuation(const HighStmt &S, va_t Target) const {
    if (!Target || Target == InvalidVA || AddrMap::entryAddress(S) != Target)
      return false;
    if (uniqueAddress(Target))
      return true;
    // A recovered while(true) and its first native instruction can share an
    // address. Entering either executes exactly the same assignment prefix.
    // No other occurrence, later body entry or conditional loop is equivalent.
    if (S.Kind != StmtKind::While || S.LoopHeaderAddr != Target ||
        !plainValue(S.Cond) || S.Cond->Kind != ExprKind::Const ||
        !S.Cond->ConstVal)
      return false;
    size_t PrefixOwners = S.Addr == Target ? 1 : 0;
    for (const auto &Inner : S.Body) {
      if (Inner.Addr != Target)
        break;
      if (Inner.Kind != StmtKind::Assign || !Inner.Body.empty() ||
          !Inner.ElseBody.empty() || !Inner.Cases.empty() ||
          !Inner.DefaultBody.empty() || !Inner.EHClauseBodies.empty())
        return false;
      ++PrefixOwners;
    }
    auto It = Owners.find(Target);
    return PrefixOwners != 0 && It != Owners.end() &&
           It->second == PrefixOwners;
  }

  bool ownsReturn(const HighStmt &Owner, const HighStmt &Return,
                  const std::vector<HighStmt> &Body, size_t Prefix,
                  size_t ReturnIndex) const {
    if (Return.Kind != StmtKind::Return || !uniqueAddress(Return.Addr) ||
        Return.Addr == FunctionEntry || Targets.count(Return.Addr))
      return false;
    for (size_t I = Prefix; I < ReturnIndex; ++I) {
      const auto &Label = Body[I];
      if (Label.Kind != StmtKind::Block || !Label.Body.empty() ||
          !Label.ElseBody.empty() || !Label.Cases.empty() ||
          !Label.DefaultBody.empty() || !Label.EHClauseBodies.empty() ||
          !uniqueAddress(Label.Addr) || Label.Addr == FunctionEntry ||
          Targets.count(Label.Addr))
        return false;
    }
    if (!Med)
      return true;

    // DCE can erase the native block's entry assignments. Check the original
    // block, not just the surviving return, for another incoming edge.
    const MedBlock *Block = nullptr;
    for (const auto &Candidate : Med->Blocks) {
      if (Candidate.Ops.empty() ||
          Candidate.Ops.back().Opcode != NdOp::RETURN ||
          Candidate.Ops.back().Addr != Return.Addr)
        continue;
      if (Block)
        return false;
      Block = &Candidate;
    }
    if (!Block || Block->Preds.size() != 1 || !Block->Succs.empty() ||
        Block->Id < 0 || static_cast<size_t>(Block->Id) >= Med->Blocks.size() ||
        &Med->Blocks[Block->Id] != Block || Targets.count(Block->StartAddr) ||
        (FunctionEntry && (Block->StartAddr == FunctionEntry ||
                           Block->Ops.front().Addr == FunctionEntry)) ||
        (Med->Entry &&
         (Block->StartAddr == Med->Entry ||
          Block->Ops.front().Addr == Med->Entry || Return.Addr == Med->Entry)))
      return false;
    for (const auto &Op : Block->Ops)
      if (Targets.count(Op.Addr) ||
          (FunctionEntry && Op.Addr == FunctionEntry) ||
          (Med->Entry && Op.Addr == Med->Entry))
        return false;
    // DCE deliberately retains empty entry labels. They can move with the
    // return only when they belong to this same single-predecessor block;
    // adjacency alone cannot authorize moving a different native entry.
    for (size_t I = Prefix; I < ReturnIndex; ++I) {
      const va_t Address = Body[I].Addr;
      if (Address == Med->Entry ||
          (Address != Block->StartAddr &&
           std::none_of(Block->Ops.begin(), Block->Ops.end(),
                        [&](const MedOp &Op) { return Op.Addr == Address; })))
        return false;
    }
    const int PredId = Block->Preds.front();
    if (PredId < 0 || static_cast<size_t>(PredId) >= Med->Blocks.size())
      return false;
    const auto &Pred = Med->Blocks[PredId];
    return Pred.Id == PredId && !Pred.Ops.empty() &&
           Pred.Ops.back().Opcode == NdOp::COND_BR &&
           Pred.Ops.back().Addr == Owner.Addr && uniqueAddress(Owner.Addr) &&
           std::find(Pred.Succs.begin(), Pred.Succs.end(), Block->Id) !=
               Pred.Succs.end();
  }

  void fold(std::vector<HighStmt> &Body, unsigned Depth) {
    if (Depth > ::neverd::limits::ir::kHighCFSimplifyIfElseFoldDepthLimit)
      return;
    for (size_t I = 0; I < Body.size(); ++I) {
      auto &S = Body[I];
      fold(S.Body, Depth + 1);
      fold(S.ElseBody, Depth + 1);
      for (auto &Case : S.Cases)
        fold(Case.Body, Depth + 1);
      fold(S.DefaultBody, Depth + 1);

      if (S.Kind == StmtKind::Goto) {
        auto It = SimpleReturns.find(S.GotoTarget);
        if (It != SimpleReturns.end()) {
          HighStmt Return;
          Return.Kind = StmtKind::Return;
          Return.Addr = S.Addr;
          Return.RetVal = It->second;
          S = std::move(Return);
        }
        continue;
      }
      if (S.Kind != StmtKind::IfElse || !S.Cond)
        continue;

      if (!S.Body.empty() && !S.ElseBody.empty() &&
          removableTransfer(S.Body.back()) &&
          removableTransfer(S.ElseBody.back()) &&
          S.Body.back().GotoTarget == S.ElseBody.back().GotoTarget) {
        HighStmt Transfer;
        Transfer.Kind = StmtKind::Goto;
        Transfer.GotoTarget = S.Body.back().GotoTarget;
        S.Body.pop_back();
        S.ElseBody.pop_back();
        // Hoist one transfer without moving or duplicating its destination.
        Body.insert(Body.begin() + I + 1, std::move(Transfer));
        continue; // The insertion may invalidate S.
      }

      size_t ReturnIndex = I + 1;
      while (ReturnIndex < Body.size() &&
             Body[ReturnIndex].Kind == StmtKind::Block &&
             Body[ReturnIndex].Body.empty())
        ++ReturnIndex;
      if (ReturnIndex + 1 >= Body.size() ||
          !ownsReturn(S, Body[ReturnIndex], Body, I + 1, ReturnIndex))
        continue;
      auto *Taken = &S.Body;
      auto *Fallthrough = &S.ElseBody;
      if (S.Body.empty())
        std::swap(Taken, Fallthrough);
      if (Taken->empty() || !Fallthrough->empty() ||
          !removableTransfer(Taken->back()) ||
          !exactContinuation(Body[ReturnIndex + 1], Taken->back().GotoTarget))
        continue;
      // if (c) { ...; goto tail; } return r; tail:
      // becomes if (c) { ...; } else { return r; } tail:
      // The condition is evaluated once and the shared tail stays in place.
      Taken->pop_back();
      for (size_t J = I + 1; J <= ReturnIndex; ++J)
        Fallthrough->push_back(std::move(Body[J]));
      Body.erase(Body.begin() + I + 1, Body.begin() + ReturnIndex + 1);
    }
  }

public:
  explicit ContinuationFolder(const MedFunc *Med) : Med(Med) {}

  void run(HighFunc &Func) {
    FunctionEntry = Func.Entry;
    if (hasExceptionFlow(Func, Med))
      return;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Addr && S.Addr != InvalidVA)
        ++Owners[S.Addr];
      if (S.Kind == StmtKind::Goto && S.GotoTarget && S.GotoTarget != InvalidVA)
        Targets.insert(S.GotoTarget);
    });
    if (Med)
      for (const auto &Block : Med->Blocks) {
        const va_t Start =
            Block.StartAddr ? Block.StartAddr
                            : (Block.Ops.empty() ? 0 : Block.Ops.front().Addr);
        if (Start && Start != InvalidVA)
          NativeEntries.insert(Start);
      }

    // A dead entry assignment may leave an empty label immediately before a
    // return. Only a root-level, exact, unique label and a scalar value can be
    // forwarded: no statement, load, call or cleanup is skipped or duplicated.
    for (size_t I = 0; I + 1 < Func.Body.size(); ++I) {
      const auto &Label = Func.Body[I];
      const auto &Return = Func.Body[I + 1];
      if (Label.Kind == StmtKind::Block && Label.Body.empty() &&
          Label.ElseBody.empty() && Label.Cases.empty() &&
          Label.DefaultBody.empty() && uniqueAddress(Label.Addr) &&
          Return.Kind == StmtKind::Return && plainValue(Return.RetVal))
        SimpleReturns.emplace(Label.Addr, Return.RetVal);
    }
    fold(Func.Body, 0);
  }
};

} // namespace

/// The addresses that start a statement of \p Body, nested ones included.
/// A sublist cannot see jumps from other arms. Keep a snapshot of the
/// function's original entries for all the nested rewrites.
class FunctionLabelScope {
  const std::set<va_t> Targets;
  const StatementStarts Starts;
  llvm::SaveAndRestore<decltype(IfElseFunctionBody)> SavedBody;
  llvm::SaveAndRestore<decltype(IfElseFunctionTargets)> SavedTargets;
  llvm::SaveAndRestore<decltype(IfElseFunctionStarts)> SavedStarts;

public:
  explicit FunctionLabelScope(const std::vector<HighStmt> &Body)
      : Targets(enteredAddresses(Body)), Starts(statementStarts(Body)),
        SavedBody(IfElseFunctionBody, &Body),
        SavedTargets(IfElseFunctionTargets, &Targets),
        SavedStarts(IfElseFunctionStarts, &Starts) {}

  const std::set<va_t> &targets() const { return Targets; }
};

static bool hasSeveralStarts(va_t Addr) {
  if (!IfElseFunctionStarts)
    return false;
  auto It = IfElseFunctionStarts->find(Addr);
  return It != IfElseFunctionStarts->end() && It->second > 1;
}

/// Moving or deleting a branch must preserve labels entered independently
/// of the condition, including an entry from a different statement list.
static bool hasEnteredArm(const HighStmt &Test,
                          const std::vector<HighStmt> &Arm) {
  return IfElseFunctionTargets && llvm::any_of(Arm, [&](const HighStmt &S) {
           return S.Addr != Test.Addr && IfElseFunctionTargets->count(S.Addr);
         });
}

bool hasExceptionFlow(const HighFunc &Func, const MedFunc *Med) {
  const auto LanguageEH = [](const auto &Metadata) {
    return Metadata && (Metadata->hasLanguageTable() ||
                        Metadata->Personality != ExceptionPersonality::None ||
                        Metadata->PersonalityVA || Metadata->HandlerDataVA);
  };
  if (LanguageEH(Func.ExceptionMetadata) ||
      (Med && LanguageEH(Med->ExceptionMetadata)))
    return true;
  bool Found = false;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    Found |= S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::CxxTry ||
             S.Kind == StmtKind::ItaniumTry || !S.EHClauseBodies.empty() ||
             !S.EHClauses.empty();
  });
  if (Med)
    for (const auto &Block : Med->Blocks)
      Found |=
          !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty();
  return Found;
}

void foldStructuredContinuations(HighFunc &Func, const MedFunc *Med) {
  ContinuationFolder(Med).run(Func);
}

namespace {
/// How many statements of a function read each variable, as stmtReadsVar
/// reads it.  dropDuplicateSkipGotos asks whether a statement outside those
/// a fold erases reads a value; one walk of the function, taken when the
/// first fold asks, counts for all of them, and each fold takes what it
/// erases out of the counts and counts again the guard it rewrites.
class VariableReaders {
public:
  using Key = std::tuple<int, int, int>;
  using Counts = llvm::SmallDenseMap<Key, unsigned, 8>;

  /// \p Function is the body the statements being folded belong to.
  explicit VariableReaders(const std::vector<HighStmt> &Function)
      : Function(Function) {}

  /// Counts \p S once for each variable it reads.
  static void count(const HighStmt &S, Counts &Into) {
    for (const Key &Read : reads(S))
      ++Into[Read];
  }

  /// How many statements of the function read \p V.
  unsigned of(const MedVar &V) {
    if (!Counted) {
      walkStmts(Function, [&](const HighStmt &S) {
        for (const Key &Read : reads(S))
          ++Statements[Read];
      });
      Counted = true;
    }
    return Statements.lookup(Key(V.Kind, V.Id, V.SSAVer));
  }

  /// The function loses statements that read what \p Erased counts.
  void forget(const Counts &Erased) {
    if (Counted)
      for (const auto &[Read, Readers] : Erased)
        Statements[Read] -= Readers;
  }

  /// \p S, a statement of the function, is about to change what it reads.
  void forget(const HighStmt &S) {
    if (Counted)
      for (const Key &Read : reads(S))
        --Statements[Read];
  }

  /// \p S, a statement of the function, reads what it now holds.
  void count(const HighStmt &S) {
    if (Counted)
      for (const Key &Read : reads(S))
        ++Statements[Read];
  }

private:
  static llvm::SmallVector<Key, 8> reads(const HighStmt &S) {
    llvm::SmallVector<Key, 8> Read;
    HighExprSet Seen;
    llvm::SmallVector<const HighExpr *, 32> Work;
    for (const ExprPtr *Slot : {&S.Val, &S.Cond, &S.CallExpr, &S.RetVal,
                                &S.StoreAddr, &S.StoreVal, &S.SwitchExpr})
      Work.push_back(Slot->get());
    if (S.Dst && S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      Work.push_back(S.Dst.get());
    while (!Work.empty()) {
      const HighExpr *E = Work.pop_back_val();
      if (!E || !Seen.insert(E).second)
        continue;
      if (E->Kind == ExprKind::Var)
        Read.emplace_back(E->Var.Kind, E->Var.Id, E->Var.SSAVer);
      E->forEachChildExpr(
          [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
    }
    llvm::sort(Read);
    Read.erase(std::unique(Read.begin(), Read.end()), Read.end());
    return Read;
  }

  const std::vector<HighStmt> &Function;
  llvm::DenseMap<Key, unsigned> Statements;
  bool Counted = false;
};
} // namespace

static bool bodyIsSkipGoto(const std::vector<HighStmt> &Body);
static bool isValueAssign(const HighStmt &S, MedVar &Dest, ExprPtr &Val);
static bool sameMedVar(const MedVar &A, const MedVar &B);
static void dropDuplicateSkipGotosNested(std::vector<HighStmt> &Body,
                                         const std::set<va_t> &Targets,
                                         VariableReaders &Readers);
static void foldJoinValueGotoChainNested(std::vector<HighStmt> &Body);
static void invertExternalSkipGotoNested(std::vector<HighStmt> &Body);
static void foldSameTargetSkipGotoNested(std::vector<HighStmt> &Body);
static void flattenElseGotoNextLabelNested(std::vector<HighStmt> &Body,
                                           va_t FallthroughTarget = 0);
static void foldThenSkipOverNested(std::vector<HighStmt> &Body);
static void inlineSmallExclusiveJoinNested(std::vector<HighStmt> &Body,
                                           std::vector<HighStmt> &Root);
static void dropImpliedInnerCondsNested(std::vector<HighStmt> &Body);
static void dropImpliedFallthroughCondsNested(std::vector<HighStmt> &Body);
static void preferPositiveIfElseNested(std::vector<HighStmt> &Body);
static bool rewriteGuardedCallThis(std::vector<HighStmt> &Body);
static void hoistIdenticalIfElseSuffixesNested(std::vector<HighStmt> &Body,
                                               const std::set<va_t> &Targets);

template <typename Predicate>
static bool anyExprNode(const HighExpr *Root, Predicate Matches) {
  llvm::SmallVector<const HighExpr *, 16> Work{Root};
  llvm::SmallPtrSet<const HighExpr *, 16> Seen;
  while (!Work.empty()) {
    const HighExpr *E = Work.pop_back_val();
    if (!E || !Seen.insert(E).second)
      continue;
    if (Matches(*E))
      return true;
    // Keep the original traversal order, including indirect call targets.
    const size_t Start = Work.size();
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
    std::reverse(Work.begin() + Start, Work.end());
  }
  return false;
}

static bool exprHasCall(const HighExpr *E) {
  return anyExprNode(
      E, [](const HighExpr &Node) { return Node.Kind == ExprKind::Call; });
}

static bool exprHasObservableEffect(const HighExpr *E) {
  return anyExprNode(E, [](const HighExpr &Node) {
    return Node.Kind == ExprKind::Call || Node.Kind == ExprKind::Store ||
           Node.SourceObservedLoad ||
           Node.MemoryOrdering != NdMemoryOrdering::None ||
           Node.MemoryAddressSpace != NdMemoryAddressSpace::Default;
  });
}

/// Whether running \p S only when a later test holds would be observable.
static bool stmtHasObservableEffect(const HighStmt &S) {
  if (S.Kind == StmtKind::Call || S.Kind == StmtKind::Store ||
      (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind != ExprKind::Var))
    return true;
  bool Effect = false;
  forEachRhsExpr(
      S, [&](const ExprPtr &E) { Effect |= exprHasObservableEffect(E.get()); });
  return Effect;
}

/// Call nodes \p E evaluates, counting each occurrence.
static unsigned callOccurrences(const HighExpr *E) {
  if (!E)
    return 0;
  unsigned Count = E->Kind == ExprKind::Call;
  E->forEachChildExpr(
      [&](const ExprPtr &Child) { Count += callOccurrences(Child.get()); });
  return Count;
}

/// Whether every call in \p E runs whenever \p E is evaluated: none sits in
/// a short-circuited operand of `&&` or `||` or in an arm of a select.
static bool callsRunUnconditionally(const HighExpr *E) {
  if (!E)
    return true;
  if ((E->Kind == ExprKind::BinOp &&
       (E->Op == NdOp::BOOL_AND || E->Op == NdOp::BOOL_OR)) ||
      E->Op == NdOp::SELECT) {
    for (size_t I = 1; I < E->Operands.size(); ++I)
      if (callOccurrences(E->Operands[I].get()))
        return false;
    return E->Operands.empty() || callsRunUnconditionally(E->Operands[0].get());
  }
  bool Runs = true;
  E->forEachChildExpr([&](const ExprPtr &Child) {
    Runs = Runs && callsRunUnconditionally(Child.get());
  });
  return Runs;
}

static bool stmtIsSkipResidue(const HighStmt &S) {
  if (S.Kind == StmtKind::Nop || S.Kind == StmtKind::Block)
    return true;
  if (S.IsPhiCopy)
    return true;
  MedVar Dest;
  ExprPtr Val;
  return isValueAssign(S, Dest, Val) && Val && Val->Kind == ExprKind::Undef;
}

static bool rangeHasObservableWork(const std::vector<HighStmt> &Body,
                                   size_t Begin, size_t End) {
  for (size_t K = Begin; K < End; ++K) {
    const HighStmt &S = Body[K];
    if (S.Kind == StmtKind::Call || S.Kind == StmtKind::If ||
        S.Kind == StmtKind::IfElse || S.Kind == StmtKind::Store ||
        S.Kind == StmtKind::CxxTry || S.Kind == StmtKind::SEHTry ||
        S.Kind == StmtKind::While)
      return true;
    if (S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Call)
      return true;
  }
  return false;
}

/// The statement of \p Body from \p After on that a jump to \p Target
/// reaches. A target that starts no statement may have been folded away, so
/// the first statement within 32 bytes after it stands in; one that starts a
/// statement elsewhere in the function is that statement.
static size_t findSkipTargetInList(const std::vector<HighStmt> &Body,
                                   size_t After, va_t Target,
                                   size_t End = SIZE_MAX) {
  if (!Target || Target == InvalidVA)
    return SIZE_MAX;
  const bool Starts =
      IfElseFunctionStarts && IfElseFunctionStarts->count(Target);
  for (size_t K = After; K < Body.size() && K < End; ++K) {
    const va_t Address = AddrMap::entryAddress(Body[K]);
    if (Address == Target ||
        (!Starts && Address && Address > Target && Address < Target + 32))
      return K;
  }
  return SIZE_MAX;
}

static bool invertSkipGotosIn(std::vector<HighStmt> &Body) {
  bool Changed = false;
  for (HighStmt &S : Body) {
    Changed |= invertSkipGotosIn(S.Body);
    Changed |= invertSkipGotosIn(S.ElseBody);
    for (auto &Clause : S.EHClauseBodies)
      Changed |= invertSkipGotosIn(Clause);
    Changed |= invertSkipGotosIn(S.DefaultBody);
    for (auto &Case : S.Cases)
      Changed |= invertSkipGotosIn(Case.Body);
  }
  for (int I = 0; I < static_cast<int>(Body.size()); ++I) {
    HighStmt &Stmt = Body[I];
    // Only a jump skips anything. An empty arm, or one of copies, runs into
    // what follows it on both paths; reading it as a skip that lost its jump
    // would make that work conditional.
    if ((Stmt.Kind != StmtKind::If && Stmt.Kind != StmtKind::IfElse) ||
        !Stmt.Cond || exprHasCall(Stmt.Cond.get()) ||
        !bodyIsSkipGoto(Stmt.Body) || hasEnteredArm(Stmt, Stmt.Body) ||
        hasEnteredArm(Stmt, Stmt.ElseBody))
      continue;
    // The rewrite replaces both arms with the skipped work. An else arm that
    // does anything is code the rewrite would drop.
    if (!std::all_of(Stmt.ElseBody.begin(), Stmt.ElseBody.end(),
                     [](const HighStmt &S) {
                       return S.Kind == StmtKind::Nop ||
                              (S.Kind == StmtKind::Block && S.Body.empty());
                     }))
      continue;
    const size_t NextI = static_cast<size_t>(I) + 1;
    const va_t Target = Stmt.Body.back().GotoTarget;
    const size_t TargetIndex = findSkipTargetInList(Body, NextI, Target);
    if (TargetIndex == SIZE_MAX || TargetIndex <= NextI ||
        TargetIndex - NextI > 32 ||
        AddrMap::entryAddress(Body[TargetIndex]) != Target)
      continue;
    bool SkipIsElseGoto = false;
    auto HasEntered = [&](auto &&Self, const HighStmt &N) -> bool {
      if (IfElseFunctionTargets &&
          ((N.Addr && IfElseFunctionTargets->count(N.Addr)) ||
           (N.Kind == StmtKind::While && N.LoopHeaderAddr &&
            IfElseFunctionTargets->count(N.LoopHeaderAddr))))
        return true;
      for (const HighStmt &C : N.Body)
        if (Self(Self, C)) return true;
      for (const HighStmt &C : N.ElseBody)
        if (Self(Self, C)) return true;
      for (const auto &Case : N.Cases)
        for (const HighStmt &C : Case.Body)
          if (Self(Self, C)) return true;
      for (const HighStmt &C : N.DefaultBody)
        if (Self(Self, C)) return true;
      for (const auto &Clause : N.EHClauseBodies)
        for (const HighStmt &C : Clause)
          if (Self(Self, C)) return true;
      return false;
    };
    for (size_t K = NextI; K < TargetIndex; ++K) {
      if (Body[K].Kind == StmtKind::Goto && Body[K].GotoTarget &&
          Body[K].GotoTarget != InvalidVA && Body[K].GotoTarget != Target)
        SkipIsElseGoto = true;
      if (HasEntered(HasEntered, Body[K]))
        SkipIsElseGoto = true;
    }
    if (SkipIsElseGoto)
      continue;
    if (!rangeHasObservableWork(Body, NextI, TargetIndex))
      continue;
    // The skip path still runs its copies before it reaches the target; they
    // become the else arm of the inverted test.
    std::vector<HighStmt> SkipCopies;
    for (HighStmt &S : Stmt.Body) {
      MedVar Dest;
      ExprPtr Val;
      if (S.Kind == StmtKind::Goto || S.Kind == StmtKind::Nop ||
          (S.Kind == StmtKind::Block && S.Body.empty()))
        continue;
      // An undefined value or a copy of a variable into itself sets nothing.
      if (isValueAssign(S, Dest, Val) && Val &&
          (Val->Kind == ExprKind::Undef ||
           ((Val->Kind == ExprKind::Var || Val->Kind == ExprKind::Phi) &&
            sameMedVar(Val->Var, Dest))))
        continue;
      SkipCopies.push_back(std::move(S));
    }
    Stmt.Kind = SkipCopies.empty() ? StmtKind::If : StmtKind::IfElse;
    Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
    Stmt.ElseBody = std::move(SkipCopies);
    Stmt.Body.clear();
    for (size_t K = NextI; K < TargetIndex; ++K)
      Stmt.Body.push_back(std::move(Body[K]));
    Body.erase(Body.begin() + static_cast<long>(NextI),
               Body.begin() + static_cast<long>(TargetIndex));
    Changed = true;
  }
  return Changed;
}

static bool isCleanupOnlyCxxTry(const HighStmt &S) {
  if (S.Kind != StmtKind::CxxTry || S.EHClauses.empty())
    return false;
  for (const HighEHClause &C : S.EHClauses)
    if (C.Kind != HighEHClauseKind::CxxCleanup)
      return false;
  return true;
}

static void invertSkipGotosGuarded(std::vector<HighStmt> &Body) {
  for (HighStmt &S : Body) {
    // Cleanup-only `__wind` wraps object lifetime, not a catch diamond.
    // Running skip-goto invert on that body pulls later calls (GetData)
    // into a preceding `if` once a parent live-range wraps the function.
    if (S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::ItaniumTry ||
        (S.Kind == StmtKind::CxxTry && !isCleanupOnlyCxxTry(S))) {
      invertSkipGotosIn(S.Body);
      for (auto &Clause : S.EHClauseBodies)
        invertSkipGotosIn(Clause);
    }
    invertSkipGotosGuarded(S.Body);
    invertSkipGotosGuarded(S.ElseBody);
    invertSkipGotosGuarded(S.DefaultBody);
    for (auto &Case : S.Cases)
      invertSkipGotosGuarded(Case.Body);
    for (auto &Clause : S.EHClauseBodies)
      invertSkipGotosGuarded(Clause);
  }
}

static bool stmtListFallsThrough(const std::vector<HighStmt> &Body);

/// Whether \p S is a trap: an intrinsic statement that never returns, as a
/// WebAssembly trap's __builtin_trap() or an AArch64 UDF.
static bool stmtIsTrap(const HighStmt &S) {
  const HighExpr *E = S.Kind == StmtKind::Call       ? S.CallExpr.get()
                      : S.Kind == StmtKind::ExprStmt ? S.Val.get()
                                                     : nullptr;
  if (!E || E->Kind != ExprKind::Call || E->IntrinsicId == Intrinsic::None)
    return false;
  std::optional<uint64_t> Code;
  if (!E->Operands.empty() && E->Operands.front() &&
      E->Operands.front()->Kind == ExprKind::Const)
    Code = E->Operands.front()->ConstVal;
  return intrinsicNeverReturns(E->IntrinsicId, Code);
}

/// Turn `if (c) { A } trap;`, where A never falls through and nothing but
/// the `if` reaches the trap, into the guard `if (!c) { trap; } A`: a check
/// that traps reads as one before the work it guards (`if (b == 0)
/// __builtin_trap();`), not as that work nested in the check. Inner lists
/// go first, so checks in a row become guards in a row.
static void trapArmsAsGuardClausesNested(std::vector<HighStmt> &Body,
                                         const std::set<va_t> &Targets) {
  for (HighStmt &S : Body) {
    trapArmsAsGuardClausesNested(S.Body, Targets);
    trapArmsAsGuardClausesNested(S.ElseBody, Targets);
    for (SwitchCase &Case : S.Cases)
      trapArmsAsGuardClausesNested(Case.Body, Targets);
    trapArmsAsGuardClausesNested(S.DefaultBody, Targets);
    for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
      trapArmsAsGuardClausesNested(Clause, Targets);
  }
  if (Body.size() < 2)
    return;
  HighStmt &Check = Body[Body.size() - 2];
  const HighStmt &Trap = Body.back();
  if ((Check.Kind != StmtKind::If && Check.Kind != StmtKind::IfElse) ||
      !Check.Cond || !Check.ElseBody.empty() || Check.Body.empty() ||
      stmtListFallsThrough(Check.Body) || !stmtIsTrap(Trap) ||
      Targets.count(Trap.Addr))
    return;
  std::vector<HighStmt> Work = std::move(Check.Body);
  Check.Body.clear();
  Check.Body.push_back(std::move(Body.back()));
  Body.pop_back();
  Check.Cond = invertHighCond(std::move(Check.Cond));
  Body.insert(Body.end(), std::make_move_iterator(Work.begin()),
              std::make_move_iterator(Work.end()));
}

void invertSkipGotos(HighFunc &Func) { invertSkipGotos(Func, {}); }

void invertSkipGotos(HighFunc &Func, const std::set<va_t> &DispatcherEntries) {
  // A straight-line list has no arms to rewrite. Check every child list
  // before omitting the label and variable-reader indexes.
  if (std::all_of(Func.Body.begin(), Func.Body.end(), [](const HighStmt &S) {
        return S.Kind != StmtKind::If && S.Kind != StmtKind::IfElse &&
               S.Kind != StmtKind::Goto && S.Body.empty() &&
               S.ElseBody.empty() && S.Cases.empty() && S.DefaultBody.empty() &&
               S.EHClauseBodies.empty();
      }))
    return;
  const DispatcherEntryScope Dispatched(Func.Body, DispatcherEntries);
  const FunctionLabelScope Labels(Func.Body);
  // Exception wrap builds try bodies after structureIfElse. Drop sibling
  // skip-gotos first; invert would nest the second skip into the first.
  VariableReaders Readers(Func.Body);
  dropDuplicateSkipGotosNested(Func.Body, Labels.targets(), Readers);
  foldJoinValueGotoChainNested(Func.Body);
  invertExternalSkipGotoNested(Func.Body);
  foldSameTargetSkipGotoNested(Func.Body);
  flattenElseGotoNextLabelNested(Func.Body);
  foldThenSkipOverNested(Func.Body);
  inlineSmallExclusiveJoinNested(Func.Body, Func.Body);
  invertSkipGotosGuarded(Func.Body);
  dropImpliedInnerCondsNested(Func.Body);
  dropImpliedFallthroughCondsNested(Func.Body);
  // Peeling `!p || !IsKind || !q` down to `!q` can expose a skip-goto that
  // invertExternal already missed. Fold that now so later work stays reachable.
  invertExternalSkipGotoNested(Func.Body);
  flattenElseGotoNextLabelNested(Func.Body);
  foldThenSkipOverNested(Func.Body);
  inlineSmallExclusiveJoinNested(Func.Body, Func.Body);
  preferPositiveIfElseNested(Func.Body);
  if (!Func.Params.empty()) {
    const auto &Parent = Func.Params.front().Type;
    if (Parent && Parent->Kind == NdTypeKind::Ptr && Parent->Pointee &&
        Parent->Pointee->Kind == NdTypeKind::Struct)
      rewriteGuardedCallThis(Func.Body);
  }
  hoistIdenticalIfElseSuffixesNested(Func.Body, enteredAddresses(Func.Body));
  trapArmsAsGuardClausesNested(Func.Body, enteredAddresses(Func.Body));
}

// Keep a no-op hook so session-destroy crashes can be A/B tested without
// unlinking callers. The guarded invert above is the live implementation.

//===----------------------------------------------------------------------===//
// structureIfElse helpers
//===----------------------------------------------------------------------===//

struct ElseTargetInfo {
  va_t Target = 0;
  size_t GotoIdx = 0;
  bool HasEarlyReturn = false;
  size_t ReturnIdx = SIZE_MAX;
  std::vector<size_t> FallthroughIndices;
};

/// Scan forward from \p NextI to find the else branch target.  When the
/// statements between the if and the else-goto contain a return, the
/// HasEarlyReturn flag and FallthroughIndices are populated.
static ElseTargetInfo findElseTarget(const std::vector<HighStmt> &Body,
                                     size_t NextI, va_t IfTarget,
                                     size_t TargetIndex) {
  ElseTargetInfo Info;
  if (Body[NextI].Kind == StmtKind::Goto) {
    Info.Target = Body[NextI].GotoTarget;
    Info.GotoIdx = NextI;
    return Info;
  }

  for (size_t K = NextI; K < Body.size() && K != TargetIndex; ++K) {
    auto &S = Body[K];
    if (S.Kind == StmtKind::While || S.Kind == StmtKind::If)
      break;
    if (S.Kind == StmtKind::Goto) {
      Info.Target = S.GotoTarget;
      Info.GotoIdx = K;
      break;
    }
    bool IsFallthrough = S.IsPhiCopy || (S.Addr != 0 && S.Addr < IfTarget) ||
                         S.Kind == StmtKind::Return;
    if (IsFallthrough) {
      Info.FallthroughIndices.push_back(K);
      if (S.Kind == StmtKind::Return) {
        Info.HasEarlyReturn = true;
        Info.ReturnIdx = K;
        break;
      }
    }
  }
  return Info;
}

struct StmtCollectResult {
  size_t Start = SIZE_MAX, End = SIZE_MAX;
};

static size_t findTargetIndex(AddrMap &AM, va_t Target) {
  auto It = AM.Idx.find(Target);
  if (It != AM.Idx.end())
    return It->second;
  if (IfElseFunctionStarts && IfElseFunctionStarts->count(Target))
    return SIZE_MAX;
  AM.ensureSorted();
  auto LB = std::lower_bound(AM.Sorted.begin(), AM.Sorted.end(),
                             std::make_pair(Target, size_t(0)));
  return LB != AM.Sorted.end() && LB->first - Target <= 16 ? LB->second
                                                           : SIZE_MAX;
}

/// When PHIs were peeled off a Med block, the first surviving statement may
/// sit a few instructions after the COND_BR target. Map that target to the
/// earliest statement still inside the block.
static size_t findTargetIndexOrBlock(AddrMap &AM, va_t Target,
                                     const std::vector<HighStmt> &Body,
                                     const MedFunc *Med) {
  const size_t Exact = findTargetIndex(AM, Target);
  if (Exact != SIZE_MAX)
    return Exact;
  if (!Med || !Target || Target == InvalidVA ||
      (IfElseFunctionStarts && IfElseFunctionStarts->count(Target)))
    return SIZE_MAX;
  const MedBlock *Block = nullptr;
  va_t BlockEnd = 0;
  for (const auto &Candidate : Med->Blocks) {
    const va_t Start =
        Candidate.StartAddr
            ? Candidate.StartAddr
            : (Candidate.Ops.empty() ? 0 : Candidate.Ops.front().Addr);
    if (Start != Target)
      continue;
    Block = &Candidate;
    BlockEnd =
        Candidate.Ops.empty() ? Start + 1 : Candidate.Ops.back().Addr + 1;
    break;
  }
  if (!Block)
    return SIZE_MAX;
  size_t Best = SIZE_MAX;
  va_t BestAddr = 0;
  for (size_t I = 0; I < Body.size(); ++I) {
    const va_t Address = AddrMap::entryAddress(Body[I]);
    if (!Address || Address < Target || Address >= BlockEnd)
      continue;
    if (Best == SIZE_MAX || Address < BestAddr) {
      Best = I;
      BestAddr = Address;
    }
  }
  return Best;
}

static bool stmtIsAssignLike(const HighStmt &S) {
  return S.Kind == StmtKind::Assign || S.Kind == StmtKind::Nop ||
         S.Kind == StmtKind::Block || S.Kind == StmtKind::Goto;
}

/// Locate a run without copying its nested statement trees. Ownership must be
/// established before moving any of its statements into a branch.
static StmtCollectResult
collectStmtsForTarget(const std::vector<HighStmt> &Body, AddrMap &AM,
                      va_t Target, va_t Merge) {
  StmtCollectResult Result;
  const size_t StartIdx = findTargetIndex(AM, Target);
  if (StartIdx == SIZE_MAX)
    return Result;
  Result.Start = StartIdx;
  for (size_t K = StartIdx; K < Body.size(); ++K) {
    auto &S = Body[K];
    const va_t Entry = AddrMap::entryAddress(S);
    if (Merge != 0 && Entry != 0 && Entry >= Merge)
      break;
    Result.End = K + 1;
    if (S.Kind == StmtKind::Return || S.Kind == StmtKind::Goto)
      break;
  }
  return Result;
}

static bool endsWithTransfer(const HighStmt &S) {
  return S.Kind == StmtKind::Goto || S.Kind == StmtKind::Return ||
         S.Kind == StmtKind::Break || S.Kind == StmtKind::Continue;
}

template <typename F> static void walkStatementTree(const HighStmt &S, F &&Fn) {
  Fn(S);
  walkStmts(S.Body, Fn);
  walkStmts(S.ElseBody, Fn);
  for (const auto &Case : S.Cases)
    walkStmts(Case.Body, Fn);
  walkStmts(S.DefaultBody, Fn);
  for (const auto &Clause : S.EHClauseBodies)
    walkStmts(Clause, Fn);
}

/// Moving a shared label into one branch would hide another incoming edge.
/// Preserve its original goto instead of cloning and retaining the target tree.
static bool ownsRunHighIR(const std::vector<HighStmt> &Body, AddrMap &AM,
                          StmtCollectResult Run, size_t Owner) {
  if (Run.Start == SIZE_MAX || Run.End == SIZE_MAX || Run.Start <= Owner ||
      Run.Start >= Run.End)
    return false;
  if (Run.Start != Owner + 1 && !endsWithTransfer(Body[Run.Start - 1]))
    return false;

  auto Contains = [&](va_t Address) {
    const size_t Index = findTargetIndex(AM, Address);
    return Index >= Run.Start && Index < Run.End;
  };
  std::set<va_t> ExternalTargets;
  if (IfElseDispatcherEntries)
    ExternalTargets.insert(IfElseDispatcherEntries->begin(),
                           IfElseDispatcherEntries->end());
  for (size_t K = 0; K < Body.size(); ++K) {
    if (K == Owner || (K >= Run.Start && K < Run.End))
      continue;
    bool HasEntry = false;
    auto Check = [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Goto && S.GotoTarget &&
          S.GotoTarget != InvalidVA) {
        if (Contains(S.GotoTarget))
          HasEntry = true;
        ExternalTargets.insert(S.GotoTarget);
      }
    };
    walkStatementTree(Body[K], Check);
    if (HasEntry)
      return false;
  }
  std::set<va_t> OwnerTargets;
  walkStatementTree(Body[Owner], [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto && S.GotoTarget && S.GotoTarget != InvalidVA)
      OwnerTargets.insert(S.GotoTarget);
  });
  for (size_t K = Run.Start; K < Run.End; ++K) {
    bool Blocked = false;
    walkStatementTree(Body[K], [&](const HighStmt &S) {
      if (!S.Addr || S.Addr == InvalidVA)
        return;
      if (ExternalTargets.count(S.Addr))
        Blocked = true;
      if (OwnerTargets.count(S.Addr) &&
          (Run.Start == Owner + 1 || &S != &Body[Run.Start]))
        Blocked = true;
    });
    if (Blocked)
      return false;
  }
  return true;
}

static bool ownsRun(const std::vector<HighStmt> &Body, AddrMap &AM,
                    StmtCollectResult Run, size_t Owner, const MedFunc *Med) {
  if (!ownsRunHighIR(Body, AM, Run, Owner))
    return false;
  if (Med) {
    auto Contains = [&](va_t Address) {
      const size_t Index = findTargetIndex(AM, Address);
      return Index >= Run.Start && Index < Run.End;
    };
    // A loop header can have several incoming edges wholly inside this run.
    // Require exact current ownership of each predecessor's last operation;
    // an absent or externally repeated address cannot prove an internal edge.
    std::unordered_map<va_t, unsigned> AddressOwners;
    bool HaveAddressOwners = false;
    auto OwnsPredecessor = [&](int PredId, const MedBlock &Block,
                               bool IsEntry) {
      if (PredId < 0 || static_cast<size_t>(PredId) >= Med->Blocks.size())
        return false;
      const auto &Pred = Med->Blocks[PredId];
      if (Pred.Id != PredId || Pred.Ops.empty() ||
          std::find(Pred.Succs.begin(), Pred.Succs.end(), Block.Id) ==
              Pred.Succs.end())
        return false;
      const va_t Address = Pred.Ops.back().Addr;
      if (!Address || Address == InvalidVA)
        return false;
      if (!HaveAddressOwners) {
        for (size_t K = 0; K < Body.size(); ++K) {
          const unsigned Scope = K >= Run.Start && K < Run.End ? 1
                                 : K == Owner                  ? 2
                                                               : 4;
          walkStatementTree(Body[K], [&](const HighStmt &S) {
            if (S.Addr && S.Addr != InvalidVA)
              AddressOwners[S.Addr] |= Scope;
          });
        }
        HaveAddressOwners = true;
      }
      auto It = AddressOwners.find(Address);
      return It != AddressOwners.end() &&
             (It->second == 1 ||
              (IsEntry && Address == Body[Owner].Addr && It->second == 2));
    };
    for (const auto &Block : Med->Blocks) {
      const va_t Start = Block.StartAddr
                             ? Block.StartAddr
                             : (Block.Ops.empty() ? 0 : Block.Ops.front().Addr);
      if (!Contains(Start))
        continue;
      if (!Block.ExceptionalPreds.empty())
        return false;
      if (Block.Preds.size() > 1) {
        if (Block.Id < 0 ||
            static_cast<size_t>(Block.Id) >= Med->Blocks.size() ||
            &Med->Blocks[Block.Id] != &Block)
          return false;
        const bool IsEntry = findTargetIndex(AM, Start) == Run.Start;
        for (int Pred : Block.Preds)
          if (!OwnsPredecessor(Pred, Block, IsEntry))
            return false;
      }
    }
  }
  return true;
}

/// Invert-skip may stop before L when an outsider still jumps into the
/// range (for example, a goto from a sibling path into the join).
/// Find the goto destination of the block starting at \p Target.
static va_t findGotoDestination(const std::vector<HighStmt> &Body,
                                const AddrMap &AM, va_t Target) {
  auto It = AM.Idx.find(Target);
  if (It == AM.Idx.end())
    return 0;
  for (size_t K = It->second; K < Body.size(); ++K) {
    if (Body[K].Kind == StmtKind::Goto)
      return Body[K].GotoTarget;
    if (Body[K].Kind == StmtKind::Return)
      return 0;
  }
  return 0;
}

/// Infer the merge target from if/else goto destinations.
static va_t inferMergeTarget(va_t IfTarget, va_t IfDest, va_t ElseTarget,
                             va_t ElseDest) {
  if (IfDest != 0 && IfDest == ElseDest)
    return IfDest;
  if (IfDest == ElseTarget)
    return ElseTarget;
  if (ElseDest == IfTarget)
    return IfTarget;
  if (IfDest == 0 && ElseTarget != 0 && ElseTarget > IfTarget)
    return ElseTarget;
  return 0;
}

/// Strip a trailing goto that jumps to \p MergeTarget.  A goto other jumps
/// land on (a lone `jmp` block) leaves an empty block for its label: reached
/// there, the arm still falls through to \p MergeTarget as the goto did.
static void trimMergeGoto(std::vector<HighStmt> &Body, va_t MergeTarget) {
  if (Body.empty() || Body.back().Kind != StmtKind::Goto ||
      Body.back().GotoTarget != MergeTarget)
    return;
  HighStmt &Jump = Body.back();
  const bool Entered =
      Jump.Addr && Jump.Addr != InvalidVA &&
      (Body.size() == 1 || Body[Body.size() - 2].Addr != Jump.Addr) &&
      IfElseFunctionBody &&
      enteredAddresses(*IfElseFunctionBody).count(Jump.Addr);
  if (!Entered) {
    Body.pop_back();
    return;
  }
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = Jump.Addr;
  Jump = std::move(Anchor);
}

static bool stmtListFallsThrough(const std::vector<HighStmt> &Body);

static bool stmtFallsThrough(const HighStmt &S) {
  switch (S.Kind) {
  case StmtKind::Goto:
  case StmtKind::Return:
  case StmtKind::Break:
  case StmtKind::Continue:
    return false;
  case StmtKind::IfElse:
    return stmtListFallsThrough(S.Body) || stmtListFallsThrough(S.ElseBody);
  default:
    return true;
  }
}

static bool stmtListFallsThrough(const std::vector<HighStmt> &Body) {
  return Body.empty() || stmtFallsThrough(Body.back());
}

static bool ifBodyIsOnlyGoto(const std::vector<HighStmt> &Body) {
  return !Body.empty() && Body.back().Kind == StmtKind::Goto &&
         std::all_of(Body.begin(), Body.end() - 1,
                     [](const HighStmt &S) { return S.IsPhiCopy; });
}

/// Every path in \p Body ends at the same `goto Join` (no fallthrough, return,
/// or competing transfer). Used for
/// `if (c) { work; goto Join; } elseWork; Join:` — not invert-skip.
static va_t uniqueExitGoto(const std::vector<HighStmt> &Body) {
  if (Body.empty() || stmtListFallsThrough(Body))
    return 0;
  va_t Join = 0;
  bool Ok = true;
  auto Check = [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Return || S.Kind == StmtKind::Break ||
        S.Kind == StmtKind::Continue)
      Ok = false;
    if (S.Kind != StmtKind::Goto)
      return;
    if (!S.GotoTarget || S.GotoTarget == InvalidVA)
      Ok = false;
    else if (!Join)
      Join = S.GotoTarget;
    else if (S.GotoTarget != Join)
      Ok = false;
  };
  for (const HighStmt &S : Body)
    walkStatementTree(S, Check);
  return Ok ? Join : 0;
}

/// One statement whose every path is `goto Join`. An If that can fall through
/// is not a closed else arm when control still skips to a sibling.
static va_t uniqueExitGotoOne(const HighStmt &S) {
  if (S.Kind == StmtKind::Goto)
    return S.GotoTarget && S.GotoTarget != InvalidVA ? S.GotoTarget : 0;
  if (S.Kind == StmtKind::IfElse) {
    const va_t ThenJ = uniqueExitGoto(S.Body);
    const va_t ElseJ = uniqueExitGoto(S.ElseBody);
    return ThenJ && ThenJ == ElseJ ? ThenJ : 0;
  }
  return 0;
}

/// Else arm of `if (c) goto Else; then; goto Join; Else: ...; Join:`.
/// Stop at one closed IfElse or a straight-line run ending at `goto Join`.
/// Do not walk past a fallthrough If (that sibling owns the rest).
static size_t findDiamondElseEnd(const std::vector<HighStmt> &Body,
                                 size_t TargetIndex, size_t JoinIdx,
                                 va_t Join) {
  if (!Join || Join == InvalidVA || TargetIndex >= Body.size() ||
      TargetIndex > JoinIdx)
    return SIZE_MAX;
  for (size_t K = TargetIndex; K < JoinIdx && K < Body.size(); ++K) {
    const HighStmt &S = Body[K];
    if (S.Kind == StmtKind::Goto)
      return S.GotoTarget == Join ? K + 1 : SIZE_MAX;
    if (S.Kind == StmtKind::IfElse)
      return uniqueExitGotoOne(S) == Join ? K + 1 : SIZE_MAX;
    if (S.Kind == StmtKind::If || S.Kind == StmtKind::While ||
        S.Kind == StmtKind::Switch || S.Kind == StmtKind::CxxTry ||
        S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::ItaniumTry)
      return SIZE_MAX;
  }
  return SIZE_MAX;
}

/// Else of `if (c) { work; goto Join; } elsework; Join:`. Straight-line only.
/// A sibling If/IfElse owns the rest and is not this else.
static size_t findSkipOverElseEnd(const std::vector<HighStmt> &Body,
                                  size_t NextI, size_t JoinIdx, va_t Join) {
  if (!Join || Join == InvalidVA || NextI >= Body.size() || NextI >= JoinIdx)
    return SIZE_MAX;
  for (size_t K = NextI; K < JoinIdx && K < Body.size(); ++K) {
    const HighStmt &S = Body[K];
    if (S.Kind == StmtKind::Goto)
      return S.GotoTarget == Join ? K + 1 : SIZE_MAX;
    if (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse ||
        S.Kind == StmtKind::While || S.Kind == StmtKind::Switch ||
        S.Kind == StmtKind::CxxTry || S.Kind == StmtKind::SEHTry ||
        S.Kind == StmtKind::ItaniumTry || S.Kind == StmtKind::Return ||
        S.Kind == StmtKind::Break || S.Kind == StmtKind::Continue)
      return SIZE_MAX;
  }
  return JoinIdx;
}

/// Pop `goto Join` only along the trailing spine. A non-final `if` still
/// needs its goto so it does not fall into the next sibling.
static void trimJoinGotos(std::vector<HighStmt> &Body, va_t Join) {
  if (!Join || Join == InvalidVA)
    return;
  trimMergeGoto(Body, Join);
  if (Body.empty())
    return;
  HighStmt &Last = Body.back();
  if (Last.Kind == StmtKind::IfElse) {
    trimJoinGotos(Last.Body, Join);
    trimJoinGotos(Last.ElseBody, Join);
  } else if (Last.Kind == StmtKind::If) {
    trimJoinGotos(Last.Body, Join);
  }
}

static bool rangeHasLoop(const std::vector<HighStmt> &Body, size_t Begin,
                         size_t End) {
  for (size_t K = Begin; K < End; ++K)
    if (Body[K].Kind == StmtKind::While)
      return true;
  return false;
}

/// Skip edge of a MSVC null-check / predicate chain: PHI copies, empty
/// labels, undef clobbers, and scalar copies/casts of already-live values.
/// Those arms only exist so the fallthrough can meet `elseWork`.
static bool exprIsScalarMove(const HighExpr *E, bool AllowConst) {
  if (!E)
    return false;
  switch (E->Kind) {
  case ExprKind::Undef:
  case ExprKind::Var:
    return true;
  case ExprKind::Const:
    return AllowConst;
  case ExprKind::Cast:
  case ExprKind::BitCast:
  case ExprKind::UnaryOp:
    return !E->Operands.empty() && exprIsScalarMove(E->Operands[0].get(), true);
  default:
    return false;
  }
}

static bool armIsSkippable(const std::vector<HighStmt> &Arm) {
  return std::all_of(Arm.begin(), Arm.end(), [](const HighStmt &S) {
    if (S.Kind == StmtKind::Nop || S.Kind == StmtKind::Block)
      return true;
    return S.Kind == StmtKind::Assign && exprIsScalarMove(S.Val.get(), false);
  });
}

/// `if (c) { clobbers; goto L; }` — PHI copies, undefs, or scalar moves.
static bool bodyIsSkipGoto(const std::vector<HighStmt> &Body) {
  return !Body.empty() && Body.back().Kind == StmtKind::Goto &&
         Body.back().GotoTarget && Body.back().GotoTarget != InvalidVA &&
         std::all_of(Body.begin(), Body.end() - 1, [](const HighStmt &S) {
           if (S.Kind == StmtKind::Nop || S.Kind == StmtKind::Block)
             return true;
           return S.Kind == StmtKind::Assign &&
                  exprIsScalarMove(S.Val.get(), S.IsPhiCopy);
         });
}

static bool bodyWorkGotoJoin(const std::vector<HighStmt> &Body, va_t Join) {
  return !ifBodyIsOnlyGoto(Body) && !Body.empty() &&
         Body.back().Kind == StmtKind::Goto && Body.back().GotoTarget == Join &&
         Join && Join != InvalidVA;
}

static va_t uniqueNestedGoto(const HighStmt &S) {
  va_t Join = 0;
  bool Ok = true;
  bool Saw = false;
  walkStatementTree(S, [&](const HighStmt &T) {
    if (T.Kind != StmtKind::Goto)
      return;
    if (!T.GotoTarget || T.GotoTarget == InvalidVA) {
      Ok = false;
      return;
    }
    if (!Saw) {
      Join = T.GotoTarget;
      Saw = true;
    } else if (T.GotoTarget != Join) {
      Ok = false;
    }
  });
  return Ok && Saw ? Join : 0;
}

static bool sameMedVar(const MedVar &A, const MedVar &B) {
  return A.Kind == B.Kind && A.Id == B.Id && A.SSAVer == B.SSAVer;
}

// HighIR shares subexpressions, and substituting assigned values into a
// condition (composeWorkAssigns) shares them heavily.  Both walks below visit
// each shared node once; a tree walk of that DAG is exponential.
static bool exprUsesVarShared(const HighExpr *E, const MedVar &V) {
  HighExprSet Seen;
  std::vector<const HighExpr *> Work;
  if (E)
    Work.push_back(E);
  while (!Work.empty()) {
    const HighExpr *Cur = Work.back();
    Work.pop_back();
    if (!Seen.insert(Cur).second)
      continue;
    if (Cur->Kind == ExprKind::Var && sameMedVar(Cur->Var, V))
      return true;
    Cur->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  return false;
}

static bool exprUsesVar(const HighExpr *E, const MedVar &V) {
  // Most expressions are small trees. A bounded direct walk needs no visited
  // set; one that exceeds the bound may be a shared DAG and takes the
  // visit-once walk instead.
  if (!E)
    return false;
  llvm::SmallVector<const HighExpr *, 32> Work{E};
  for (unsigned Visited = 0; !Work.empty();) {
    if (++Visited > ::neverd::limits::ir::kMaxIfElseCandidateVisits)
      return exprUsesVarShared(E, V);
    const HighExpr *Cur = Work.pop_back_val();
    if (Cur->Kind == ExprKind::Var && sameMedVar(Cur->Var, V))
      return true;
    Cur->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  return false;
}

static ExprPtr replaceVarInExpr(const ExprPtr &E, const MedVar &V,
                                const ExprPtr &With) {
  std::unordered_map<const HighExpr *, ExprPtr> Replaced;
  std::function<ExprPtr(const ExprPtr &)> Replace =
      [&](const ExprPtr &X) -> ExprPtr {
    if (!X)
      return X;
    if (X->Kind == ExprKind::Var && sameMedVar(X->Var, V))
      return With;
    if (auto It = Replaced.find(X.get()); It != Replaced.end())
      return It->second;
    auto Copy = std::make_shared<HighExpr>(*X);
    for (auto &Op : Copy->Operands)
      Op = Replace(Op);
    if (Copy->IndirectTarget)
      Copy->IndirectTarget = Replace(Copy->IndirectTarget);
    Replaced.emplace(X.get(), Copy);
    return Copy;
  };
  return Replace(E);
}

/// Whether \p S reads \p V. Assigning V itself is not a read of it.
static bool stmtReadsVar(const HighStmt &S, const MedVar &V) {
  if (exprUsesVar(S.Val.get(), V) || exprUsesVar(S.Cond.get(), V) ||
      exprUsesVar(S.CallExpr.get(), V) || exprUsesVar(S.RetVal.get(), V) ||
      exprUsesVar(S.StoreAddr.get(), V) || exprUsesVar(S.StoreVal.get(), V) ||
      exprUsesVar(S.SwitchExpr.get(), V))
    return true;
  return S.Dst && S.Dst->Kind != ExprKind::Var &&
         S.Dst->Kind != ExprKind::Phi && exprUsesVar(S.Dst.get(), V);
}

/// Whether a statement of the function being structured, other than those in
/// \p Skip, reads \p V. Without a published function body only \p Local is
/// searched.
static bool functionReadsVar(const std::vector<HighStmt> &Local,
                             const MedVar &V,
                             const std::set<const HighStmt *> &Skip = {},
                             const std::vector<HighStmt> *SkipList = nullptr) {
  const std::vector<HighStmt> &Root =
      IfElseFunctionBody ? *IfElseFunctionBody : Local;
  bool Reads = false;
  auto Walk = [&](auto &&Self, const std::vector<HighStmt> &List) -> void {
    if (&List == SkipList)
      return;
    for (const HighStmt &S : List) {
      if (Reads)
        return;
      if (!Skip.count(&S) && stmtReadsVar(S, V)) {
        Reads = true;
        return;
      }
      Self(Self, S.Body);
      Self(Self, S.ElseBody);
      for (const auto &Case : S.Cases)
        Self(Self, Case.Body);
      Self(Self, S.DefaultBody);
      for (const auto &Clause : S.EHClauseBodies)
        Self(Self, Clause);
    }
  };
  Walk(Walk, Root);
  return Reads;
}

/// Whether an assignment in \p Arm defines a value that a statement of the
/// function outside \p Arm reads. Such an arm is not dead even when every
/// statement in it is a copy.
static bool armDefinesReadValue(const std::vector<HighStmt> &Arm) {
  std::set<const HighStmt *> ArmStatements;
  walkStmts(Arm, [&](const HighStmt &S) { ArmStatements.insert(&S); });
  bool Read = false;
  walkStmts(Arm, [&](const HighStmt &S) {
    MedVar Dest;
    ExprPtr Val;
    if (!Read && isValueAssign(S, Dest, Val) &&
        functionReadsVar(Arm, Dest, ArmStatements))
      Read = true;
  });
  return Read;
}

/// Whether control can leave \p Body's tree other than by falling through its
/// end: a jump to a label outside the tree, or a break or continue. Without
/// such an exit, SSA dominance keeps every reader of a value defined in the
/// tree inside it.
static bool listHasExternalExit(const std::vector<HighStmt> &Body) {
  std::set<va_t> Inside, Targets;
  bool LoopExit = false;
  walkStmts(Body, [&](const HighStmt &S) {
    if (S.Addr && S.Addr != InvalidVA)
      Inside.insert(S.Addr);
    if (S.Kind == StmtKind::Goto)
      Targets.insert(S.GotoTarget);
    LoopExit =
        LoopExit || S.Kind == StmtKind::Break || S.Kind == StmtKind::Continue;
  });
  if (LoopExit)
    return true;
  for (va_t Target : Targets)
    if (!Inside.count(Target))
      return true;
  return false;
}

/// Whether a jump of the function being structured, or of \p Local, or the
/// exception dispatcher enters the statement at \p Addr.
static bool isFunctionJumpTarget(va_t Addr,
                                 const std::vector<HighStmt> &Local) {
  if (!Addr || Addr == InvalidVA)
    return false;
  if (IfElseFunctionTargets && IfElseFunctionTargets->count(Addr))
    return true;
  return enteredAddresses(Local).count(Addr) != 0;
}

static bool isValueAssign(const HighStmt &S, MedVar &Dest, ExprPtr &Val) {
  if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
      S.Val) {
    Dest = S.Dst->Var;
    Val = S.Val;
    return true;
  }
  return false;
}

static void replaceVarInStmt(HighStmt &S, const MedVar &V,
                             const ExprPtr &With) {
  auto Repl = [&](ExprPtr &E) { E = replaceVarInExpr(E, V, With); };
  auto Apply = [&](HighStmt &T) {
    Repl(T.Cond);
    Repl(T.Dst);
    Repl(T.Val);
    Repl(T.CallExpr);
    Repl(T.RetVal);
    Repl(T.StoreAddr);
    Repl(T.StoreVal);
    Repl(T.SwitchExpr);
  };
  Apply(S);
  walkStmts(S.Body, Apply);
  walkStmts(S.ElseBody, Apply);
  walkStmts(S.DefaultBody, Apply);
  for (auto &C : S.Cases)
    walkStmts(C.Body, Apply);
  for (auto &Clause : S.EHClauseBodies)
    walkStmts(Clause, Apply);
}

static void replaceVarInStmts(std::vector<HighStmt> &Body, const MedVar &V,
                              const ExprPtr &With) {
  for (HighStmt &S : Body)
    replaceVarInStmt(S, V, With);
}

static bool isEmptyLabel(const HighStmt &S) {
  return (S.Kind == StmtKind::Nop || S.Kind == StmtKind::Block) &&
         S.Body.empty() && S.ElseBody.empty();
}

static bool prefixOkForChain(const HighStmt &S) {
  if (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse ||
      S.Kind == StmtKind::While || S.Kind == StmtKind::CxxTry ||
      S.Kind == StmtKind::SEHTry || S.Kind == StmtKind::Goto ||
      S.Kind == StmtKind::Return)
    return false;
  return stmtIsAssignLike(S) || S.Kind == StmtKind::Call ||
         S.Kind == StmtKind::Store || S.Kind == StmtKind::ExprStmt;
}

static const HighExpr *peelCond(const HighExpr *E) {
  unsigned Depth = 0;
  while (E &&
         Depth++ <
             ::neverd::limits::ir::kHighCFSimplifyIfElsePeelCondDepthLimit) {
    if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
        !E->Operands.empty() && E->Operands[0]) {
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::UnaryOp &&
        (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT) &&
        !E->Operands.empty() && E->Operands[0]) {
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
        E->Operands.size() == 2 && E->Operands[0] && E->Operands[1] &&
        E->Operands[1]->Kind == ExprKind::Const &&
        E->Operands[1]->ConstVal == 0) {
      E = E->Operands[0].get();
      continue;
    }
    break;
  }
  return E;
}

static bool isZeroConst(const HighExpr *E) {
  E = peelCond(E);
  return E && E->Kind == ExprKind::Const && E->ConstVal == 0;
}

/// Whether \p E is zero or one: a comparison or a Boolean operation.
static bool isTruthValue(const HighExpr *E) {
  if (!E)
    return false;
  if (E->Kind == ExprKind::UnaryOp)
    return E->Op == NdOp::BOOL_NOT;
  if (E->Kind != ExprKind::BinOp)
    return false;
  switch (E->Op) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
    return true;
  default:
    return false;
  }
}

static bool integerLike(const TypeRef &Type) {
  return Type &&
         (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr);
}

/// Look through the conversions that keep zero apart from every other
/// value: an extension, a same-width reinterpretation, a widening integer
/// cast, a view of all of a value's bytes, and any narrowing of a value that
/// is zero or one. Another truncation can make a nonzero value zero, and a
/// conversion between an integer and a floating value can make a nonzero
/// fraction zero, so a test of what they convert is a different test.
static const HighExpr *peelTruth(const HighExpr *E) {
  unsigned Depth = 0;
  while (E &&
         Depth++ <
             ::neverd::limits::ir::kHighCFSimplifyIfElsePeelCondDepthLimit) {
    if (E->Operands.empty() || !E->Operands[0] || !E->Type ||
        !E->Operands[0]->Type)
      break;
    const HighExpr *In = E->Operands[0].get();
    const unsigned Bytes = E->Type->Size;
    const unsigned InBytes = In->Type->Size;
    const bool Narrowing = Bytes < InBytes && Bytes && isTruthValue(In);
    if (E->Kind == ExprKind::BitCast && Bytes == InBytes) {
      E = In;
      continue;
    }
    if (E->Kind == ExprKind::UnaryOp &&
        (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT) &&
        Bytes >= InBytes) {
      E = In;
      continue;
    }
    if (E->Kind == ExprKind::Cast && integerLike(E->Type) &&
        integerLike(In->Type) && (Bytes >= InBytes || Narrowing)) {
      E = In;
      continue;
    }
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
        E->Operands.size() == 2 && E->Operands[1] &&
        E->Operands[1]->Kind == ExprKind::Const &&
        E->Operands[1]->ConstVal == 0 && (Bytes == InBytes || Narrowing)) {
      E = In;
      continue;
    }
    break;
  }
  return E;
}

static bool condAsZeroTest(const HighExpr *E, const HighExpr *&Val,
                           bool &NonZero) {
  E = peelTruth(E);
  bool Neg = false;
  if (E && E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
      !E->Operands.empty() && E->Operands[0]) {
    Neg = true;
    E = peelTruth(E->Operands[0].get());
  }
  if (E && E->Kind == ExprKind::Call) {
    if (!Neg)
      return false;
    Val = E;
    NonZero = false;
    return true;
  }
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
    return false;
  const HighExpr *Lhs = E->Operands[0].get();
  const HighExpr *Rhs = E->Operands[1].get();
  if (isZeroConst(Rhs))
    Val = peelTruth(Lhs);
  else if (isZeroConst(Lhs))
    Val = peelTruth(Rhs);
  else
    return false;
  if (E->Op == NdOp::INT_EQUAL)
    NonZero = Neg;
  else if (E->Op == NdOp::INT_NOTEQUAL)
    NonZero = !Neg;
  else
    return false;
  return Val != nullptr;
}

/// A loose match: equal up to conversions, truncations included, and up to
/// a field's position. It over-approximates what a write may reach, so a
/// kill check can use it; it never proves two tests equal (sameTruth does).
static bool condStructEq(const HighExpr *A, const HighExpr *B,
                         bool SameTempId = false) {
  A = peelCond(A);
  B = peelCond(B);
  if (A == B)
    return true;
  const HighExpr *VA = nullptr;
  const HighExpr *VB = nullptr;
  bool NonZeroA = false;
  bool NonZeroB = false;
  if (condAsZeroTest(A, VA, NonZeroA) && condAsZeroTest(B, VB, NonZeroB))
    return NonZeroA == NonZeroB && condStructEq(VA, VB, SameTempId);
  if (!A || !B || A->Kind != B->Kind || A->Op != B->Op)
    return false;
  if (A->Kind == ExprKind::Var || A->Kind == ExprKind::Phi) {
    // Same Temp.Id with different SSA can be loads of different fields
    // (MedIR reuses the temp). Only match exact SSA; compose loads first.
    return sameMedVar(A->Var, B->Var);
  }
  if (A->Kind == ExprKind::Undef)
    return A->structuralEq(*B);
  if (A->Kind == ExprKind::Const)
    return A->ConstVal == B->ConstVal;
  // Two call nodes are two evaluations that may return different values; a
  // shared node (one call composed into both tests) already matched above.
  if (A->Kind == ExprKind::Call || A->SourceObservedLoad ||
      B->SourceObservedLoad)
    return false;
  if (A->Operands.size() != B->Operands.size())
    return false;
  for (size_t I = 0; I < A->Operands.size(); ++I)
    if (!condStructEq(A->Operands[I].get(), B->Operands[I].get(), SameTempId))
      return false;
  return true;
}

/// Whether two values, evaluated in the same state, are equal. Every
/// attribute that selects a value counts: a field's position, a width, the
/// type a cast or a reinterpretation gives and an intrinsic's identity. Two
/// calls are two evaluations, and a read the source observes is one.
static bool sameValue(const HighExpr *A, const HighExpr *B) {
  if (A == B)
    return A != nullptr;
  if (!A || !B || A->Kind != B->Kind || A->Op != B->Op ||
      static_cast<bool>(A->Type) != static_cast<bool>(B->Type) ||
      (A->Type && A->Type->Size != B->Type->Size) || A->SourceObservedLoad ||
      B->SourceObservedLoad || A->MemoryOrdering != B->MemoryOrdering ||
      A->MemoryAddressSpace != B->MemoryAddressSpace ||
      A->IntrinsicId != B->IntrinsicId ||
      A->IntrinsicOutputs != B->IntrinsicOutputs ||
      static_cast<bool>(A->IndirectTarget) !=
          static_cast<bool>(B->IndirectTarget))
    return false;
  switch (A->Kind) {
  case ExprKind::Var:
  case ExprKind::Phi:
    return sameMedVar(A->Var, B->Var);
  case ExprKind::Const:
    return A->ConstVal == B->ConstVal;
  case ExprKind::Call:
  case ExprKind::Store:
    return false;
  case ExprKind::Undef:
  case ExprKind::EntryRegister:
  case ExprKind::IncomingStack:
    return A->structuralEq(*B);
  case ExprKind::Field:
    if (A->ConstVal != B->ConstVal)
      return false;
    break;
  case ExprKind::Cast:
    if (static_cast<bool>(A->CastTo) != static_cast<bool>(B->CastTo) ||
        (A->CastTo && A->CastTo->str() != B->CastTo->str()))
      return false;
    break;
  case ExprKind::BitCast:
  case ExprKind::Record:
    if (!A->Type || A->Type->str() != B->Type->str())
      return false;
    break;
  default:
    break;
  }
  if (A->Operands.size() != B->Operands.size())
    return false;
  for (size_t I = 0; I < A->Operands.size(); ++I)
    if (!sameValue(A->Operands[I].get(), B->Operands[I].get()))
      return false;
  return true;
}

/// Whether two tests, evaluated in the same state, agree: equal values
/// tested alike, read through only the conversions that keep zero apart.
/// `&&`, `||` and `!` read their operands' truth alone.
static bool sameTruth(const HighExpr *A, const HighExpr *B) {
  A = peelTruth(A);
  B = peelTruth(B);
  if (A == B)
    return A != nullptr;
  const HighExpr *VA = nullptr;
  const HighExpr *VB = nullptr;
  bool NonZeroA = false;
  bool NonZeroB = false;
  if (condAsZeroTest(A, VA, NonZeroA) && condAsZeroTest(B, VB, NonZeroB))
    return NonZeroA == NonZeroB && sameTruth(VA, VB);
  if (!A || !B || A->Kind != B->Kind || A->Op != B->Op)
    return false;
  if ((A->Kind == ExprKind::BinOp || A->Kind == ExprKind::UnaryOp) &&
      (A->Op == NdOp::BOOL_AND || A->Op == NdOp::BOOL_OR ||
       A->Op == NdOp::BOOL_XOR || A->Op == NdOp::BOOL_NOT) &&
      A->Operands.size() == B->Operands.size()) {
    for (size_t I = 0; I < A->Operands.size(); ++I)
      if (!sameTruth(A->Operands[I].get(), B->Operands[I].get()))
        return false;
    return true;
  }
  return sameValue(A, B);
}

static const HighExpr *firstCallInExpr(const HighExpr *E) {
  if (!E)
    return nullptr;
  if (E->Kind == ExprKind::Call)
    return E;
  for (const auto &Op : E->Operands)
    if (const HighExpr *Call = firstCallInExpr(Op.get()))
      return Call;
  return nullptr;
}

static bool firstVarInExpr(const HighExpr *E, MedVar &Out) {
  if (!E)
    return false;
  if (E->Kind == ExprKind::Var) {
    Out = E->Var;
    return true;
  }
  for (const auto &Op : E->Operands)
    if (firstVarInExpr(Op.get(), Out))
      return true;
  return false;
}

/// Call that feeds `if (v == 0) goto`, walking assign-like reaching defs
/// through unknown `?Op?` wrappers and leftover cmp temps.
static const HighExpr *reachingPredCall(const std::vector<HighStmt> &Body,
                                        size_t IfI) {
  if (IfI >= Body.size() || !Body[IfI].Cond)
    return nullptr;
  if (const HighExpr *Call = firstCallInExpr(Body[IfI].Cond.get()))
    return Call;
  MedVar Wanted;
  if (!firstVarInExpr(Body[IfI].Cond.get(), Wanted))
    return nullptr;
  for (size_t K = IfI; K > 0;) {
    --K;
    if (!prefixOkForChain(Body[K]))
      break;
    MedVar Dest;
    ExprPtr Assigned;
    if (!isValueAssign(Body[K], Dest, Assigned) || !Assigned ||
        !sameMedVar(Dest, Wanted))
      continue;
    if (const HighExpr *Call = firstCallInExpr(Assigned.get()))
      return Call;
    if (!firstVarInExpr(Assigned.get(), Wanted))
      break;
  }
  return nullptr;
}

/// Nearest call-assign before \p IfI. Does not require the dest SSA to
/// match the cond temp; leftover `v = (call ?Op? 0)` copies often differ.
static const HighExpr *precedingPredCall(const std::vector<HighStmt> &Body,
                                         size_t IfI) {
  for (size_t K = IfI; K > 0;) {
    --K;
    if (!prefixOkForChain(Body[K]))
      break;
    MedVar Dest;
    ExprPtr Assigned;
    if (!isValueAssign(Body[K], Dest, Assigned) || !Assigned)
      continue;
    if (Assigned->Kind == ExprKind::Call)
      return Assigned.get();
    if (const HighExpr *Call = firstCallInExpr(Assigned.get()))
      return Call;
  }
  return nullptr;
}

static const HighExpr *peelFieldPath(const HighExpr *E,
                                     std::vector<uint64_t> &Offs) {
  unsigned Depth = 0;
  while (
      E &&
      Depth++ <
          ::neverd::limits::ir::kHighCFSimplifyIfElsePeelFieldPathDepthLimit) {
    E = peelCond(E);
    if (!E || E->SourceObservedLoad)
      return nullptr;
    if (E->Kind == ExprKind::Load && !E->Operands.empty() && E->Operands[0]) {
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_ADD &&
        E->Operands.size() == 2 && E->Operands[0] && E->Operands[1]) {
      if (E->Operands[1]->Kind == ExprKind::Const) {
        Offs.push_back(E->Operands[1]->ConstVal);
        E = E->Operands[0].get();
        continue;
      }
      if (E->Operands[0]->Kind == ExprKind::Const) {
        Offs.push_back(E->Operands[0]->ConstVal);
        E = E->Operands[1].get();
        continue;
      }
    }
    break;
  }
  return peelCond(E);
}

static bool sameFieldPath(const HighExpr *A, const HighExpr *B) {
  std::vector<uint64_t> PA;
  std::vector<uint64_t> PB;
  const HighExpr *BA = peelFieldPath(A, PA);
  const HighExpr *BB = peelFieldPath(B, PB);
  if (!BA || !BB || PA.empty() || PA != PB)
    return false;
  if (condStructEq(BA, BB))
    return true;
  return (BA->Kind == ExprKind::Var || BA->Kind == ExprKind::Phi) &&
         (BB->Kind == ExprKind::Var || BB->Kind == ExprKind::Phi) &&
         BA->Var.Kind == MedVar::Param && BB->Var.Kind == MedVar::Param &&
         BA->Var.Id == BB->Var.Id;
}

/// The base of a field read and its path: each load's width and each
/// constant displacement, outermost first. Only same-width conversions are
/// looked through along an address; an extension may change it.
static const HighExpr *
peelFieldRead(const HighExpr *E, std::vector<std::pair<bool, uint64_t>> &Path) {
  unsigned Depth = 0;
  E = peelTruth(E);
  while (
      E &&
      Depth++ <
          ::neverd::limits::ir::kHighCFSimplifyIfElsePeelFieldPathDepthLimit) {
    if (E->SourceObservedLoad)
      return nullptr;
    if (E->Kind == ExprKind::Load && !E->Operands.empty() && E->Operands[0] &&
        E->Type) {
      Path.emplace_back(true, E->Type->Size);
      E = E->Operands[0].get();
    } else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_ADD &&
               E->Operands.size() == 2 && E->Operands[0] && E->Operands[1] &&
               (E->Operands[0]->Kind == ExprKind::Const) !=
                   (E->Operands[1]->Kind == ExprKind::Const)) {
      const bool ConstFirst = E->Operands[0]->Kind == ExprKind::Const;
      Path.emplace_back(false, E->Operands[ConstFirst ? 0 : 1]->ConstVal);
      E = E->Operands[ConstFirst ? 1 : 0].get();
    } else if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
               !E->Operands.empty() && E->Operands[0] && E->Type &&
               E->Operands[0]->Type &&
               E->Type->Size == E->Operands[0]->Type->Size) {
      E = E->Operands[0].get();
    } else {
      break;
    }
  }
  return E;
}

/// Whether two reads load the same bytes: loads of equal widths along equal
/// displacements from one base. Whether memory changed between them is the
/// caller's question.
static bool sameFieldRead(const HighExpr *A, const HighExpr *B) {
  std::vector<std::pair<bool, uint64_t>> PA;
  std::vector<std::pair<bool, uint64_t>> PB;
  const HighExpr *BA = peelFieldRead(A, PA);
  const HighExpr *BB = peelFieldRead(B, PB);
  if (!BA || !BB || PA.empty() || !PA.front().first || PA != PB)
    return false;
  if (sameValue(BA, BB))
    return true;
  return (BA->Kind == ExprKind::Var || BA->Kind == ExprKind::Phi) &&
         (BB->Kind == ExprKind::Var || BB->Kind == ExprKind::Phi) &&
         BA->Var.Kind == MedVar::Param && BB->Var.Kind == MedVar::Param &&
         BA->Var.Id == BB->Var.Id;
}

using FieldLoadDefs = VarKeyMap<const HighExpr *>;

static void collectFieldLoadDefs(const std::vector<HighStmt> &Body,
                                 FieldLoadDefs &Defs) {
  for (const HighStmt &S : Body) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
        S.Val->Kind == ExprKind::Load && !exprHasObservableEffect(S.Val.get()))
      Defs[varKey(S.Dst->Var)] = S.Val.get();
    collectFieldLoadDefs(S.Body, Defs);
    collectFieldLoadDefs(S.ElseBody, Defs);
    collectFieldLoadDefs(S.DefaultBody, Defs);
    for (const auto &C : S.Cases)
      collectFieldLoadDefs(C.Body, Defs);
    for (const auto &Clause : S.EHClauseBodies)
      collectFieldLoadDefs(Clause, Defs);
  }
}

static const HighExpr *asFieldLoad(const HighExpr *E,
                                   const FieldLoadDefs *Defs) {
  E = peelTruth(E);
  if (!E || !Defs)
    return E;
  if (E->Kind != ExprKind::Var && E->Kind != ExprKind::Phi)
    return E;
  auto It = Defs->find(varKey(E->Var));
  return It != Defs->end() && It->second ? It->second : E;
}

static bool impliedCondMatch(const HighExpr *Conjunct, const HighExpr *Outer,
                             bool SameTempId, const FieldLoadDefs *FieldLoads);
static std::optional<ExprPtr>
dropOrDisjunct(const ExprPtr &FalsePrefix, const ExprPtr &Inner,
               bool SameTempId = false,
               const FieldLoadDefs *FieldLoads = nullptr);

static void collectAndConjuncts(const HighExpr *E,
                                std::vector<const HighExpr *> &Out) {
  if (!E)
    return;
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::BOOL_AND &&
      E->Operands.size() == 2) {
    collectAndConjuncts(E->Operands[0].get(), Out);
    collectAndConjuncts(E->Operands[1].get(), Out);
    return;
  }
  Out.push_back(E);
}

static std::optional<ExprPtr>
dropAndPrefix(const HighExpr *Prefix, const ExprPtr &Inner,
              bool SameTempId = false,
              const FieldLoadDefs *FieldLoads = nullptr) {
  if (!Prefix || !Inner)
    return std::nullopt;
  std::vector<const HighExpr *> Head;
  std::vector<const HighExpr *> All;
  collectAndConjuncts(Prefix, Head);
  collectAndConjuncts(Inner.get(), All);
  if (Head.empty() || All.empty())
    return std::nullopt;
  std::vector<const HighExpr *> Rest;
  bool Dropped = false;
  for (const HighExpr *Conjunct : All) {
    bool Match = false;
    for (const HighExpr *Outer : Head) {
      if (impliedCondMatch(Conjunct, Outer, SameTempId, FieldLoads)) {
        Match = true;
        break;
      }
    }
    if (Match)
      Dropped = true;
    else
      Rest.push_back(Conjunct);
  }
  if (!Dropped)
    return std::nullopt;
  if (Rest.empty())
    return HighExpr::makeConst(1, 1);
  ExprPtr Out = std::make_shared<HighExpr>(*Rest[0]);
  for (size_t I = 1; I < Rest.size(); ++I)
    Out = HighExpr::makeBinop(NdOp::BOOL_AND, std::move(Out),
                              std::make_shared<HighExpr>(*Rest[I]));
  return Out;
}

static std::optional<ExprPtr>
dropAndPrefix(const ExprPtr &Prefix, const ExprPtr &Inner,
              bool SameTempId = false,
              const FieldLoadDefs *FieldLoads = nullptr) {
  return dropAndPrefix(Prefix.get(), Inner, SameTempId, FieldLoads);
}

/// Whether the conjuncts of the composed \p Test that \p Outer does not
/// imply gained no call from composing \p Original, so every prefix call
/// still runs where it did.
static bool remainderGainsNoCall(const HighExpr *Outer, const ExprPtr &Original,
                                 const ExprPtr &Test, bool SameTempId) {
  std::vector<const HighExpr *> Head, Before, After;
  collectAndConjuncts(Outer, Head);
  collectAndConjuncts(Original.get(), Before);
  collectAndConjuncts(Test.get(), After);
  if (Before.size() != After.size())
    return false;
  for (size_t I = 0; I < After.size(); ++I) {
    const bool Implied = llvm::any_of(Head, [&](const HighExpr *O) {
      return impliedCondMatch(After[I], O, SameTempId, nullptr);
    });
    if (!Implied && callOccurrences(After[I]) != callOccurrences(Before[I]))
      return false;
  }
  return true;
}

/// Whether the \p Moved prefix calls that composing \p Original placed in
/// \p Test still run once there, before anything can short-circuit them.
static bool composedCallsRunFirst(const ExprPtr &Original, const ExprPtr &Test,
                                  unsigned Moved) {
  if (!Moved)
    return true;
  std::vector<const HighExpr *> Before, After;
  collectAndConjuncts(Original.get(), Before);
  collectAndConjuncts(Test.get(), After);
  if (Moved != 1 || After.empty() || Before.size() != After.size())
    return false;
  for (size_t I = 1; I < After.size(); ++I)
    if (callOccurrences(After[I]) != callOccurrences(Before[I]))
      return false;
  return !callOccurrences(Before[0]) && callOccurrences(After[0]) == 1 &&
         callsRunUnconditionally(After[0]);
}

static bool isConstTrue(const ExprPtr &E) {
  const HighExpr *P = peelCond(E.get());
  return P && P->Kind == ExprKind::Const && P->ConstVal != 0;
}

/// Invert a compare / AND / OR tree of `== 0` / `!= 0`. Leave `x == 0 || x < 0`
/// as `BOOL_NOT` so HighC can still print `x > 0`.
static bool isEqNeTree(const HighExpr *E) {
  E = peelCond(E);
  if (!E)
    return false;
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
    return false;
  if (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL)
    return true;
  if (E->Op != NdOp::BOOL_OR && E->Op != NdOp::BOOL_AND &&
      E->Op != NdOp::INT_OR && E->Op != NdOp::INT_AND)
    return false;
  return isEqNeTree(E->Operands[0].get()) && isEqNeTree(E->Operands[1].get());
}

ExprPtr invertHighCond(ExprPtr C) {
  if (!C)
    return C;
  const HighExpr *P = peelCond(C.get());
  if (P && P->Kind == ExprKind::UnaryOp && P->Op == NdOp::BOOL_NOT &&
      !P->Operands.empty() && P->Operands[0])
    return P->Operands[0];
  if (P && P->Kind == ExprKind::BinOp && P->Operands.size() == 2 &&
      P->Operands[0] && P->Operands[1] && isEqNeTree(P)) {
    if (P->Op == NdOp::BOOL_OR || P->Op == NdOp::INT_OR)
      return HighExpr::makeBinop(NdOp::BOOL_AND, invertHighCond(P->Operands[0]),
                                 invertHighCond(P->Operands[1]));
    if (P->Op == NdOp::BOOL_AND || P->Op == NdOp::INT_AND)
      return HighExpr::makeBinop(NdOp::BOOL_OR, invertHighCond(P->Operands[0]),
                                 invertHighCond(P->Operands[1]));
    if (P->Op == NdOp::INT_EQUAL || P->Op == NdOp::INT_NOTEQUAL) {
      HighExpr Flipped = *P;
      Flipped.Op =
          P->Op == NdOp::INT_EQUAL ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL;
      return std::make_shared<HighExpr>(std::move(Flipped));
    }
  }
  return HighExpr::makeUnary(NdOp::BOOL_NOT, std::move(C));
}

static const HighExpr *condPointerValue(const HighExpr *E) {
  const HighExpr *Val = nullptr;
  bool NonZero = false;
  if (condAsZeroTest(E, Val, NonZero))
    return peelCond(Val);
  return peelCond(E);
}

static bool condIsPointerLike(const HighExpr *E) {
  E = condPointerValue(E);
  return E && !firstCallInExpr(E) &&
         (E->Kind == ExprKind::Load || E->Kind == ExprKind::Var ||
          E->Kind == ExprKind::Phi ||
          (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_ADD));
}

static bool storeWritesCondPointer(const HighExpr *Addr, const HighExpr *Cond,
                                   const FieldLoadDefs *FieldLoads) {
  if (!Addr || !Cond)
    return false;
  const HighExpr *P = condPointerValue(Cond);
  if (!P)
    return false;
  if (sameFieldPath(Addr, P) || sameFieldPath(Addr, asFieldLoad(P, FieldLoads)))
    return true;
  if (P->Kind == ExprKind::Load && !P->Operands.empty() && P->Operands[0] &&
      condStructEq(peelCond(P->Operands[0].get()), peelCond(Addr)))
    return true;
  return false;
}

static bool callArgIsCondPointer(const HighExpr *Call, const HighExpr *Cond) {
  if (!Call || Call->Kind != ExprKind::Call || !Cond)
    return false;
  const HighExpr *P = condPointerValue(Cond);
  if (!P)
    return false;
  for (const auto &Op : Call->Operands) {
    if (!Op)
      continue;
    const HighExpr *Arg = peelCond(Op.get());
    if (condStructEq(Arg, P) || sameFieldPath(Arg, P))
      return true;
  }
  return false;
}

static const HighExpr *stmtCallExpr(const HighStmt &S) {
  if (S.Kind == StmtKind::Call && S.CallExpr)
    return S.CallExpr.get();
  if (S.Val && S.Val->Kind == ExprKind::Call)
    return S.Val.get();
  if (S.CallExpr && S.CallExpr->Kind == ExprKind::Call)
    return S.CallExpr.get();
  return firstCallInExpr(S.Val.get());
}

/// Whether \p E reads memory: a load, a call, or a variable that holds a load.
/// A test with the assignments before it composed in shares their nodes, so
/// each node is visited once.
static bool condReadsMemory(const HighExpr *E,
                            const FieldLoadDefs *FieldLoads) {
  llvm::SmallPtrSet<const HighExpr *, 32> Seen;
  llvm::SmallVector<const HighExpr *, 32> Work{E};
  while (!Work.empty()) {
    const HighExpr *Node = Work.pop_back_val();
    if (!Node || !Seen.insert(Node).second)
      continue;
    if (Node->Kind == ExprKind::Load || Node->Kind == ExprKind::Call)
      return true;
    if ((Node->Kind == ExprKind::Var || Node->Kind == ExprKind::Phi) &&
        FieldLoads && FieldLoads->find(varKey(Node->Var)) != FieldLoads->end())
      return true;
    Node->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  return false;
}

/// Whether \p S itself may write memory.  Any call or store may, wherever it
/// points: a callee can write through any pointer it reaches, and a store
/// through one pointer can alias a load through another.  An assignment to
/// anything but a variable stores through its destination.
static bool stmtMayWriteMemory(const HighStmt &S) {
  if (S.Kind == StmtKind::Store || S.Kind == StmtKind::Call ||
      (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind != ExprKind::Var &&
       S.Dst->Kind != ExprKind::Phi))
    return true;
  bool Writes = false;
  forEachExpr(
      S, [&](const ExprPtr &E) { Writes |= exprHasObservableEffect(E.get()); });
  return Writes;
}

static bool stmtInvalidatesCond(const HighStmt &S, const HighExpr *Cond,
                                const FieldLoadDefs *FieldLoads) {
  if (!Cond)
    return false;
  // A test of memory says nothing about a later load once it may have
  // changed, as when a loop rereads a field after a call.
  if (stmtMayWriteMemory(S) && condReadsMemory(Cond, FieldLoads))
    return true;
  MedVar Dest;
  ExprPtr Val;
  if (isValueAssign(S, Dest, Val) && exprUsesVar(Cond, Dest))
    return true;
  if (S.Kind == StmtKind::Store && S.StoreAddr &&
      storeWritesCondPointer(S.StoreAddr.get(), Cond, FieldLoads))
    return true;
  if (!condIsPointerLike(Cond))
    return false;
  return callArgIsCondPointer(stmtCallExpr(S), Cond);
}

static void filterLiveConds(std::vector<const HighExpr *> &Live,
                            const HighStmt &S,
                            const FieldLoadDefs *FieldLoads) {
  // A compound statement kills what any statement nested in it kills.
  auto Kill = [&](const HighStmt &N) {
    Live.erase(std::remove_if(Live.begin(), Live.end(),
                              [&](const HighExpr *C) {
                                return stmtInvalidatesCond(N, C, FieldLoads);
                              }),
               Live.end());
  };
  Kill(S);
  if (Live.empty())
    return;
  walkStmts(S.Body, Kill);
  walkStmts(S.ElseBody, Kill);
  for (const auto &C : S.Cases)
    walkStmts(C.Body, Kill);
  walkStmts(S.DefaultBody, Kill);
  for (const auto &Clause : S.EHClauseBodies)
    walkStmts(Clause, Kill);
}

/// Whether \p S or a statement nested in it may write memory.
static bool stmtTreeMayWriteMemory(const HighStmt &S) {
  bool Writes = false;
  walkStatementTree(
      S, [&](const HighStmt &N) { Writes = Writes || stmtMayWriteMemory(N); });
  return Writes;
}

namespace {
/// Whether Body(I, End) may write memory, asked for falling I while walking
/// back from End. Each statement is scanned at most once, and only when a
/// question reaches it.
class LaterWrites {
  const std::vector<HighStmt> &Body;
  size_t Unscanned;
  bool Writes = false;

public:
  LaterWrites(const std::vector<HighStmt> &Body, size_t End)
      : Body(Body), Unscanned(End) {}

  bool after(size_t I) {
    for (; !Writes && Unscanned > I + 1; --Unscanned)
      Writes = stmtTreeMayWriteMemory(Body[Unscanned - 1]);
    return Writes;
  }
};
} // namespace

/// Whether \p E loads from memory. Two loads of one address read one value
/// only while no write runs between them.
static bool exprHasLoad(const HighExpr *E) {
  if (!E)
    return false;
  if (E->Kind == ExprKind::Load)
    return true;
  bool Loads = false;
  E->forEachChildExpr(
      [&](const ExprPtr &Child) { Loads = Loads || exprHasLoad(Child.get()); });
  return Loads;
}

/// Whether the outer test \p Cond, made before Body[0] runs, still holds when
/// Body[End] runs: nothing before it writes memory the test reads, as a store
/// to the slot it loaded does, or redefines a value it uses.
static bool condHoldsThrough(const ExprPtr &Cond,
                             const std::vector<HighStmt> &Body, size_t End) {
  if (!Cond)
    return false;
  std::vector<const HighExpr *> Live{Cond.get()};
  for (size_t K = 0; K < End && K < Body.size() && !Live.empty(); ++K)
    filterLiveConds(Live, Body[K], nullptr);
  return !Live.empty();
}

/// How many gotos of the function jump to each address; the exception
/// dispatcher counts as one more.
using GotoUses = std::map<va_t, unsigned>;

static GotoUses countGotoUses(const std::vector<HighStmt> &Body) {
  GotoUses Uses;
  walkStmts(Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto)
      ++Uses[S.GotoTarget];
  });
  if (IfElseDispatcherEntries)
    for (va_t Entry : *IfElseDispatcherEntries)
      ++Uses[Entry];
  return Uses;
}

static bool isJumpedTo(va_t Addr, const GotoUses &Uses) {
  return Addr != 0 && Addr != InvalidVA && Uses.count(Addr);
}

/// A goto can reach \p S itself without passing the tests that guard its
/// list, including a later statement jumping back to it.
static bool isBranchEntry(const HighStmt &S, const GotoUses &Uses) {
  return isJumpedTo(S.Addr, Uses) ||
         (S.Kind == StmtKind::While && isJumpedTo(S.LoopHeaderAddr, Uses));
}

/// A goto outside \p S jumps to \p S or to a label nested in it, so control
/// can leave \p S without having entered it at the top.
static bool isEnteredFromOutside(const HighStmt &S, const GotoUses &Uses) {
  std::map<va_t, unsigned> Inside;
  std::vector<va_t> Labels;
  auto Visit = [&](const HighStmt &N) {
    if (N.Kind == StmtKind::Goto)
      ++Inside[N.GotoTarget];
    if (isJumpedTo(N.Addr, Uses))
      Labels.push_back(N.Addr);
    if (N.Kind == StmtKind::While && isJumpedTo(N.LoopHeaderAddr, Uses))
      Labels.push_back(N.LoopHeaderAddr);
  };
  Visit(S);
  walkStmts(S.Body, Visit);
  walkStmts(S.ElseBody, Visit);
  for (const auto &C : S.Cases)
    walkStmts(C.Body, Visit);
  walkStmts(S.DefaultBody, Visit);
  for (const auto &Clause : S.EHClauseBodies)
    walkStmts(Clause, Visit);
  for (va_t Label : Labels)
    if (Uses.find(Label)->second > Inside[Label])
      return true;
  return false;
}

/// The enclosing tests that still hold once \p S has run.
static void retireLiveConds(std::vector<const HighExpr *> &Live,
                            const HighStmt &S, const FieldLoadDefs *FieldLoads,
                            const GotoUses &Uses) {
  if (Live.empty())
    return;
  if (isEnteredFromOutside(S, Uses)) {
    Live.clear();
    return;
  }
  filterLiveConds(Live, S, FieldLoads);
}

enum class ImpliedAct { None, Partial, FlattenThen, FlattenElse };

static ImpliedAct peelAgainstOuters(HighStmt &S,
                                    const std::vector<const HighExpr *> &Outers,
                                    const FieldLoadDefs *FieldLoads) {
  if ((S.Kind != StmtKind::If && S.Kind != StmtKind::IfElse) || !S.Cond ||
      Outers.empty())
    return ImpliedAct::None;
  // A test that calls or stores may change memory before it reads it.
  const bool CondWrites = exprHasObservableEffect(S.Cond.get());
  ExprPtr Cur = S.Cond;
  bool Partial = false;
  for (const HighExpr *Outer : Outers) {
    if (CondWrites && condReadsMemory(Outer, FieldLoads))
      continue;
    if (auto Rest = dropAndPrefix(Outer, Cur, false, FieldLoads)) {
      if (isConstTrue(*Rest)) {
        if (S.ElseBody.empty())
          return ImpliedAct::FlattenThen;
        continue;
      }
      Cur = std::move(*Rest);
      Partial = true;
      continue;
    }
    if (auto OrRest =
            dropOrDisjunct(invertHighCond(std::make_shared<HighExpr>(*Outer)),
                           Cur, false, FieldLoads)) {
      Cur = std::move(*OrRest);
      Partial = true;
      continue;
    }
    if (auto InvRest = dropAndPrefix(
            Outer, invertHighCond(std::make_shared<HighExpr>(*Cur)), false,
            FieldLoads)) {
      if (isConstTrue(*InvRest))
        return ImpliedAct::FlattenElse;
    }
  }
  if (Partial) {
    S.Cond = std::move(Cur);
    return ImpliedAct::Partial;
  }
  return ImpliedAct::None;
}

static bool flattenInList(std::vector<HighStmt> &List,
                          const std::vector<const HighExpr *> &Outers,
                          const FieldLoadDefs *FieldLoads,
                          const GotoUses &Uses) {
  bool Changed = false;
  std::vector<const HighExpr *> Live = Outers;
  for (size_t J = 0; J < List.size() && !Live.empty();) {
    // A jump to this statement bypasses the tests that guard the list.
    if (isBranchEntry(List[J], Uses))
      break;
    ImpliedAct Act = peelAgainstOuters(List[J], Live, FieldLoads);
    // The arm a flatten drops is still live code when a goto enters it.
    auto Entered = [&](const std::vector<HighStmt> &Arm) {
      return std::any_of(Arm.begin(), Arm.end(), [&](const HighStmt &N) {
        return isEnteredFromOutside(N, Uses);
      });
    };
    if ((Act == ImpliedAct::FlattenThen && Entered(List[J].ElseBody)) ||
        (Act == ImpliedAct::FlattenElse && Entered(List[J].Body)))
      Act = ImpliedAct::None;
    if (Act == ImpliedAct::FlattenThen || Act == ImpliedAct::FlattenElse) {
      HighStmt Taken = std::move(List[J]);
      auto &Src = Act == ImpliedAct::FlattenThen ? Taken.Body : Taken.ElseBody;
      List.erase(List.begin() + static_cast<long>(J));
      List.insert(List.begin() + static_cast<long>(J),
                  std::make_move_iterator(Src.begin()),
                  std::make_move_iterator(Src.end()));
      Changed = true;
      continue;
    }
    if (Act == ImpliedAct::Partial)
      Changed = true;
    retireLiveConds(Live, List[J], FieldLoads, Uses);
    ++J;
  }
  return Changed;
}

static void dropImpliedInnerCondsIn(
    std::vector<HighStmt> &Body, const FieldLoadDefs *FieldLoads,
    const std::vector<const HighExpr *> &Ancestors, const GotoUses &Uses) {
  flattenInList(Body, Ancestors, FieldLoads, Uses);
  std::vector<const HighExpr *> Live = Ancestors;
  for (size_t I = 0; I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    if (isBranchEntry(S, Uses))
      Live.clear();
    std::vector<const HighExpr *> ThenLive = Live;
    if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) && S.Cond)
      ThenLive.push_back(S.Cond.get());
    // A loop body repeats, a case can fall into the next one, and a handler
    // runs after any statement of its try; each keeps only the tests that
    // nothing in the statement kills or jumps around.
    std::vector<const HighExpr *> Whole = Live;
    retireLiveConds(Whole, S, FieldLoads, Uses);
    const bool Repeats = S.Kind == StmtKind::While ||
                         S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For;
    dropImpliedInnerCondsIn(S.Body, FieldLoads, Repeats ? Whole : ThenLive,
                            Uses);
    dropImpliedInnerCondsIn(S.ElseBody, FieldLoads, Live, Uses);
    dropImpliedInnerCondsIn(S.DefaultBody, FieldLoads, Whole, Uses);
    for (auto &C : S.Cases)
      dropImpliedInnerCondsIn(C.Body, FieldLoads, Whole, Uses);
    for (auto &Clause : S.EHClauseBodies)
      dropImpliedInnerCondsIn(Clause, FieldLoads, Whole, Uses);
    retireLiveConds(Live, S, FieldLoads, Uses);
  }
}

static void dropImpliedInnerCondsNested(std::vector<HighStmt> &Body) {
  FieldLoadDefs FieldLoads;
  collectFieldLoadDefs(Body, FieldLoads);
  dropImpliedInnerCondsIn(Body, &FieldLoads, {}, countGotoUses(Body));
}

static void collectOrDisjuncts(const HighExpr *E,
                               std::vector<const HighExpr *> &Out) {
  if (!E)
    return;
  if (E->Kind == ExprKind::BinOp &&
      (E->Op == NdOp::BOOL_OR || E->Op == NdOp::INT_OR) &&
      E->Operands.size() == 2) {
    collectOrDisjuncts(E->Operands[0].get(), Out);
    collectOrDisjuncts(E->Operands[1].get(), Out);
    return;
  }
  Out.push_back(E);
}

static bool impliedCondMatch(const HighExpr *Conjunct, const HighExpr *Outer,
                             bool SameTempId, const FieldLoadDefs *FieldLoads) {
  // Equal expression nodes may be evaluated twice. Only a captured value
  // can supply the same observation to both tests without replaying effects.
  if (!Conjunct || !Outer || exprHasObservableEffect(Conjunct) ||
      exprHasObservableEffect(Outer))
    return false;
  (void)SameTempId;
  if (sameTruth(Conjunct, Outer))
    return true;
  const HighExpr *VA = nullptr;
  const HighExpr *VB = nullptr;
  bool NA = false;
  bool NB = false;
  // Tests that merely call the same function are not the same test: the
  // calls may return different values, and one value can feed different
  // comparisons.
  if (!condAsZeroTest(Conjunct, VA, NA) || !condAsZeroTest(Outer, VB, NB) ||
      NA != NB)
    return false;
  // A low word can name the same SSA definition as the full load. Only
  // substitute the load when the test sees all its bits. A store which
  // might invalidate the test still needs the wider alias check.
  auto WholeRead = [&](const HighExpr *E) {
    const auto *Read = asFieldLoad(E, FieldLoads);
    return E->Type && Read->Type && E->Type->Size == Read->Type->Size ? Read
                                                                      : E;
  };
  return sameFieldRead(VA, VB) || sameFieldRead(WholeRead(VA), WholeRead(VB));
}

/// Drop OR disjuncts that match \p FalsePrefix. Fallthrough after
/// `if (P) { always exit }` proves P is false, so `P || rest` is `rest`.
static std::optional<ExprPtr> dropOrDisjunct(const ExprPtr &FalsePrefix,
                                             const ExprPtr &Inner,
                                             bool SameTempId,
                                             const FieldLoadDefs *FieldLoads) {
  if (!FalsePrefix || !Inner)
    return std::nullopt;
  std::vector<const HighExpr *> Head;
  std::vector<const HighExpr *> All;
  collectOrDisjuncts(FalsePrefix.get(), Head);
  collectOrDisjuncts(Inner.get(), All);
  if (Head.empty() || All.empty() || All.size() < 2)
    return std::nullopt;
  std::vector<const HighExpr *> Rest;
  bool Dropped = false;
  for (const HighExpr *Disjunct : All) {
    bool Match = false;
    for (const HighExpr *Outer : Head) {
      if (impliedCondMatch(Disjunct, Outer, SameTempId, FieldLoads)) {
        Match = true;
        break;
      }
    }
    if (Match)
      Dropped = true;
    else
      Rest.push_back(Disjunct);
  }
  if (!Dropped || Rest.empty())
    return std::nullopt;
  ExprPtr Out = std::make_shared<HighExpr>(*Rest[0]);
  for (size_t I = 1; I < Rest.size(); ++I)
    Out = HighExpr::makeBinop(NdOp::BOOL_OR, std::move(Out),
                              std::make_shared<HighExpr>(*Rest[I]));
  return Out;
}

static bool onlyScalarAssigns(const std::vector<HighStmt> &Body) {
  if (Body.size() > 8)
    return false;
  for (const HighStmt &S : Body) {
    if (S.Kind == StmtKind::Nop ||
        (S.Kind == StmtKind::Block && S.Body.empty()))
      continue;
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(S, Dest, Val) || !Val || exprHasCall(Val.get()))
      return false;
  }
  return true;
}

static bool fallthroughWorkOk(const HighStmt &S) {
  if (S.Kind == StmtKind::Nop)
    return true;
  if (S.Kind == StmtKind::Block && S.Body.empty())
    return true;
  if (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse)
    return onlyScalarAssigns(S.Body) && onlyScalarAssigns(S.ElseBody);
  return S.Kind == StmtKind::Assign || S.Kind == StmtKind::Store ||
         S.Kind == StmtKind::Call || S.Kind == StmtKind::ExprStmt;
}

static bool listAlwaysTransfers(const std::vector<HighStmt> &Body) {
  if (Body.empty())
    return false;
  for (size_t I = Body.size(); I > 0; --I) {
    const HighStmt &S = Body[I - 1];
    if (S.Kind == StmtKind::Nop ||
        (S.Kind == StmtKind::Block && S.Body.empty()))
      continue;
    return !stmtFallsThrough(S);
  }
  return false;
}

/// Whether \p S, or a statement nested in it, may set a variable \p Cond
/// reads: by an assignment, or as an output of an intrinsic.
static bool setsVarOf(const HighStmt &S, const HighExpr *Cond) {
  bool Sets = false;
  HighExprSet Seen;
  auto Visit = [&](const HighStmt &N) {
    if (Sets)
      return;
    if (N.Kind == StmtKind::Assign && N.Dst && N.Dst->Kind == ExprKind::Var &&
        exprUsesVar(Cond, N.Dst->Var)) {
      Sets = true;
      return;
    }
    forEachExpr(N, [&](const ExprPtr &Root) {
      std::vector<const HighExpr *> Work{Root.get()};
      while (!Work.empty() && !Sets) {
        const HighExpr *E = Work.back();
        Work.pop_back();
        if (!E || !Seen.insert(E).second)
          continue;
        for (const MedVar &Out : E->IntrinsicOutputs)
          Sets |= exprUsesVar(Cond, Out);
        E->forEachChildExpr(
            [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
      }
    });
  };
  Visit(S);
  walkStmts(S.Body, Visit);
  walkStmts(S.ElseBody, Visit);
  for (const auto &C : S.Cases)
    walkStmts(C.Body, Visit);
  walkStmts(S.DefaultBody, Visit);
  for (const auto &Clause : S.EHClauseBodies)
    walkStmts(Clause, Visit);
  return Sets;
}

/// \p Cond as the state before the statements of \p Body in [Begin, End)
/// computes it: the values they assign substituted, the last first.  Only
/// assignments every path to \p End runs are: the walk stops at a statement
/// a goto reaches (a loop's back edge brings other values there), and at one
/// that may set a variable of \p Cond in a way it cannot substitute, a
/// call's result or an assignment nested in a compound statement.
static ExprPtr composeWorkAssigns(const std::vector<HighStmt> &Body,
                                  size_t Begin, size_t End, ExprPtr Cond,
                                  const GotoUses &Uses) {
  if (!Cond || Begin > End)
    return Cond;
  if (End - Begin > limits::kMaxComposedWorkAssigns)
    Begin = End - limits::kMaxComposedWorkAssigns;
  for (size_t N = End; N > Begin; --N) {
    const HighStmt &S = Body[N - 1];
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(S, Dest, Val) && !exprHasObservableEffect(Val.get())) {
      if (exprUsesVar(Cond.get(), Dest))
        Cond = replaceVarInExpr(Cond, Dest, Val);
    } else if (S.Kind != StmtKind::Nop &&
               !(S.Kind == StmtKind::Block && S.Body.empty()) &&
               setsVarOf(S, Cond.get())) {
      break;
    }
    if (isBranchEntry(S, Uses) || isEnteredFromOutside(S, Uses))
      break;
  }
  return Cond;
}

static bool dropImpliedFallthroughConds(std::vector<HighStmt> &Body,
                                        const FieldLoadDefs *FieldLoads,
                                        const GotoUses &Uses) {
  bool Changed = false;
  for (size_t I = 0; I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    if ((S.Kind != StmtKind::If && S.Kind != StmtKind::IfElse) || !S.Cond ||
        S.Body.empty() || !S.ElseBody.empty() || !listAlwaysTransfers(S.Body))
      continue;
    size_t J = I + 1;
    unsigned Skipped = 0;
    // A jump into the work or to the next test reaches it without failing
    // the first one.
    while (
        J < Body.size() &&
        Skipped <
            ::neverd::limits::ir::
                kHighCFSimplifyIfElseDropImpliedFallthroughCondsSkippedLimit &&
        fallthroughWorkOk(Body[J]) && !isEnteredFromOutside(Body[J], Uses)) {
      ++J;
      ++Skipped;
    }
    if (J >= Body.size())
      continue;
    HighStmt &Next = Body[J];
    if ((Next.Kind != StmtKind::If && Next.Kind != StmtKind::IfElse) ||
        !Next.Cond || isBranchEntry(Next, Uses))
      continue;
    ExprPtr Head = composeWorkAssigns(
        Body, 0, I, std::make_shared<HighExpr>(*S.Cond), Uses);
    ExprPtr Inner = composeWorkAssigns(
        Body, 0, J, std::make_shared<HighExpr>(*Next.Cond), Uses);
    // The loads of either test, including those of the assignments composed
    // into it, come from this window; a write in it may make two loads of
    // one address differ.
    if (condReadsMemory(Head.get(), FieldLoads) ||
        condReadsMemory(Inner.get(), FieldLoads)) {
      const size_t From = I > limits::kMaxComposedWorkAssigns
                              ? I - limits::kMaxComposedWorkAssigns
                              : 0;
      bool Writes = false;
      for (size_t K = From; K <= J && !Writes; ++K) {
        if (K == I) {
          Writes = exprHasObservableEffect(S.Cond.get());
          continue;
        }
        Writes = stmtMayWriteMemory(Body[K]);
        if (K != J) {
          walkStmts(Body[K].Body, [&](const HighStmt &N) {
            Writes |= stmtMayWriteMemory(N);
          });
          walkStmts(Body[K].ElseBody, [&](const HighStmt &N) {
            Writes |= stmtMayWriteMemory(N);
          });
        }
      }
      if (Writes)
        continue;
    }
    auto Rest = dropOrDisjunct(Head, Inner, false, FieldLoads);
    if (!Rest) {
      const HighExpr *P = peelCond(Inner.get());
      if (P && P->Kind == ExprKind::UnaryOp && P->Op == NdOp::BOOL_NOT &&
          !P->Operands.empty() && P->Operands[0]) {
        ExprPtr Implied = invertHighCond(Head);
        auto AndRest =
            dropAndPrefix(Implied, P->Operands[0], false, FieldLoads);
        if (AndRest && !isConstTrue(*AndRest))
          Rest = HighExpr::makeUnary(NdOp::BOOL_NOT, std::move(*AndRest));
      }
    }
    if (!Rest)
      continue;
    Next.Cond = std::move(*Rest);
    Changed = true;
  }
  return Changed;
}

static void dropImpliedFallthroughCondsIn(std::vector<HighStmt> &Body,
                                          const FieldLoadDefs *FieldLoads,
                                          const GotoUses &Uses) {
  dropImpliedFallthroughConds(Body, FieldLoads, Uses);
  for (HighStmt &S : Body) {
    dropImpliedFallthroughCondsIn(S.Body, FieldLoads, Uses);
    dropImpliedFallthroughCondsIn(S.ElseBody, FieldLoads, Uses);
    dropImpliedFallthroughCondsIn(S.DefaultBody, FieldLoads, Uses);
    for (auto &C : S.Cases)
      dropImpliedFallthroughCondsIn(C.Body, FieldLoads, Uses);
    for (auto &Clause : S.EHClauseBodies)
      dropImpliedFallthroughCondsIn(Clause, FieldLoads, Uses);
  }
}

static void dropImpliedFallthroughCondsNested(std::vector<HighStmt> &Body) {
  FieldLoadDefs FieldLoads;
  collectFieldLoadDefs(Body, FieldLoads);
  dropImpliedFallthroughCondsIn(Body, &FieldLoads, countGotoUses(Body));
}

static bool isNegatedCallCond(const HighExpr *E) {
  E = peelCond(E);
  if (!E)
    return false;
  if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
      !E->Operands.empty())
    return firstCallInExpr(E->Operands[0].get()) != nullptr;
  const HighExpr *Val = nullptr;
  bool NonZero = false;
  return condAsZeroTest(E, Val, NonZero) && !NonZero &&
         firstCallInExpr(Val) != nullptr;
}

static bool armIsOnlyTransfer(const std::vector<HighStmt> &Body) {
  if (Body.empty())
    return true;
  return ifBodyIsOnlyGoto(Body);
}

static bool isNegatedCallCondFromPrefix(const HighExpr *E,
                                        const std::vector<HighStmt> &Body,
                                        size_t IfIdx) {
  if (isNegatedCallCond(E))
    return true;
  const HighExpr *Val = nullptr;
  bool NonZero = false;
  if (!condAsZeroTest(E, Val, NonZero) || NonZero || !Val)
    return false;
  Val = peelCond(Val);
  if (!Val || Val->Kind != ExprKind::Var)
    return false;
  MedVar Wanted = Val->Var;
  for (int J = static_cast<int>(IfIdx) - 1, Steps = 0;
       J >= 0 &&
       Steps < ::neverd::limits::ir::
                   kHighCFSimplifyIfElseIsNegatedCallCondFromPrefixStepsLimit;
       --J) {
    const HighStmt &P = Body[static_cast<size_t>(J)];
    if (stmtIsSkipResidue(P))
      continue;
    ++Steps;
    MedVar Dest;
    ExprPtr Av;
    if (!isValueAssign(P, Dest, Av) || !Av || !sameMedVar(Dest, Wanted))
      break;
    if (firstCallInExpr(Av.get()))
      return true;
    const HighExpr *Inner = peelCond(Av.get());
    if (Inner && Inner->Kind == ExprKind::Var) {
      Wanted = Inner->Var;
      continue;
    }
    if (!Inner)
      break;
    unsigned Vars = 0;
    MedVar Next;
    std::function<void(const HighExpr *)> Count = [&](const HighExpr *N) {
      if (!N)
        return;
      N = peelCond(N);
      if (!N)
        return;
      if (N->Kind == ExprKind::Var) {
        ++Vars;
        Next = N->Var;
        return;
      }
      if (N->Kind == ExprKind::Const)
        return;
      for (const auto &Op : N->Operands)
        Count(Op.get());
    };
    Count(Inner);
    if (Vars != 1)
      break;
    Wanted = Next;
  }
  return false;
}

static bool preferPositiveIfElse(std::vector<HighStmt> &Body) {
  bool Changed = false;
  for (size_t I = 0; I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    if (S.Kind != StmtKind::IfElse || !S.Cond || S.Body.empty() ||
        S.ElseBody.empty() ||
        !isNegatedCallCondFromPrefix(S.Cond.get(), Body, I) ||
        armIsOnlyTransfer(S.Body) || armIsOnlyTransfer(S.ElseBody))
      continue;
    S.Cond = invertHighCond(std::move(S.Cond));
    std::swap(S.Body, S.ElseBody);
    Changed = true;
  }
  return Changed;
}

static void preferPositiveIfElseNested(std::vector<HighStmt> &Body) {
  preferPositiveIfElse(Body);
  for (HighStmt &S : Body) {
    preferPositiveIfElseNested(S.Body);
    preferPositiveIfElseNested(S.ElseBody);
    preferPositiveIfElseNested(S.DefaultBody);
    for (auto &C : S.Cases)
      preferPositiveIfElseNested(C.Body);
    for (auto &Clause : S.EHClauseBodies)
      preferPositiveIfElseNested(Clause);
  }
}

static bool condIsLogicalCombo(const HighExpr *E) {
  E = peelCond(E);
  return E && E->Kind == ExprKind::BinOp &&
         (E->Op == NdOp::BOOL_AND || E->Op == NdOp::BOOL_OR ||
          E->Op == NdOp::INT_AND || E->Op == NdOp::INT_OR);
}

static bool isParentThisExpr(const HighExpr *E) {
  E = peelCond(E);
  return E && (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) &&
         E->Var.Kind == MedVar::Param && E->Var.Id == 0;
}

static HighExpr *stmtCallExpr(HighStmt &S) {
  if (S.Kind == StmtKind::Call && S.CallExpr)
    return S.CallExpr.get();
  if (S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Call)
    return S.Val.get();
  return nullptr;
}

// Return the base of an ordinary load, allowing a constant field/slot
// displacement only where the caller expects one.
static const HighExpr *dispatchLoadBase(const HighExpr *E, bool Field) {
  E = peelCond(E);
  if (!E || E->Kind != ExprKind::Load || E->Operands.size() != 1 ||
      E->SourceObservedLoad || E->hasOrderedMemoryAccess())
    return nullptr;
  const HighExpr *Addr = peelCond(E->Operands.front().get());
  if (Field && Addr && Addr->Kind == ExprKind::BinOp &&
      Addr->Op == NdOp::INT_ADD && Addr->Operands.size() == 2 &&
      Addr->Operands[1] && Addr->Operands[1]->Kind == ExprKind::Const)
    return peelCond(Addr->Operands.front().get());
  return Addr;
}

static bool retargetParentThisTo(HighExpr *C, const HighExpr *P) {
  if (!C || C->Operands.empty() || !C->Operands[0] || !P ||
      !isParentThisExpr(C->Operands[0].get()))
    return false;
  // Checking a callback or an ops table does not make it arg0. Only
  // recover a child receiver for a dispatch through that child's vtable:
  // child = parent->field; target = *(*child + slot).
  const auto *Parent = dispatchLoadBase(P, /*Field=*/true);
  if (!Parent || !sameValue(Parent, peelTruth(C->Operands[0].get())))
    return false;
  const auto *Table = dispatchLoadBase(C->IndirectTarget.get(), /*Field=*/true);
  const auto *Child = dispatchLoadBase(Table, /*Field=*/false);
  if (!Child || !sameValue(Child, peelTruth(P)))
    return false;
  C->Operands[0] = std::make_shared<HighExpr>(*P);
  return true;
}

static bool rewriteGuardedCallThis(std::vector<HighStmt> &Body) {
  bool Changed = false;
  for (size_t I = 0; I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) && S.Cond) {
      // A nonzero guard alone does not identify the receiver of calls in its
      // arm: the guard can be a Boolean result while those calls still use
      // self.
      const HighExpr *Val = nullptr;
      bool NonZero = false;
      const bool NullThen = condAsZeroTest(S.Cond.get(), Val, NonZero) && Val &&
                            Val->Kind != ExprKind::Call && !NonZero &&
                            !stmtListFallsThrough(S.Body);
      if (NullThen) {
        // `if (!p) { ...; return; } vcall(parent_this)` is still guarded by
        // `p`. Retarget only the first fallthrough indirect call so a later
        // parent method is not stolen.
        if (S.Kind == StmtKind::IfElse) {
          for (HighStmt &T : S.ElseBody) {
            if (stmtIsSkipResidue(T))
              continue;
            if (HighExpr *C = stmtCallExpr(T)) {
              if (C->IsIndirectCall)
                Changed |= retargetParentThisTo(C, Val);
            }
            break;
          }
        } else {
          for (size_t J = I + 1; J < Body.size(); ++J) {
            if (stmtIsSkipResidue(Body[J]))
              continue;
            if (HighExpr *C = stmtCallExpr(Body[J])) {
              if (C->IsIndirectCall)
                Changed |= retargetParentThisTo(C, Val);
            }
            break;
          }
        }
      }
    }
    Changed |= rewriteGuardedCallThis(S.Body);
    Changed |= rewriteGuardedCallThis(S.ElseBody);
    Changed |= rewriteGuardedCallThis(S.DefaultBody);
    for (auto &C : S.Cases)
      Changed |= rewriteGuardedCallThis(C.Body);
    for (auto &Clause : S.EHClauseBodies)
      Changed |= rewriteGuardedCallThis(Clause);
  }
  return Changed;
}

/// Moving the trailing pair \p Then[ThenAt], \p Else[ElseAt] out of an
/// if/else keeps the else copy and drops the then copy. A jump to either one
/// must still reach its whole instruction: the moved copy may not leave
/// statements of its instruction behind, and the dropped one may not take a
/// label with it. \p Stripped marks statements the move discards as well.
static bool
suffixPairKeepsLabels(const std::vector<HighStmt> &Then, size_t ThenAt,
                      const std::vector<HighStmt> &Else, size_t ElseAt,
                      llvm::function_ref<bool(va_t)> Entered,
                      llvm::function_ref<bool(const HighStmt &)> Stripped) {
  auto RestStays = [&](const std::vector<HighStmt> &Arm, size_t At) {
    for (size_t K = At; K-- > 0 && Arm[K].Addr == Arm[At].Addr;)
      if (!Stripped(Arm[K]))
        return true;
    return false;
  };
  const va_t ThenAddr = Then[ThenAt].Addr;
  const va_t ElseAddr = Else[ElseAt].Addr;
  if (Entered(ElseAddr) && RestStays(Else, ElseAt))
    return false;
  return !Entered(ThenAddr) ||
         (ThenAddr == ElseAddr && !RestStays(Then, ThenAt));
}

static bool hoistIdenticalIfElseSuffixes(std::vector<HighStmt> &Body,
                                         const std::set<va_t> &Targets) {
  bool Changed = false;
  for (int I = static_cast<int>(Body.size()) - 1; I >= 0; --I) {
    HighStmt &S = Body[static_cast<size_t>(I)];
    if (S.Kind != StmtKind::IfElse)
      continue;
    std::vector<HighStmt> Joins;
    while (!S.Body.empty() && !S.ElseBody.empty()) {
      MedVar DestA, DestB;
      ExprPtr ValA, ValB;
      if (!isValueAssign(S.Body.back(), DestA, ValA) ||
          !isValueAssign(S.ElseBody.back(), DestB, ValB) || !ValA || !ValB ||
          DestA.Kind != DestB.Kind || DestA.Id != DestB.Id ||
          !ValA->structuralEq(*ValB) ||
          !suffixPairKeepsLabels(
              S.Body, S.Body.size() - 1, S.ElseBody, S.ElseBody.size() - 1,
              [&](va_t Address) { return Targets.count(Address) != 0; },
              [](const HighStmt &) { return false; }))
        break;
      Joins.push_back(std::move(S.ElseBody.back()));
      Joins.back().Val = withMergedCallSites(Joins.back().Val, ValA);
      S.Body.pop_back();
      S.ElseBody.pop_back();
    }
    if (Joins.empty())
      continue;
    size_t At = static_cast<size_t>(I + 1);
    for (auto It = Joins.rbegin(); It != Joins.rend(); ++It)
      Body.insert(Body.begin() + static_cast<long>(At++), std::move(*It));
    Changed = true;
  }
  return Changed;
}

static void hoistIdenticalIfElseSuffixesNested(std::vector<HighStmt> &Body,
                                               const std::set<va_t> &Targets) {
  for (HighStmt &S : Body) {
    hoistIdenticalIfElseSuffixesNested(S.Body, Targets);
    hoistIdenticalIfElseSuffixesNested(S.ElseBody, Targets);
    hoistIdenticalIfElseSuffixesNested(S.DefaultBody, Targets);
    for (auto &C : S.Cases)
      hoistIdenticalIfElseSuffixesNested(C.Body, Targets);
    for (auto &Clause : S.EHClauseBodies)
      hoistIdenticalIfElseSuffixesNested(Clause, Targets);
  }
  hoistIdenticalIfElseSuffixes(Body, Targets);
}

/// Substitutes the values Body[Begin, End) assigns into \p Cond, nearest
/// definition first. A load reads memory where it is assigned; carried past a
/// later write into the test, it would read what that write left, so its
/// variable stays in the test.
static ExprPtr composeTrailingAssigns(const std::vector<HighStmt> &Body,
                                      size_t Begin, size_t End, ExprPtr Cond) {
  if (!Cond || Begin > End)
    return Cond;
  LaterWrites Writes(Body, End);
  std::vector<MedVar> Pinned;
  for (size_t N = End; N > Begin; --N) {
    const HighStmt &S = Body[N - 1];
    if (!prefixOkForChain(S))
      break;
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(S, Dest, Val) || !exprUsesVar(Cond.get(), Dest) ||
        llvm::any_of(Pinned,
                     [&](const MedVar &V) { return sameMedVar(V, Dest); }))
      continue;
    if (exprHasLoad(Val.get()) && Writes.after(N - 1))
      Pinned.push_back(Dest);
    else
      Cond = replaceVarInExpr(Cond, Dest, Val);
  }
  return Cond;
}

static ExprPtr outerCondFromSiblings(const std::vector<HighStmt> &Body,
                                     size_t OuterI, ExprPtr Cond) {
  return composeTrailingAssigns(Body, 0, OuterI, std::move(Cond));
}

static bool prefixesAllowSameTempId(const std::vector<HighStmt> &Body,
                                    size_t Begin, size_t End) {
  bool AnyReload = false;
  for (size_t K = Begin; K < End; ++K) {
    if (armIsSkippable({Body[K]}))
      continue;
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(Body[K], Dest, Val) || !Val)
      continue;
    if (Val->Kind == ExprKind::Load)
      AnyReload = true;
    else if (Val->Kind != ExprKind::Call)
      return false;
  }
  return AnyReload;
}

static bool bodyIsNestedIf(const std::vector<HighStmt> &Body, size_t &IfIdx) {
  IfIdx = SIZE_MAX;
  for (size_t I = 0; I < Body.size(); ++I) {
    if (Body[I].Kind == StmtKind::If && Body[I].Cond &&
        Body[I].ElseBody.empty()) {
      if (IfIdx != SIZE_MAX)
        return false;
      IfIdx = I;
      continue;
    }
    if (IfIdx == SIZE_MAX && prefixOkForChain(Body[I]))
      continue;
    if (!armIsSkippable({Body[I]}))
      return false;
  }
  return IfIdx != SIZE_MAX;
}

static bool stmtUsesVar(const HighStmt &S, const MedVar &V) {
  return exprUsesVar(S.Cond.get(), V) || exprUsesVar(S.Dst.get(), V) ||
         exprUsesVar(S.Val.get(), V) || exprUsesVar(S.CallExpr.get(), V) ||
         exprUsesVar(S.RetVal.get(), V) || exprUsesVar(S.StoreAddr.get(), V) ||
         exprUsesVar(S.StoreVal.get(), V) || exprUsesVar(S.SwitchExpr.get(), V);
}

static bool stmtsUseVar(const std::vector<HighStmt> &Stmts, const MedVar &V) {
  bool Used = false;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (stmtUsesVar(S, V))
      Used = true;
  });
  return Used;
}

static bool stmtTreeUsesVar(const HighStmt &S, const MedVar &V) {
  if (stmtUsesVar(S, V) || stmtsUseVar(S.Body, V) ||
      stmtsUseVar(S.ElseBody, V) || stmtsUseVar(S.DefaultBody, V))
    return true;
  for (const auto &Case : S.Cases)
    if (stmtsUseVar(Case.Body, V))
      return true;
  for (const auto &Clause : S.EHClauseBodies)
    if (stmtsUseVar(Clause, V))
      return true;
  return false;
}

static bool exprHasCallOccurrence(const HighExpr *E, const HighExpr &Call) {
  // Merged/synthetic calls without a site retain their independent effects.
  if (!Call.CallSiteAddr || Call.CallSiteAddr == InvalidVA)
    return false;
  return anyExprNode(E, [&](const HighExpr &Node) {
    return Node.Kind == ExprKind::Call &&
           Node.CallSiteAddr == Call.CallSiteAddr && Node.structuralEq(Call);
  });
}

/// Whether the call of Body[End] occurs in \p Pred as a predicate composed
/// from Body[0, End) spells it. Composition substitutes earlier prefix values
/// into the call's operands, so `t = f(u)` after `u = x + 1` appears as
/// `f(x + 1)`: the same execution, which must not run again from the prefix.
static bool predicateHasPrefixCall(const ExprPtr &Pred,
                                   const std::vector<HighStmt> &Body,
                                   size_t End, ExprPtr Call) {
  for (size_t N = std::min(End, Body.size()); N > 0; --N) {
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(Body[N - 1], Dest, Val) && Val &&
        exprUsesVar(Call.get(), Dest))
      Call = replaceVarInExpr(Call, Dest, Val);
  }
  return exprHasCallOccurrence(Pred.get(), *Call);
}

static bool isPredicateOrLoadAssign(const std::vector<HighStmt> &Body, size_t K,
                                    const ExprPtr &Pred) {
  MedVar Dest;
  ExprPtr Val;
  if (!isValueAssign(Body[K], Dest, Val) || !Val)
    return false;
  if (Val->Kind == ExprKind::Load)
    return true;
  return Val->Kind == ExprKind::Call &&
         predicateHasPrefixCall(Pred, Body, K, Val);
}

/// Marks the prefix assignments Body[0, End) folded into \p Pred that no
/// remaining statement of the function reads. A kept prefix can read an
/// earlier one, so drops are withdrawn until nothing kept reads a dropped
/// value. With \p RefuseReadCalls, a call folded into \p Pred that still has
/// a reader returns nothing: keeping its assignment would run the call twice.
/// \p Substituted marks the prefixes whose values composition placed in the
/// predicate. Their calls are folded whether or not they name a call site.
static std::optional<std::vector<bool>>
composedPrefixDrops(const std::vector<HighStmt> &Body, size_t End,
                    const ExprPtr &Pred, bool RefuseReadCalls,
                    const std::vector<bool> &Substituted) {
  std::vector<bool> Drop(Body.size(), false);
  std::set<const HighStmt *> Dropped;
  auto SubstitutedCall = [&](size_t K) {
    MedVar Dest;
    ExprPtr Val;
    return K < Substituted.size() && Substituted[K] &&
           isValueAssign(Body[K], Dest, Val) && Val &&
           Val->Kind == ExprKind::Call;
  };
  for (size_t K = 0; K < End && K < Body.size(); ++K)
    if (prefixOkForChain(Body[K]) &&
        (SubstitutedCall(K) || isPredicateOrLoadAssign(Body, K, Pred))) {
      Drop[K] = true;
      Dropped.insert(&Body[K]);
    }
  for (bool Withdrew = true; Withdrew;) {
    Withdrew = false;
    for (size_t K = 0; K < End && K < Body.size(); ++K) {
      MedVar Dest;
      ExprPtr Val;
      if (!Drop[K] || !isValueAssign(Body[K], Dest, Val) ||
          !functionReadsVar(Body, Dest, Dropped))
        continue;
      if (RefuseReadCalls && Val && Val->Kind == ExprKind::Call)
        return std::nullopt;
      Drop[K] = false;
      Dropped.erase(&Body[K]);
      Withdrew = true;
    }
  }
  return Drop;
}

static bool exprReadsVarReal(const HighExpr *E, const MedVar &V) {
  if (!E)
    return false;
  // Every printed call argument and an unresolved callee read their value;
  // dropping the definition would leave the call naming an unset temporary.
  if (E->Kind == ExprKind::Call) {
    bool Reads = false;
    E->forEachChildExpr([&](const ExprPtr &Child) {
      Reads = Reads || exprUsesVar(Child.get(), V);
    });
    return Reads;
  }
  if (E->Kind == ExprKind::Var && sameMedVar(E->Var, V))
    return true;
  for (const auto &Op : E->Operands)
    if (exprReadsVarReal(Op.get(), V))
      return true;
  return false;
}

static bool stmtReadsVarReal(const HighStmt &S, const MedVar &V) {
  if (exprReadsVarReal(S.Cond.get(), V) ||
      exprReadsVarReal(S.RetVal.get(), V) ||
      exprReadsVarReal(S.StoreAddr.get(), V) ||
      exprReadsVarReal(S.StoreVal.get(), V) ||
      exprReadsVarReal(S.SwitchExpr.get(), V))
    return true;
  if (S.CallExpr)
    return exprReadsVarReal(S.CallExpr.get(), V);
  MedVar Dest;
  ExprPtr Val;
  if (isValueAssign(S, Dest, Val) && sameMedVar(Dest, V)) {
    if (!Val || Val->Kind == ExprKind::Undef)
      return false;
    if (Val->Kind == ExprKind::Call)
      return exprReadsVarReal(Val.get(), V);
    return exprUsesVar(Val.get(), V);
  }
  return exprReadsVarReal(S.Val.get(), V) || exprReadsVarReal(S.Dst.get(), V);
}

static bool destHasRealUse(const std::vector<HighStmt> &Body, size_t Skip,
                           const MedVar &Dest,
                           std::optional<bool> &ExternalExit) {
  bool Used = false;
  for (size_t I = 0; I < Body.size() && !Used; ++I) {
    if (I == Skip)
      continue;
    walkStatementTree(Body[I], [&](const HighStmt &S) {
      if (stmtReadsVarReal(S, Dest))
        Used = true;
    });
    // A later unconditional redefinition hides this value from what follows.
    MedVar Redefined;
    ExprPtr Val;
    if (I > Skip && isValueAssign(Body[I], Redefined, Val) &&
        sameMedVar(Redefined, Dest))
      break;
  }
  if (Used)
    return true;
  // A jump out of this list can reach a statement the definition dominates.
  if (!ExternalExit)
    ExternalExit = listHasExternalExit(Body);
  if (!*ExternalExit)
    return false;
  const auto Key =
      std::make_tuple(static_cast<int>(Dest.Kind), Dest.Id, Dest.SSAVer);
  if (IfElseReadOutside && IfElseReadOutside->count(Key))
    return true;
  if (!functionReadsVar(Body, Dest, {}, &Body))
    return false;
  if (IfElseReadOutside)
    IfElseReadOutside->insert(Key);
  return true;
}

/// Whether dropUnusedTrailingAssigns may act in \p Med. The local cleanup
/// recognizes Win64 predicate copies. Other ABIs need a function-wide
/// reaching-use proof before a nested assignment can be dropped.
static bool dropsPredicateCopies(const MedFunc *Med) {
  return !Med || Med->CC == CallingConv::Win64;
}

static bool dropUnusedTrailingAssigns(std::vector<HighStmt> &Body, size_t End,
                                      const ExprPtr &Pred, const MedFunc *Med) {
  if (!dropsPredicateCopies(Med))
    return false;
  bool Changed = false;
  std::optional<bool> ExternalExit;
  size_t I = End;
  while (I > 0) {
    --I;
    // A jump that enters a copied predicate call still runs it.
    if (Body[I].Kind == StmtKind::Call && Body[I].CallExpr &&
        predicateHasPrefixCall(Pred, Body, I, Body[I].CallExpr) &&
        !isFunctionJumpTarget(Body[I].Addr, Body)) {
      Body.erase(Body.begin() + static_cast<long>(I));
      Changed = true;
      if (End > I)
        --End;
      continue;
    }
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(Body[I], Dest, Val) || !Val) {
      if (armIsSkippable({Body[I]}) || isEmptyLabel(Body[I]))
        continue;
      break;
    }
    const bool PredCall = Val->Kind == ExprKind::Call &&
                          predicateHasPrefixCall(Pred, Body, I, Val);
    const bool IsLoad = Val->Kind == ExprKind::Load;
    // Only a predicate call or a load can be dropped; other values keep their
    // assignment whether or not anything reads it.
    if (PredCall || IsLoad) {
      if (!destHasRealUse(Body, I, Dest, ExternalExit)) {
        const bool Entered = isFunctionJumpTarget(Body[I].Addr, Body);
        if (Entered && IsLoad) {
          // The dead load goes; the label a jump names stays in place.
          HighStmt Anchor;
          Anchor.Kind = StmtKind::Block;
          Anchor.Addr = Body[I].Addr;
          Body[I] = std::move(Anchor);
          Changed = true;
          continue;
        }
        if (!Entered) {
          Body.erase(Body.begin() + static_cast<long>(I));
          Changed = true;
          if (End > I)
            --End;
          continue;
        }
      }
      if (IsLoad)
        continue;
    }
    if (armIsSkippable({Body[I]}) || isEmptyLabel(Body[I]))
      continue;
    break;
  }
  return Changed;
}

/// \p Outer is the test of \p Stmt composed from the assignments before it.
static std::optional<ExprPtr>
peelInnerAgainstOuter(const HighStmt &Stmt, const ExprPtr &Outer, size_t J) {
  if (J >= Stmt.Body.size())
    return std::nullopt;
  const HighStmt &Inner = Stmt.Body[J];
  if ((Inner.Kind != StmtKind::If && Inner.Kind != StmtKind::IfElse) ||
      !Inner.Cond)
    return std::nullopt;
  const bool SameTempId = prefixesAllowSameTempId(Stmt.Body, 0, J);
  // The outer test proves the inner one only while the statements between
  // leave what it reads alone: a store to the slot it loaded does not.
  if (auto Rest = dropAndPrefix(Stmt.Cond, Inner.Cond, SameTempId);
      Rest && condHoldsThrough(Stmt.Cond, Stmt.Body, J))
    return Rest;
  auto Rest = dropAndPrefix(
      Outer, composeTrailingAssigns(Stmt.Body, 0, J, Inner.Cond), SameTempId);
  if (Rest && !condHoldsThrough(Outer, Stmt.Body, J))
    return std::nullopt;
  return Rest;
}

/// \p Substituted, when given, marks each Body[I] whose value now stands in
/// the returned condition.
static std::optional<ExprPtr>
composePrefixesIntoCond(const std::vector<HighStmt> &Body, size_t Begin,
                        size_t End, ExprPtr Cond,
                        std::vector<bool> *Substituted = nullptr) {
  if (!Cond || Begin > End)
    return std::nullopt;
  for (size_t I = Begin; I < End; ++I)
    if (!prefixOkForChain(Body[I]))
      return std::nullopt;
  if (Substituted)
    Substituted->assign(Body.size(), false);
  LaterWrites Writes(Body, End);
  for (size_t N = End; N > Begin; --N) {
    const size_t I = N - 1;
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(Body[I], Dest, Val) || !exprUsesVar(Cond.get(), Dest))
      continue;
    // A load carried past a later write into the test would read what that
    // write left.
    if (exprHasLoad(Val.get()) && Writes.after(I))
      return std::nullopt;
    Cond = replaceVarInExpr(Cond, Dest, Val);
    if (Substituted)
      (*Substituted)[I] = true;
  }
  for (size_t I = Begin; I < End; ++I) {
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(Body[I], Dest, Val) && exprUsesVar(Cond.get(), Dest))
      return std::nullopt;
    if (Body[I].Kind == StmtKind::Assign && Body[I].Dst &&
        Body[I].Dst->Kind == ExprKind::Var &&
        exprUsesVar(Cond.get(), Body[I].Dst->Var))
      return std::nullopt;
  }
  return Cond;
}

struct PredChain {
  ExprPtr Cond;
  std::vector<HighStmt> Work;
  std::vector<HighStmt> SkipPrefix;
  /// Values the kept prefix sets. The fold moves that prefix under the
  /// combined test, so a path that fails the inner test no longer sets them.
  std::vector<MedVar> KeptDests;
};

static std::optional<PredChain> collectPredChain(const HighStmt &S, va_t Join,
                                                 ExprPtr CondOverride);

static std::optional<PredChain>
collectPredChainFromList(const std::vector<HighStmt> &Body, va_t Join,
                         ExprPtr ExtraCond) {
  if (Body.empty())
    return std::nullopt;
  size_t LastI = Body.size();
  while (LastI > 0 && isEmptyLabel(Body[LastI - 1]))
    --LastI;
  if (LastI == 0)
    return std::nullopt;
  const HighStmt &Last = Body[LastI - 1];
  if ((Last.Kind != StmtKind::If && Last.Kind != StmtKind::IfElse) ||
      !Last.Cond)
    return std::nullopt;
  for (size_t I = 0; I + 1 < LastI; ++I)
    if (!prefixOkForChain(Body[I]))
      return std::nullopt;

  ExprPtr LastCond = Last.Cond;
  std::vector<std::pair<MedVar, ExprPtr>> Composed;
  std::vector<char> Folded(LastI, 0);
  // Nearest assign to the if is the reaching def. ABI copies between a
  // predicate load and the compare must not hide that def.
  for (size_t N = LastI - 1; N > 0; --N) {
    const size_t I = N - 1;
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(Body[I], Dest, Val) ||
        !exprUsesVar(LastCond.get(), Dest))
      continue;
    LastCond = replaceVarInExpr(LastCond, Dest, Val);
    Composed.push_back({Dest, std::move(Val)});
    Folded[I] = 1;
  }
  // Folded definitions leave the chain; their values are substituted only
  // into its work. A reader elsewhere in the function would be orphaned.
  if (!Composed.empty()) {
    std::set<const HighStmt *> ChainStatements;
    walkStmts(Body, [&](const HighStmt &S) { ChainStatements.insert(&S); });
    for (const auto &[Dest, Val] : Composed)
      if (functionReadsVar(Body, Dest, ChainStatements))
        return std::nullopt;
  }
  std::vector<HighStmt> KeptPrefix;
  for (size_t I = 0; I + 1 < LastI; ++I) {
    if (Folded[I])
      continue;
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(Body[I], Dest, Val) && exprUsesVar(LastCond.get(), Dest))
      return std::nullopt;
    if (Body[I].Kind == StmtKind::Assign && Body[I].Dst &&
        Body[I].Dst->Kind == ExprKind::Var &&
        exprUsesVar(LastCond.get(), Body[I].Dst->Var))
      return std::nullopt;
    KeptPrefix.push_back(Body[I]);
  }

  // A kept statement ends up under the combined test, so it runs only when
  // the inner test holds too. It may do no work; whether the value it sets
  // may go unset on the other path is for the fold to judge.
  std::vector<MedVar> KeptDests;
  for (const HighStmt &S : KeptPrefix) {
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(S, Dest, Val) || !Val ||
        exprHasObservableEffect(Val.get()))
      return std::nullopt;
    KeptDests.push_back(Dest);
  }

  auto Inner = collectPredChain(Last, Join, LastCond);
  if (!Inner)
    return std::nullopt;
  // A kept definition moves into the work, after every combined test.
  // Even when the immediate guard is independent, a deeper guard or a
  // skipped arm may still read that definition.
  for (const MedVar &Dest : KeptDests)
    if (exprUsesVar(Inner->Cond.get(), Dest) ||
        stmtsUseVar(Inner->SkipPrefix, Dest))
      return std::nullopt;
  // Only the chain's work receives the folded values. A deeper test, a kept
  // prefix or a skipped arm that reads one would name a value the fold no
  // longer computes; a skipped arm also runs where the value was never
  // loaded.
  for (const auto &[Dest, Val] : Composed) {
    (void)Val;
    if (exprUsesVar(Inner->Cond.get(), Dest))
      return std::nullopt;
    for (const std::vector<HighStmt> *List : {&KeptPrefix, &Inner->SkipPrefix})
      for (const HighStmt &S : *List) {
        bool Reads = false;
        walkStatementTree(S, [&](const HighStmt &N) {
          Reads = Reads || stmtReadsVar(N, Dest);
        });
        if (Reads)
          return std::nullopt;
      }
  }
  for (const auto &[Dest, Val] : Composed)
    replaceVarInStmts(Inner->Work, Dest, Val);
  std::vector<HighStmt> Work;
  Work.reserve(KeptPrefix.size() + Inner->Work.size());
  for (HighStmt &S : KeptPrefix)
    Work.push_back(std::move(S));
  for (HighStmt &S : Inner->Work)
    Work.push_back(std::move(S));
  Inner->Work = std::move(Work);
  Inner->KeptDests.insert(Inner->KeptDests.end(), KeptDests.begin(),
                          KeptDests.end());
  if (ExtraCond)
    Inner->Cond =
        HighExpr::makeBinop(NdOp::BOOL_AND, std::move(ExtraCond), Inner->Cond);
  return Inner;
}

static std::optional<PredChain> collectPredChain(const HighStmt &S, va_t Join,
                                                 ExprPtr CondOverride) {
  ExprPtr Cond = CondOverride ? std::move(CondOverride) : S.Cond;
  if (!Cond || !Join || Join == InvalidVA)
    return std::nullopt;
  auto WithSkip = [&](PredChain C, const std::vector<HighStmt> &Skip) {
    C.SkipPrefix.insert(C.SkipPrefix.begin(), Skip.begin(), Skip.end());
    return C;
  };
  if (S.Kind == StmtKind::If && bodyWorkGotoJoin(S.Body, Join)) {
    PredChain C;
    C.Cond = std::move(Cond);
    C.Work.assign(S.Body.begin(), S.Body.end() - 1);
    return C;
  }
  if (S.Kind == StmtKind::IfElse && armIsSkippable(S.ElseBody) &&
      bodyWorkGotoJoin(S.Body, Join)) {
    PredChain C;
    C.Cond = std::move(Cond);
    C.Work.assign(S.Body.begin(), S.Body.end() - 1);
    C.SkipPrefix = S.ElseBody;
    return C;
  }
  if (S.Kind == StmtKind::IfElse && armIsSkippable(S.Body) &&
      bodyWorkGotoJoin(S.ElseBody, Join)) {
    PredChain C;
    C.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, std::move(Cond));
    C.Work.assign(S.ElseBody.begin(), S.ElseBody.end() - 1);
    C.SkipPrefix = S.Body;
    return C;
  }
  if (S.Kind == StmtKind::If)
    return collectPredChainFromList(S.Body, Join, std::move(Cond));
  if (S.Kind == StmtKind::IfElse && armIsSkippable(S.Body)) {
    auto Inner = collectPredChainFromList(
        S.ElseBody, Join, HighExpr::makeUnary(NdOp::BOOL_NOT, std::move(Cond)));
    return Inner ? std::optional(WithSkip(std::move(*Inner), S.Body))
                 : std::nullopt;
  }
  if (S.Kind == StmtKind::IfElse && armIsSkippable(S.ElseBody)) {
    auto Inner = collectPredChainFromList(S.Body, Join, std::move(Cond));
    return Inner ? std::optional(WithSkip(std::move(*Inner), S.ElseBody))
                 : std::nullopt;
  }
  return std::nullopt;
}

static bool isSkippablePad(const HighStmt &S) {
  return S.Kind == StmtKind::Nop ||
         (S.Kind == StmtKind::Block && S.Body.empty());
}

static bool stmtHasStructuredRegion(const HighStmt &S) {
  bool Has = false;
  walkStatementTree(S, [&](const HighStmt &T) {
    if (T.Kind == StmtKind::CxxTry || T.Kind == StmtKind::SEHTry ||
        T.Kind == StmtKind::ItaniumTry || T.Kind == StmtKind::While ||
        T.Kind == StmtKind::DoWhile || T.Kind == StmtKind::For ||
        T.Kind == StmtKind::Switch)
      Has = true;
  });
  return Has;
}

static bool sameJoinDest(const MedVar &A, const MedVar &B) {
  if (A.RenameTag >= 0 && B.RenameTag >= 0)
    return A.RenameTag == B.RenameTag;
  if (A.Kind != B.Kind)
    return false;
  if (A.Kind == MedVar::Reg)
    return A.RegOff == B.RegOff && A.Size == B.Size;
  if (A.Kind == MedVar::Stack)
    return A.StackOff == B.StackOff && A.Size == B.Size;
  return A.Id == B.Id;
}

static bool isJoinClutter(const HighStmt &S, const MedVar &V) {
  if (isSkippablePad(S) || S.IsPhiCopy)
    return true;
  MedVar Dest;
  ExprPtr Val;
  if (!isValueAssign(S, Dest, Val) || !Val)
    return false;
  if (sameJoinDest(Dest, V))
    return Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Const;
  return Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Load ||
         exprIsScalarMove(Val.get(), true);
}

static bool exprUsesJoinDest(const HighExpr *E, const MedVar &Dest) {
  if (!E)
    return false;
  if ((E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) &&
      sameJoinDest(E->Var, Dest))
    return true;
  for (const auto &Op : E->Operands)
    if (exprUsesJoinDest(Op.get(), Dest))
      return true;
  return exprUsesJoinDest(E->IndirectTarget.get(), Dest);
}

static bool stmtUsesJoinDest(const HighStmt &S, const MedVar &Dest) {
  // Join values may be consumed by a return, condition, or store as well as
  // by an assignment. A missed read here can erase an entire PHI edge.
  bool Used = exprUsesJoinDest(S.Dst.get(), Dest);
  forEachRhsExpr(
      S, [&](const ExprPtr &E) { Used |= exprUsesJoinDest(E.get(), Dest); });
  return Used;
}

static bool stmtsUseJoinDest(const std::vector<HighStmt> &Stmts,
                             const MedVar &V) {
  bool Used = false;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (stmtUsesJoinDest(S, V))
      Used = true;
  });
  return Used;
}

static bool destBeforeJoinGoto(const std::vector<HighStmt> &Stmts, size_t GotoI,
                               MedVar &V, size_t *AssignI = nullptr,
                               const MedVar *Wanted = nullptr);

static bool destBeforeJoinGoto(const std::vector<HighStmt> &Stmts, size_t GotoI,
                               MedVar &V, size_t *AssignI,
                               const MedVar *Wanted) {
  for (size_t J = GotoI; J > 0;) {
    --J;
    if (isSkippablePad(Stmts[J]) || Stmts[J].Kind == StmtKind::Goto)
      continue;
    if (Stmts[J].Kind == StmtKind::If || Stmts[J].Kind == StmtKind::IfElse) {
      if (destBeforeJoinGoto(Stmts[J].Body, Stmts[J].Body.size(), V, nullptr,
                             Wanted))
        return true;
      if (Stmts[J].Kind == StmtKind::IfElse &&
          destBeforeJoinGoto(Stmts[J].ElseBody, Stmts[J].ElseBody.size(), V,
                             nullptr, Wanted))
        return true;
      continue;
    }
    MedVar Dest;
    ExprPtr Val;
    if (!isValueAssign(Stmts[J], Dest, Val) || !Val)
      return false;
    if (Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Load ||
        Val->Kind == ExprKind::Const)
      continue;
    if (Stmts[J].IsPhiCopy && Val->Kind == ExprKind::Var) {
      if (!Wanted || !sameJoinDest(Dest, *Wanted))
        continue;
    }
    V = Dest;
    if (AssignI)
      *AssignI = J;
    return true;
  }
  return false;
}

static bool prefixIsJoinSkip(const std::vector<HighStmt> &Stmts, size_t GotoI) {
  for (size_t J = GotoI; J-- > 0;) {
    if (isSkippablePad(Stmts[J]) || Stmts[J].IsPhiCopy)
      continue;
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(Stmts[J], Dest, Val) && Val &&
        (Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Load))
      continue;
    if (Stmts[J].Kind == StmtKind::If || Stmts[J].Kind == StmtKind::IfElse)
      continue;
    return false;
  }
  return true;
}

static size_t countStmtTree(const HighStmt &S) {
  size_t N = 0;
  walkStatementTree(S, [&](const HighStmt &T) {
    if (isSkippablePad(T) || T.IsPhiCopy)
      return;
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(T, Dest, Val) && Val &&
        (Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Load))
      return;
    ++N;
  });
  return N;
}

static bool everyJoinGotoHasIncoming(const HighStmt &S, va_t Join,
                                     const MedVar *Wanted = nullptr) {
  bool Ok = true;
  bool Saw = false;
  bool AnyIncoming = false;
  std::function<void(const std::vector<HighStmt> &)> Walk =
      [&](const std::vector<HighStmt> &Stmts) {
        for (size_t I = 0; I < Stmts.size(); ++I) {
          if (Stmts[I].Kind == StmtKind::Goto && Stmts[I].GotoTarget == Join) {
            Saw = true;
            MedVar Incoming;
            if (destBeforeJoinGoto(Stmts, I, Incoming, nullptr, Wanted))
              AnyIncoming = true;
            else if (!prefixIsJoinSkip(Stmts, I))
              Ok = false;
          }
          Walk(Stmts[I].Body);
          Walk(Stmts[I].ElseBody);
          for (const auto &C : Stmts[I].Cases)
            Walk(C.Body);
          Walk(Stmts[I].DefaultBody);
          for (const auto &Clause : Stmts[I].EHClauseBodies)
            Walk(Clause);
        }
      };
  Walk(S.Body);
  Walk(S.ElseBody);
  return Ok && Saw && AnyIncoming;
}

static HighStmt makeVarAssign(const MedVar &V, const ExprPtr &Val);

/// Makes the value assignment Stmts[I] feed the join variable \p Dest. When
/// another statement still reads the SSA value it assigns, that definition
/// stays and a copy after it feeds the join. The copy is an ordinary
/// assignment of the join variable, not PHI clutter: fallthrough coverage
/// must see that this arm already assigns it. Returns the statements
/// inserted after I.
static size_t retargetJoinIncoming(std::vector<HighStmt> &Stmts, size_t I,
                                   const MedVar &Dest) {
  HighStmt &S = Stmts[I];
  const TypeRef Type = S.Dst ? S.Dst->Type : nullptr;
  if (S.Dst && (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
      !sameMedVar(S.Dst->Var, Dest) &&
      functionReadsVar(Stmts, S.Dst->Var, {&S})) {
    MedVar Next;
    ExprPtr NextVal;
    // A copy from an earlier retarget already feeds the join.
    if (I + 1 < Stmts.size() && isValueAssign(Stmts[I + 1], Next, NextVal) &&
        sameMedVar(Next, Dest) && NextVal && NextVal->Kind == ExprKind::Var &&
        sameMedVar(NextVal->Var, S.Dst->Var))
      return 0;
    Stmts.insert(Stmts.begin() + static_cast<long>(I) + 1,
                 makeVarAssign(Dest, HighExpr::makeVar(S.Dst->Var, Type)));
    return 1;
  }
  S.Dst = HighExpr::makeVar(Dest, Type);
  return 0;
}

static void retargetFallthroughIncomings(std::vector<HighStmt> &Stmts,
                                         const MedVar &Dest) {
  for (size_t J = Stmts.size(); J > 0;) {
    --J;
    if (isSkippablePad(Stmts[J]) || Stmts[J].Kind == StmtKind::Goto)
      continue;
    if (Stmts[J].Kind == StmtKind::If || Stmts[J].Kind == StmtKind::IfElse) {
      retargetFallthroughIncomings(Stmts[J].Body, Dest);
      if (Stmts[J].Kind == StmtKind::IfElse)
        retargetFallthroughIncomings(Stmts[J].ElseBody, Dest);
      return;
    }
    MedVar Incoming;
    ExprPtr Val;
    if (!isValueAssign(Stmts[J], Incoming, Val) || !Val)
      return;
    if (Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Load ||
        Val->Kind == ExprKind::Const)
      continue;
    if (Stmts[J].IsPhiCopy && Val->Kind == ExprKind::Var &&
        !sameJoinDest(Incoming, Dest))
      continue;
    retargetJoinIncoming(Stmts, J, Dest);
    return;
  }
}

static void retargetIncomingBeforeJoinGotos(std::vector<HighStmt> &Stmts,
                                            va_t Join, const MedVar &Dest) {
  for (HighStmt &S : Stmts) {
    retargetIncomingBeforeJoinGotos(S.Body, Join, Dest);
    retargetIncomingBeforeJoinGotos(S.ElseBody, Join, Dest);
    for (auto &C : S.Cases)
      retargetIncomingBeforeJoinGotos(C.Body, Join, Dest);
    retargetIncomingBeforeJoinGotos(S.DefaultBody, Join, Dest);
    for (auto &Clause : S.EHClauseBodies)
      retargetIncomingBeforeJoinGotos(Clause, Join, Dest);
  }
  for (size_t I = 0; I < Stmts.size(); ++I) {
    if (Stmts[I].Kind != StmtKind::Goto || Stmts[I].GotoTarget != Join)
      continue;
    MedVar Incoming;
    size_t AssignI = SIZE_MAX;
    if (destBeforeJoinGoto(Stmts, I, Incoming, &AssignI, &Dest) &&
        AssignI < Stmts.size()) {
      I += retargetJoinIncoming(Stmts, AssignI, Dest);
      continue;
    }
    retargetFallthroughIncomings(Stmts, Dest);
  }
}

static HighStmt makeVarAssign(const MedVar &V, const ExprPtr &Val) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Dst = HighExpr::makeVar(V, Val ? Val->Type : nullptr);
  S.Val = Val;
  return S;
}

static void retargetJoinAssigns(std::vector<HighStmt> &Body, const MedVar &V) {
  for (size_t I = 0; I < Body.size(); ++I) {
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(Body[I], Dest, Val) && sameJoinDest(Dest, V) &&
        !sameMedVar(Dest, V)) {
      I += retargetJoinIncoming(Body, I, V);
      continue;
    }
    HighStmt &S = Body[I];
    retargetJoinAssigns(S.Body, V);
    retargetJoinAssigns(S.ElseBody, V);
    for (auto &C : S.Cases)
      retargetJoinAssigns(C.Body, V);
    retargetJoinAssigns(S.DefaultBody, V);
    for (auto &Clause : S.EHClauseBodies)
      retargetJoinAssigns(Clause, V);
  }
}

/// Whether every `goto Join` in the arms of \p S ends a path that otherwise
/// falls through to the end of \p S. Removing such a jump only turns it into
/// that fallthrough; removing one that more work follows would run the work.
static bool joinGotosAreTail(const HighStmt &S, va_t Join) {
  auto Tail = [&](auto &&Self, const std::vector<HighStmt> &List,
                  bool ListIsTail) -> bool {
    size_t Last = List.size();
    while (Last > 0 && isSkippablePad(List[Last - 1]))
      --Last;
    for (size_t I = 0; I < List.size(); ++I) {
      const HighStmt &T = List[I];
      const bool AtTail = ListIsTail && I + 1 == Last;
      if (T.Kind == StmtKind::Goto && T.GotoTarget == Join && !AtTail)
        return false;
      const bool Conditional =
          T.Kind == StmtKind::If || T.Kind == StmtKind::IfElse;
      if (!Self(Self, T.Body, Conditional && AtTail) ||
          !Self(Self, T.ElseBody, Conditional && AtTail) ||
          !Self(Self, T.DefaultBody, false))
        return false;
      for (const auto &Case : T.Cases)
        if (!Self(Self, Case.Body, false))
          return false;
      for (const auto &Clause : T.EHClauseBodies)
        if (!Self(Self, Clause, false))
          return false;
    }
    return true;
  };
  return Tail(Tail, S.Body, true) && Tail(Tail, S.ElseBody, true);
}

static void stripAssignGotoJoin(std::vector<HighStmt> &Body, const MedVar &V,
                                va_t Join) {
  for (HighStmt &S : Body) {
    stripAssignGotoJoin(S.Body, V, Join);
    stripAssignGotoJoin(S.ElseBody, V, Join);
    for (auto &C : S.Cases)
      stripAssignGotoJoin(C.Body, V, Join);
    stripAssignGotoJoin(S.DefaultBody, V, Join);
    for (auto &Clause : S.EHClauseBodies)
      stripAssignGotoJoin(Clause, V, Join);
  }
  std::vector<HighStmt> Out;
  Out.reserve(Body.size());
  for (size_t I = 0; I < Body.size(); ++I) {
    if (Body[I].Kind == StmtKind::Goto && Body[I].GotoTarget == Join)
      continue;
    Out.push_back(std::move(Body[I]));
  }
  Body = std::move(Out);
}

static bool treeWritesJoinDest(const HighStmt &S, const MedVar &V) {
  bool Writes = false;
  walkStatementTree(S, [&](const HighStmt &T) {
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(T, Dest, Val) && Val && sameJoinDest(Dest, V) &&
        Val->Kind != ExprKind::Undef && Val->Kind != ExprKind::Load &&
        Val->Kind != ExprKind::Const)
      Writes = true;
  });
  return Writes;
}

namespace {
/// How paths leave a statement list: running past its end without having
/// assigned the join destination, or after assigning it.
struct JoinWriteFlow {
  bool Clean = false;
  bool Written = false;
};
} // namespace

static JoinWriteFlow joinWriteFlow(const std::vector<HighStmt> &Body,
                                   const MedVar &V, JoinWriteFlow Flow) {
  for (const HighStmt &S : Body) {
    if (!Flow.Clean && !Flow.Written)
      break;
    if (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) {
      const JoinWriteFlow Then = joinWriteFlow(S.Body, V, Flow);
      const JoinWriteFlow Else = S.Kind == StmtKind::IfElse
                                     ? joinWriteFlow(S.ElseBody, V, Flow)
                                     : Flow;
      Flow = {Then.Clean || Else.Clean, Then.Written || Else.Written};
      continue;
    }
    if (!stmtFallsThrough(S))
      return {};
    walkStatementTree(S, [&](const HighStmt &T) {
      MedVar Dest;
      ExprPtr Val;
      if (isValueAssign(T, Dest, Val) && Val && sameJoinDest(Dest, V) &&
          Val->Kind != ExprKind::Undef)
        Flow.Written = true;
    });
  }
  return Flow;
}

/// A path through \p Body assigns \p V and then runs past its end, so a
/// default laid out after \p Body still overwrites the value there. Only a
/// jump to the join skips that default.
static bool joinWriteFallsThrough(const std::vector<HighStmt> &Body,
                                  const MedVar &V) {
  return joinWriteFlow(Body, V, {true, false}).Written;
}

static bool treeHasSameAssign(const HighStmt &S, const MedVar &V,
                              const ExprPtr &Def) {
  bool Hit = false;
  if (!Def)
    return false;
  walkStatementTree(S, [&](const HighStmt &T) {
    MedVar Dest;
    ExprPtr Val;
    if (isValueAssign(T, Dest, Val) && Val && sameJoinDest(Dest, V) &&
        Val->structuralEq(*Def))
      Hit = true;
  });
  return Hit;
}

static bool stmtIsJoinClobber(const HighStmt &S) {
  if (isSkippablePad(S) || S.Kind == StmtKind::Goto)
    return true;
  MedVar Dest;
  ExprPtr Val;
  if (!isValueAssign(S, Dest, Val) || !Val)
    return false;
  return Val->Kind == ExprKind::Undef || Val->Kind == ExprKind::Const ||
         Val->Kind == ExprKind::Load || Val->Kind == ExprKind::Var ||
         S.IsPhiCopy || exprIsScalarMove(Val.get(), true);
}

static bool armIsJoinClobber(const std::vector<HighStmt> &Arm) {
  return std::all_of(Arm.begin(), Arm.end(), stmtIsJoinClobber);
}

static bool coverVarFallthrough(std::vector<HighStmt> &Body, const MedVar &V,
                                const ExprPtr &Def, va_t Join,
                                bool JoinJumpsStripped) {
  // True when every path that runs past the end has assigned V: no
  // default is needed there. False when some did and some did not.
  auto EndCovered = [&] {
    return !joinWriteFlow(Body, V, {true, false}).Clean;
  };
  // Any value the path leaves in V, a constant too, is its join value.
  auto AssignsV = [&](const HighStmt &S) {
    MedVar Dest;
    ExprPtr Val;
    return isValueAssign(S, Dest, Val) && Val && sameJoinDest(Dest, V) &&
           Val->Kind != ExprKind::Undef;
  };
  auto TreeAssignsV = [&](const std::vector<HighStmt> &Stmts) {
    bool Assigns = false;
    for (const HighStmt &S : Stmts)
      walkStatementTree(S, [&](const HighStmt &T) { Assigns |= AssignsV(T); });
    return Assigns;
  };
  size_t End = Body.size();
  while (End > 0 &&
         (isSkippablePad(Body[End - 1]) ||
          (isJoinClutter(Body[End - 1], V) && !AssignsV(Body[End - 1])) ||
          (Join && Body[End - 1].Kind == StmtKind::Goto &&
           Body[End - 1].GotoTarget == Join)))
    --End;
  if (End == 0) {
    Body.push_back(makeVarAssign(V, Def));
    return true;
  }
  HighStmt &Last = Body[End - 1];
  bool PrefixWrites = false;
  for (size_t K = 0; K + 1 < End; ++K)
    if (treeWritesJoinDest(Body[K], V))
      PrefixWrites = true;
  if (Last.Kind == StmtKind::If) {
    if (PrefixWrites) {
      // Only a jump to the join, written out or just stripped, lets the
      // if's arm keep its value; a jump anywhere else (a loop back edge,
      // say) leaves on a path of its own.
      bool ToJoin = false, Elsewhere = false;
      for (const HighStmt &S : Last.Body)
        if (S.Kind == StmtKind::Goto)
          (S.GotoTarget == Join ? ToJoin : Elsewhere) = true;
      if (Join && !Elsewhere && (ToJoin || JoinJumpsStripped) &&
          (armIsJoinClobber(Last.Body) || bodyIsSkipGoto(Last.Body))) {
        Last.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Last.Cond);
        Last.Body = {makeVarAssign(V, Def)};
        Last.ElseBody.clear();
        Last.Kind = StmtKind::If;
      }
      return EndCovered();
    }
    // An arm that jumps away or leaves V alone: every path falling out of
    // the if still needs the default, which then runs after it.
    if (Last.Body.empty() || bodyIsSkipGoto(Last.Body) ||
        (armIsJoinClobber(Last.Body) && !TreeAssignsV(Last.Body))) {
      Body.push_back(makeVarAssign(V, Def));
      return true;
    }
    if (!coverVarFallthrough(Last.Body, V, Def, Join, JoinJumpsStripped))
      return false;
    Last.Kind = StmtKind::IfElse;
    Last.ElseBody = {makeVarAssign(V, Def)};
    return true;
  }
  if (Last.Kind == StmtKind::IfElse) {
    if (PrefixWrites)
      return EndCovered();
    return coverVarFallthrough(Last.Body, V, Def, Join, JoinJumpsStripped) &&
           coverVarFallthrough(Last.ElseBody, V, Def, Join, JoinJumpsStripped);
  }
  MedVar Dest;
  ExprPtr Val;
  if (isValueAssign(Last, Dest, Val) && sameJoinDest(Dest, V))
    return true;
  // A write elsewhere in the arm covers only the paths it lies on.
  const JoinWriteFlow AtEnd = joinWriteFlow(Body, V, {true, false});
  if (!AtEnd.Clean)
    return true;
  if (AtEnd.Written)
    return false;
  Body.push_back(makeVarAssign(V, Def));
  return true;
}

static bool stmtHasCallOrStore(const HighStmt &S) {
  if (S.Kind == StmtKind::Call || S.Kind == StmtKind::Store)
    return true;
  MedVar Dest;
  ExprPtr Val;
  return isValueAssign(S, Dest, Val) && Val && Val->Kind == ExprKind::Call;
}

static bool isRealJoinValue(const HighExpr *V) {
  if (!V || V->Kind == ExprKind::Undef || V->Kind == ExprKind::Load ||
      V->Kind == ExprKind::Var || V->Kind == ExprKind::Phi)
    return false;
  if (V->Kind == ExprKind::Const)
    return true;
  return !exprIsScalarMove(V, false);
}

static bool peelJoinDefaultAssign(const HighStmt &S, MedVar &Dest,
                                  ExprPtr &Val) {
  if (isValueAssign(S, Dest, Val) && isRealJoinValue(Val.get()))
    return true;
  if (S.Kind != StmtKind::Block && S.Kind != StmtKind::Nop)
    return false;
  bool Found = false;
  for (const HighStmt &T : S.Body) {
    if (isSkippablePad(T))
      continue;
    MedVar InnerDest;
    ExprPtr InnerVal;
    if (!isValueAssign(T, InnerDest, InnerVal) || !InnerVal)
      return false;
    if (!isRealJoinValue(InnerVal.get()))
      continue;
    if (Found)
      return false;
    Dest = InnerDest;
    Val = InnerVal;
    Found = true;
  }
  return Found;
}

static bool isJoinValueGotoIf(const HighStmt &S, va_t Join,
                              const MedVar *Wanted, MedVar *Dest,
                              std::vector<HighStmt> *ThenWork) {
  if (S.Kind != StmtKind::If || !S.Cond || !S.ElseBody.empty() ||
      S.Body.empty() || S.Body.back().Kind != StmtKind::Goto)
    return false;
  const va_t Target = S.Body.back().GotoTarget;
  if (!Target || Target == InvalidVA || (Join && Target != Join))
    return false;
  MedVar Found;
  size_t AssignI = SIZE_MAX;
  if (!destBeforeJoinGoto(S.Body, S.Body.size() - 1, Found, &AssignI, Wanted))
    return false;
  if (Wanted && !sameJoinDest(Found, *Wanted))
    return false;
  if (AssignI >= S.Body.size())
    return false;
  if (Dest)
    *Dest = Found;
  if (ThenWork) {
    ThenWork->clear();
    for (size_t I = 0; I < S.Body.size(); ++I) {
      if (S.Body[I].Kind == StmtKind::Goto && S.Body[I].GotoTarget == Target)
        continue;
      MedVar ClutterDest;
      ExprPtr ClutterVal;
      const bool ValueAssign =
          isValueAssign(S.Body[I], ClutterDest, ClutterVal);
      const bool LoadForDest =
          ValueAssign && ClutterVal && ClutterVal->Kind == ExprKind::Load;
      if (I != AssignI && isJoinClutter(S.Body[I], Found) && !LoadForDest) {
        // A copy that another statement still reads is work, not clutter.
        const bool ClutterRead =
            ValueAssign && functionReadsVar(S.Body, ClutterDest);
        if (!ClutterRead)
          continue;
      }
      ThenWork->push_back(S.Body[I]);
      if (I == AssignI && Wanted && !sameMedVar(Found, *Wanted)) {
        const TypeRef Type = S.Body[I].Dst ? S.Body[I].Dst->Type : nullptr;
        // Another reader of this arm's own value keeps its definition; the
        // join variable receives a copy.
        if (functionReadsVar(S.Body, Found)) {
          ThenWork->push_back(
              makeVarAssign(*Wanted, HighExpr::makeVar(Found, Type)));
        } else {
          ThenWork->back().Dst = HighExpr::makeVar(*Wanted, Type);
        }
      }
    }
    if (ThenWork->empty())
      return false;
  }
  return true;
}

/// `if (c1) { dest=a; goto L; } if (c2) { dest=b; goto L; } dest=def;
/// use(dest)` plus an optional skip-goto to the default label. Turns the join
/// into if/else-if/else so later invert-skip does not see sibling gotos.
static bool foldJoinValueGotoChain(std::vector<HighStmt> &Body) {
  for (size_t I = 0; I < Body.size(); ++I) {
    va_t Join = 0;
    MedVar Dest;
    if (!isJoinValueGotoIf(Body[I], 0, nullptr, &Dest, nullptr))
      continue;
    Join = Body[I].Body.back().GotoTarget;

    struct Arm {
      size_t Index = 0;
      ExprPtr Cond;
      std::vector<HighStmt> ThenWork;
      std::vector<HighStmt> Leading;
    };
    std::vector<Arm> Arms;
    Arms.push_back({I, Body[I].Cond, {}, {}});

    size_t J = I + 1;
    while (J < Body.size() &&
           Arms.size() <
               ::neverd::limits::ir::
                   kHighCFSimplifyIfElseFoldJoinValueGotoChainArmsSizeLimit) {
      if (prefixOkForChain(Body[J])) {
        ++J;
        continue;
      }
      MedVar ArmDest;
      if (!isJoinValueGotoIf(Body[J], Join, &Dest, &ArmDest, nullptr))
        break;
      Arm Next;
      Next.Index = J;
      Next.Cond = Body[J].Cond;
      Arms.push_back(std::move(Next));
      ++J;
    }

    size_t LeadFrom = I + 1;
    for (size_t A = 1; A < Arms.size(); ++A) {
      Arms[A].Leading.assign(Body.begin() + static_cast<long>(LeadFrom),
                             Body.begin() + static_cast<long>(Arms[A].Index));
      LeadFrom = Arms[A].Index + 1;
    }

    size_t DefaultI = LeadFrom;
    while (DefaultI < Body.size() &&
           (isSkippablePad(Body[DefaultI]) ||
            (Body[DefaultI].Kind == StmtKind::Assign && Body[DefaultI].Val &&
             Body[DefaultI].Val->Kind == ExprKind::Undef)))
      ++DefaultI;
    if (DefaultI >= Body.size())
      continue;
    MedVar DefaultDest;
    ExprPtr DefaultVal;
    if (!peelJoinDefaultAssign(Body[DefaultI], DefaultDest, DefaultVal) ||
        !DefaultVal || !sameJoinDest(DefaultDest, Dest))
      continue;

    size_t UseI = DefaultI + 1;
    while (UseI < Body.size() && isSkippablePad(Body[UseI]))
      ++UseI;
    if (UseI >= Body.size() ||
        !((Body[UseI].Kind == StmtKind::Call ||
           Body[UseI].Kind == StmtKind::Return ||
           (Body[UseI].Kind == StmtKind::Assign && Body[UseI].Val &&
            Body[UseI].Val->Kind == ExprKind::Call)) &&
          stmtUsesJoinDest(Body[UseI], Dest)))
      continue;
    // The arms' jumps become fallthrough into the use. That holds only when
    // they jump to exactly that statement; a join past it skipped the use.
    if (AddrMap::entryAddress(Body[UseI]) != Join)
      continue;

    size_t SkipI = SIZE_MAX;
    ExprPtr SkipCond;
    std::vector<HighStmt> AfterSkip;
    const va_t DefaultAddr = Body[DefaultI].Addr;
    if (DefaultAddr && DefaultAddr != InvalidVA && I > 0) {
      size_t P = I;
      while (P > 0 && prefixOkForChain(Body[P - 1]))
        --P;
      if (P > 0 && Body[P - 1].Kind == StmtKind::If && Body[P - 1].Cond &&
          bodyIsSkipGoto(Body[P - 1].Body) &&
          Body[P - 1].Body.back().GotoTarget == DefaultAddr) {
        SkipI = P - 1;
        SkipCond = Body[P - 1].Cond;
        AfterSkip.assign(Body.begin() + static_cast<long>(P),
                         Body.begin() + static_cast<long>(I));
      }
    }

    // Each arm's work is built once the whole chain matched; deciding which
    // copies are clutter needs the function's other readers.
    bool ArmsHaveWork = true;
    for (size_t A = 0; A < Arms.size() && ArmsHaveWork; ++A) {
      MedVar ArmDest;
      ArmsHaveWork = A == 0
                         ? isJoinValueGotoIf(Body[I], 0, nullptr, &ArmDest,
                                             &Arms[A].ThenWork)
                         : isJoinValueGotoIf(Body[Arms[A].Index], Join, &Dest,
                                             &ArmDest, &Arms[A].ThenWork);
    }
    if (!ArmsHaveWork)
      continue;

    HighStmt Chain = makeVarAssign(Dest, DefaultVal);
    // The null path still gotos this address from outside the try. Keep it
    // on the synthesized else so that edge can join the same value.
    Chain.Addr = DefaultAddr;
    for (int A = static_cast<int>(Arms.size()) - 1; A >= 0; --A) {
      std::vector<HighStmt> ElseBody;
      if (A + 1 < static_cast<int>(Arms.size()))
        ElseBody = Arms[static_cast<size_t>(A) + 1].Leading;
      ElseBody.push_back(std::move(Chain));
      HighStmt IfE;
      IfE.Kind = StmtKind::IfElse;
      // The test keeps its address: a jump to it still evaluates this arm.
      IfE.Addr = Body[Arms[static_cast<size_t>(A)].Index].Addr;
      IfE.Cond = Arms[static_cast<size_t>(A)].Cond;
      IfE.Body = std::move(Arms[static_cast<size_t>(A)].ThenWork);
      IfE.ElseBody = std::move(ElseBody);
      Chain = std::move(IfE);
    }
    std::vector<HighStmt> Built;
    if (SkipI != SIZE_MAX && SkipCond) {
      HighStmt Outer;
      Outer.Kind = StmtKind::IfElse;
      Outer.Addr = Body[SkipI].Addr;
      Outer.Cond = std::move(SkipCond);
      Outer.Body = {makeVarAssign(Dest, DefaultVal)};
      Outer.ElseBody = std::move(AfterSkip);
      Outer.ElseBody.push_back(std::move(Chain));
      Built.push_back(std::move(Outer));
    } else {
      Built.push_back(std::move(Chain));
    }

    const size_t ReplaceBegin = SkipI != SIZE_MAX ? SkipI : I;
    // Pads, transfers, and copies the fold leaves behind must not be jump
    // targets; their labels would disappear.
    {
      std::set<va_t> Kept;
      walkStmts(Built, [&](const HighStmt &S) { Kept.insert(S.Addr); });
      std::set<va_t> Lost;
      walkStmts(
          std::vector<HighStmt>(Body.begin() + static_cast<long>(ReplaceBegin),
                                Body.begin() + static_cast<long>(DefaultI + 1)),
          [&](const HighStmt &S) {
            if (S.Addr && S.Addr != InvalidVA && !Kept.count(S.Addr))
              Lost.insert(S.Addr);
          });
      bool LostTarget = false;
      if (!Lost.empty()) {
        const std::set<va_t> Targets =
            enteredAddresses(IfElseFunctionBody ? *IfElseFunctionBody : Body);
        for (va_t Address : Lost)
          LostTarget = LostTarget || Targets.count(Address);
      }
      if (LostTarget)
        continue;
    }
    Body.erase(Body.begin() + static_cast<long>(ReplaceBegin),
               Body.begin() + static_cast<long>(DefaultI + 1));
    Body.insert(Body.begin() + static_cast<long>(ReplaceBegin),
                std::make_move_iterator(Built.begin()),
                std::make_move_iterator(Built.end()));
    return true;
  }
  return false;
}

/// True when a jump inside \p S lands inside \p S as well. The sink follows
/// each path to its first jump and takes that as the path leaving, which a
/// jump to a later label of the same arm does not.
static bool jumpsWithin(const HighStmt &S) {
  std::set<va_t> Inside, Targets;
  walkStatementTree(S, [&](const HighStmt &T) {
    if (T.Addr && T.Addr != InvalidVA)
      Inside.insert(T.Addr);
    if (T.Kind == StmtKind::Goto)
      Targets.insert(T.GotoTarget);
  });
  return std::any_of(Targets.begin(), Targets.end(),
                     [&](va_t Target) { return Inside.count(Target) != 0; });
}

static bool sinkJoinDefaultAssign(std::vector<HighStmt> &Body) {
  bool Changed = false;
  for (size_t P = 0; P + 1 < Body.size(); ++P) {
    HighStmt &Prev = Body[P];
    if ((Prev.Kind != StmtKind::If && Prev.Kind != StmtKind::IfElse) ||
        stmtHasStructuredRegion(Prev))
      continue;
    const va_t Join = uniqueNestedGoto(Prev);
    if (countStmtTree(Prev) >
            ::neverd::limits::ir::
                kHighCFSimplifyIfElseSinkJoinDefaultAssignCountStmtTreePrevLimit ||
        jumpsWithin(Prev))
      continue;
    size_t I = P + 1;
    size_t DefI = SIZE_MAX;
    MedVar Dest;
    ExprPtr Def;
    while (I < Body.size()) {
      MedVar Cur;
      ExprPtr Val;
      // A constant is a default only for a join jumps name (`v = 0;` after
      // `if (..) { v = x; goto J; }`); otherwise it is register clutter.
      if (isValueAssign(Body[I], Cur, Val) && Val &&
          Val->Kind != ExprKind::Undef && Val->Kind != ExprKind::Load &&
          (Val->Kind != ExprKind::Const || Join)) {
        size_t J = I + 1;
        while (J < Body.size() && isJoinClutter(Body[J], Cur) &&
               (!Join || Body[J].Addr != Join))
          ++J;
        // With a goto in Prev, the join is that goto's target.  A call or
        // return that merely reads the value elsewhere does not turn an
        // unrelated jump (into a loop, say) into a join edge.
        if (J < Body.size() && ((Join && Body[J].Addr == Join) ||
                                (!Join &&
                                 (Body[J].Kind == StmtKind::Call ||
                                  Body[J].Kind == StmtKind::Return) &&
                                 stmtUsesJoinDest(Body[J], Cur)))) {
          // Keep the last join-used assign. An earlier same-RegOff copy
          // (a fallthrough `lea` that still feeds another PHI) is not the
          // default; retargeting incoming onto that SSA leaves the call
          // reading a different version and DCE drops the real incoming.
          Dest = Cur;
          Def = Val;
          DefI = I;
        }
        ++I;
        continue;
      }
      if (Body[I].Kind == StmtKind::Call || Body[I].Kind == StmtKind::Store)
        break;
      if (isSkippablePad(Body[I])) {
        ++I;
        continue;
      }
      break;
    }
    if (!Def || DefI >= Body.size()) {
      continue;
    }
    // The default moves ahead of the statements between the if and its old
    // place. None of them may define what it reads or read what it defines,
    // and a call, being work, may only move when nothing runs in between.
    const bool DefIsWork = exprHasObservableEffect(Def.get());
    bool MovesAcrossUse = false;
    for (size_t K = P + 1; K < DefI && !MovesAcrossUse; ++K) {
      if (isSkippablePad(Body[K]))
        continue;
      MedVar Written;
      ExprPtr WrittenVal;
      MovesAcrossUse = DefIsWork ||
                       (isValueAssign(Body[K], Written, WrittenVal) &&
                        exprUsesVar(Def.get(), Written)) ||
                       stmtUsesJoinDest(Body[K], Dest);
    }
    if (MovesAcrossUse)
      continue;
    // Only an `if` gives the default a new home for its label. Erasing an
    // entered default under an if/else would lose the jump's target. A jump
    // to anything between the if and the default runs into the default
    // there, which a default moved into an arm no longer does.
    bool EnteredBefore = false;
    for (size_t K = P + 1; K < DefI && !EnteredBefore; ++K)
      walkStatementTree(Body[K], [&](const HighStmt &N) {
        EnteredBefore |= isFunctionJumpTarget(N.Addr, Body);
      });
    if (EnteredBefore || (Prev.Kind == StmtKind::IfElse &&
                          isFunctionJumpTarget(Body[DefI].Addr, Body)))
      continue;
    // That home keeps the label only when the default is its whole
    // instruction. Statements of the instruction left in place keep its
    // address too, and a jump resolved to them skips the default.
    const va_t DefAddr = Body[DefI].Addr;
    const bool SharesInstruction =
        (DefI > 0 && Body[DefI - 1].Addr == DefAddr) ||
        (DefI + 1 < Body.size() && Body[DefI + 1].Addr == DefAddr);
    if (SharesInstruction && isFunctionJumpTarget(DefAddr, Body))
      continue;
    // The join edges become fallthrough; a jump that skips later work in its
    // arm cannot.
    if (Join && !joinGotosAreTail(Prev, Join))
      continue;
    const bool HasJoinIncoming =
        Join && everyJoinGotoHasIncoming(Prev, Join, &Dest);
    const bool WritesDest = treeWritesJoinDest(Prev, Dest);
    if (!HasJoinIncoming && !WritesDest)
      continue;
    // A join jump skips everything between the if and its label.  Once it
    // falls through, all of that but the moved default would run on its path
    // too: a call, or a copy another join value relies on.
    if (HasJoinIncoming) {
      bool SkipsWork = false;
      for (size_t K = P + 1; K < Body.size() && Body[K].Addr != Join; ++K)
        SkipsWork |= K != DefI && !isSkippablePad(Body[K]);
      if (SkipsWork)
        continue;
    }
    // The arms keep what they wrote as the join value. That holds for a write
    // that jumps to the join, not for one that runs on into the default.
    if (joinWriteFallsThrough(Prev.Body, Dest) ||
        joinWriteFallsThrough(Prev.ElseBody, Dest))
      continue;
    if (treeHasSameAssign(Prev, Dest, Def))
      continue;
    // Rewrite a copy: the default can only move when every path that falls
    // out of the arms without a value can take it.
    HighStmt Next = Prev;
    if (HasJoinIncoming) {
      retargetIncomingBeforeJoinGotos(Next.Body, Join, Dest);
      retargetIncomingBeforeJoinGotos(Next.ElseBody, Join, Dest);
      retargetJoinAssigns(Next.Body, Dest);
      retargetJoinAssigns(Next.ElseBody, Dest);
      stripAssignGotoJoin(Next.Body, Dest, Join);
      stripAssignGotoJoin(Next.ElseBody, Dest, Join);
    }
    if (!coverVarFallthrough(Next.Body, Dest, Def, Join, HasJoinIncoming))
      continue;
    if (Next.Kind == StmtKind::If) {
      Next.Kind = StmtKind::IfElse;
      HighStmt Else = makeVarAssign(Dest, Def);
      Else.Addr = Body[DefI].Addr;
      Next.ElseBody = {std::move(Else)};
    } else if (!coverVarFallthrough(Next.ElseBody, Dest, Def, Join,
                                    HasJoinIncoming)) {
      continue;
    }
    Prev = std::move(Next);
    Body.erase(Body.begin() + static_cast<long>(DefI));
    Changed = true;
    break;
  }
  return Changed;
}

bool sinkJoinDefaultsLate(HighFunc &Func,
                          const std::set<va_t> &DispatcherEntries) {
  // Late rewrites leave new `if (..) { v = x; goto J; } v = d; J:` shapes
  // after structureIfElse has run; give the same sink another look.  A
  // nested list is entered by jumps from outside it as well.
  const DispatcherEntryScope Dispatched(Func.Body, DispatcherEntries);
  const FunctionLabelScope Labels(Func.Body);
  bool Changed = false;
  std::function<void(std::vector<HighStmt> &)> Visit =
      [&](std::vector<HighStmt> &L) {
        for (int Sinks = 0;
             Sinks <
                 ::neverd::limits::ir::kHighCFSimplifyIfElseVisitSinksLimit &&
             sinkJoinDefaultAssign(L);
             ++Sinks)
          Changed = true;
        for (HighStmt &S : L) {
          Visit(S.Body);
          Visit(S.ElseBody);
          for (auto &C : S.Cases)
            Visit(C.Body);
          Visit(S.DefaultBody);
          for (auto &ClauseBody : S.EHClauseBodies)
            Visit(ClauseBody);
        }
      };
  Visit(Func.Body);
  return Changed;
}

//===----------------------------------------------------------------------===//
// structureIfElse — fold if(cond){goto} patterns into if/else trees
//===----------------------------------------------------------------------===//

static bool structureIfElseList(std::vector<HighStmt> &Body, int MaxPasses,
                                const MedFunc *Med,
                                bool ChildrenStructured = false);

/// \p IsTarget tells whether a goto may enter an address; it is asked only
/// once a pair of guards could fold, which is rare.  \p Readers counts the
/// function \p Body is a list of, and follows the folds made here.
static bool dropDuplicateSkipGotos(std::vector<HighStmt> &Body,
                                   llvm::function_ref<bool(va_t)> IsTarget,
                                   VariableReaders &Readers) {
  bool Changed = false;
  for (int I = 0; I < static_cast<int>(Body.size()); ++I) {
    HighStmt &Stmt = Body[I];
    if (Stmt.Kind != StmtKind::If || !Stmt.Cond || !bodyIsSkipGoto(Stmt.Body))
      continue;
    const va_t SkipTo = Stmt.Body.back().GotoTarget;
    size_t J = static_cast<size_t>(I) + 1;
    while (J < Body.size() && prefixOkForChain(Body[J]))
      ++J;
    if (J >= Body.size() || Body[J].Kind != StmtKind::If || !Body[J].Cond ||
        !bodyIsSkipGoto(Body[J].Body) ||
        Body[J].Body.back().GotoTarget != SkipTo)
      continue;
    // The prefix is erased by this fold. A second call to the same function
    // can use different inputs or have effects, and a value produced between
    // the guards may still feed the fallthrough work after the second guard.
    if (exprHasObservableEffect(Stmt.Cond.get()) ||
        exprHasObservableEffect(Body[J].Cond.get()))
      continue;
    // Another goto may enter the erased prefix or the second guard; folding
    // would leave that jump without a target.
    bool Entered = false;
    for (size_t K = static_cast<size_t>(I) + 1; K <= J && !Entered; ++K)
      walkStatementTree(Body[K], [&](const HighStmt &N) {
        Entered |= N.Addr && N.Addr != InvalidVA && IsTarget(N.Addr);
      });
    if (Entered)
      continue;
    bool PrefixSafe = true;
    // The fold erases the prefix and the second guard. A jump out of this
    // list can reach a reader elsewhere, so no statement outside that range
    // may read a prefix value: the function must have no more readers of it
    // than the range holds.
    std::optional<VariableReaders::Counts> Erased;
    const auto erased = [&]() -> const VariableReaders::Counts & {
      if (!Erased) {
        Erased.emplace();
        for (size_t K = static_cast<size_t>(I) + 1; K <= J; ++K)
          walkStatementTree(Body[K], [&](const HighStmt &N) {
            VariableReaders::count(N, *Erased);
          });
      }
      return *Erased;
    };
    const auto readOutside = [&](const MedVar &V) {
      const unsigned Function = Readers.of(V);
      return Function &&
             Function >
                 erased().lookup(VariableReaders::Key(V.Kind, V.Id, V.SSAVer));
    };
    for (size_t K = static_cast<size_t>(I) + 1; K < J; ++K) {
      const HighStmt &Prefix = Body[K];
      if (isEmptyLabel(Prefix))
        continue;
      if (Prefix.Kind != StmtKind::Assign || !Prefix.Dst ||
          Prefix.Dst->Kind != ExprKind::Var ||
          exprHasObservableEffect(Prefix.Val.get()) ||
          readOutside(Prefix.Dst->Var)) {
        PrefixSafe = false;
        break;
      }
    }
    if (!PrefixSafe)
      continue;
    // The merged test runs the first guard's edge copies on both paths, so
    // the second guard must make the same ones.
    if (!std::equal(Stmt.Body.begin(), Stmt.Body.end(), Body[J].Body.begin(),
                    Body[J].Body.end(),
                    [](const HighStmt &A, const HighStmt &B) {
                      return A.str() == B.str();
                    }))
      continue;
    auto NextCond = composePrefixesIntoCond(Body, static_cast<size_t>(I) + 1, J,
                                            Body[J].Cond);
    const bool Same = NextCond && sameTruth(Stmt.Cond.get(), NextCond->get());
    if (Same) {
      Readers.forget(erased());
      Body.erase(Body.begin() + static_cast<long>(I) + 1,
                 Body.begin() + static_cast<long>(J) + 1);
      Changed = true;
      --I;
      continue;
    }
    if (!NextCond)
      continue;
    Readers.forget(erased());
    Readers.forget(Stmt);
    Stmt.Cond =
        HighExpr::makeBinop(NdOp::BOOL_OR, Stmt.Cond, std::move(*NextCond));
    Readers.count(Stmt);
    Body.erase(Body.begin() + static_cast<long>(I) + 1,
               Body.begin() + static_cast<long>(J) + 1);
    Changed = true;
    --I;
  }
  return Changed;
}

static void dropDuplicateSkipGotosNested(std::vector<HighStmt> &Body,
                                         const std::set<va_t> &Targets,
                                         VariableReaders &Readers) {
  for (HighStmt &S : Body) {
    dropDuplicateSkipGotosNested(S.Body, Targets, Readers);
    dropDuplicateSkipGotosNested(S.ElseBody, Targets, Readers);
    dropDuplicateSkipGotosNested(S.DefaultBody, Targets, Readers);
    for (auto &C : S.Cases)
      dropDuplicateSkipGotosNested(C.Body, Targets, Readers);
    for (auto &Clause : S.EHClauseBodies)
      dropDuplicateSkipGotosNested(Clause, Targets, Readers);
  }
  dropDuplicateSkipGotos(
      Body, [&](va_t Address) { return Targets.count(Address); }, Readers);
}

static void foldJoinValueGotoChainNested(std::vector<HighStmt> &Body) {
  for (HighStmt &S : Body) {
    foldJoinValueGotoChainNested(S.Body);
    foldJoinValueGotoChainNested(S.ElseBody);
    foldJoinValueGotoChainNested(S.DefaultBody);
    for (auto &C : S.Cases)
      foldJoinValueGotoChainNested(C.Body);
    for (auto &Clause : S.EHClauseBodies)
      foldJoinValueGotoChainNested(Clause);
  }
  while (foldJoinValueGotoChain(Body))
    ;
}

namespace {

/// Ownership for consecutive runs consumed in list order. Original positions
/// stay valid while planning: a previously consumed goto remains outside every
/// later candidate, even after it becomes nested in an earlier owner.
class ExternalSkipOwnership {
  const std::vector<HighStmt> &Body;
  std::map<va_t, size_t> Entries;
  std::vector<size_t> NextAddress;
  std::map<va_t, std::pair<size_t, size_t>> GotoSources;

  size_t targetIndex(va_t Target) const {
    const auto It = Entries.lower_bound(Target);
    if (It != Entries.end() && It->first == Target)
      return It->second;
    if (IfElseFunctionStarts && IfElseFunctionStarts->count(Target))
      return SIZE_MAX;
    return It != Entries.end() && It->first - Target <= 16 ? It->second
                                                           : SIZE_MAX;
  }

public:
  explicit ExternalSkipOwnership(const std::vector<HighStmt> &Body)
      : Body(Body), NextAddress(Body.size(), SIZE_MAX) {
    for (size_t I = Body.size(); I-- > 0;) {
      if (const va_t Address = AddrMap::entryAddress(Body[I])) {
        auto [It, Inserted] = Entries.try_emplace(Address, I);
        if (!Inserted) {
          NextAddress[I] = It->second;
          It->second = I;
        }
      }
      walkStatementTree(Body[I], [&](const HighStmt &S) {
        if (S.Kind != StmtKind::Goto)
          return;
        auto [It, Inserted] =
            GotoSources.try_emplace(S.GotoTarget, std::make_pair(I, I));
        if (!Inserted)
          It->second.first = I;
      });
    }
  }

  bool owns(size_t Owner, size_t End) const {
    for (size_t K = Owner + 1; K < End; ++K) {
      const va_t Address = AddrMap::entryAddress(Body[K]);
      const auto Entry = Entries.find(Address);
      if (Entry == Entries.end() || Entry->second != K)
        continue;
      // findTargetIndex accepts an exact entry or the nearest surviving
      // address up to 16 bytes later. Inspect only gotos in that interval.
      auto It = GotoSources.lower_bound(Address > 16 ? Address - 16 : 0);
      for (; It != GotoSources.end() && It->first <= Address; ++It) {
        const auto [First, Last] = It->second;
        if ((First < Owner || Last >= End) && targetIndex(It->first) == K)
          return false;
      }
    }
    return true;
  }

  void consume(size_t Start, size_t End) {
    for (size_t K = Start; K < End; ++K) {
      auto It = Entries.find(AddrMap::entryAddress(Body[K]));
      if (It == Entries.end() || It->second != K)
        continue;
      if (NextAddress[K] == SIZE_MAX)
        Entries.erase(It);
      else
        It->second = NextAddress[K];
    }
  }
};

} // namespace

/// `if (c) goto L_out; work; goto L_cleanup;` when L_out is not inside the
/// work. Cleanup is the next top-level goto, not the list tail, so a later
/// sibling label stays put. Cond may contain a call.
static bool invertExternalSkipGoto(std::vector<HighStmt> &Body) {
  std::optional<ExternalSkipOwnership> Ownership;
  std::vector<std::pair<size_t, size_t>> Runs;
  for (size_t I = 0; I < Body.size(); ++I) {
    const HighStmt &Stmt = Body[I];
    if (Stmt.Kind != StmtKind::If || !Stmt.Cond || !bodyIsSkipGoto(Stmt.Body))
      continue;
    const va_t Target = Stmt.Body.back().GotoTarget;
    const size_t NextI = I + 1;
    if (NextI >= Body.size())
      continue;
    size_t CleanupI = SIZE_MAX;
    for (size_t K = NextI;
         K < Body.size() &&
         K - NextI < ::neverd::limits::ir::
                         kHighCFSimplifyIfElseInvertExternalSkipGotoKNextILimit;
         ++K) {
      if (Body[K].Kind == StmtKind::Goto && Body[K].GotoTarget &&
          Body[K].GotoTarget != InvalidVA) {
        CleanupI = K;
        break;
      }
    }
    if (CleanupI == SIZE_MAX || Body[CleanupI].GotoTarget == Target)
      continue;
    if (findSkipTargetInList(Body, NextI, Target, CleanupI + 1) != SIZE_MAX)
      continue;
    if (llvm::any_of(Stmt.Body, [](const HighStmt &S) {
          return hasSeveralStarts(S.Addr) && IfElseFunctionTargets &&
                 IfElseFunctionTargets->count(S.Addr);
        }))
      continue;
    if (!Ownership)
      Ownership.emplace(Body);
    if (!Ownership->owns(I, CleanupI + 1))
      continue;
    Runs.emplace_back(I, CleanupI + 1);
    Ownership->consume(NextI, CleanupI + 1);
    I = CleanupI;
  }
  if (Runs.empty())
    return false;
  Ownership.reset();

  // Compact once. Erasing each accepted run separately shifts the entire
  // remaining statement vector once per conditional.
  size_t Source = 0;
  size_t Destination = 0;
  auto KeepUntil = [&](size_t End) {
    for (; Source < End; ++Source, ++Destination)
      if (Source != Destination)
        Body[Destination] = std::move(Body[Source]);
  };
  for (const auto [Owner, End] : Runs) {
    KeepUntil(Owner);
    auto &Stmt = Body[Owner];
    std::vector<HighStmt> ThenBody;
    ThenBody.reserve(End - Owner - 1);
    for (size_t K = Owner + 1; K < End; ++K)
      ThenBody.push_back(std::move(Body[K]));
    Stmt.Kind = StmtKind::IfElse;
    Stmt.Cond = invertHighCond(Stmt.Cond);
    Stmt.ElseBody = std::move(Stmt.Body);
    Stmt.Body = std::move(ThenBody);
    KeepUntil(Owner + 1);
    Source = End;
  }
  KeepUntil(Body.size());
  Body.resize(Destination);
  return true;
}

static void invertExternalSkipGotoNested(std::vector<HighStmt> &Body) {
  for (HighStmt &S : Body) {
    invertExternalSkipGotoNested(S.Body);
    invertExternalSkipGotoNested(S.ElseBody);
    invertExternalSkipGotoNested(S.DefaultBody);
    for (auto &C : S.Cases)
      invertExternalSkipGotoNested(C.Body);
    for (auto &Clause : S.EHClauseBodies)
      invertExternalSkipGotoNested(Clause);
  }
  invertExternalSkipGoto(Body);
}

/// `if (c) goto L; work; goto L` is `if (!c) { work } goto L`. invertExternal
/// leaves this shape because both gotos share a target. Do not steal a later
/// sibling skip.
static bool foldSameTargetSkipGoto(std::vector<HighStmt> &Body) {
  bool Changed = false;
  for (int I = 0; I < static_cast<int>(Body.size()); ++I) {
    HighStmt &Stmt = Body[I];
    // This fold clears the taken arm. A PHI edge copy before its goto is a
    // real write, even when the arm otherwise looks like a skip; dropping it
    // leaves the shared target's value undefined on that incoming path.
    if (Stmt.Kind != StmtKind::If || !Stmt.Cond || Stmt.Body.size() != 1 ||
        !bodyIsSkipGoto(Stmt.Body) || hasEnteredArm(Stmt, Stmt.Body))
      continue;
    const va_t Target = Stmt.Body.back().GotoTarget;
    const size_t NextI = static_cast<size_t>(I) + 1;
    if (NextI >= Body.size())
      continue;
    size_t CleanupI = SIZE_MAX;
    for (size_t K = NextI;
         K < Body.size() &&
         K - NextI < ::neverd::limits::ir::
                         kHighCFSimplifyIfElseFoldSameTargetSkipGotoKNextILimit;
         ++K) {
      if (Body[K].Kind == StmtKind::Goto && Body[K].GotoTarget &&
          Body[K].GotoTarget != InvalidVA) {
        CleanupI = K;
        break;
      }
    }
    if (CleanupI == SIZE_MAX || Body[CleanupI].GotoTarget != Target)
      continue;
    const size_t TargetInRest = findSkipTargetInList(Body, NextI, Target);
    if (TargetInRest != SIZE_MAX && TargetInRest < CleanupI)
      continue;
    if (!rangeHasObservableWork(Body, NextI, CleanupI))
      continue;
    Stmt.Cond = invertHighCond(std::move(Stmt.Cond));
    Stmt.Body.clear();
    Stmt.Body.reserve(CleanupI - NextI);
    for (size_t K = NextI; K < CleanupI; ++K)
      Stmt.Body.push_back(std::move(Body[K]));
    Body.erase(Body.begin() + static_cast<long>(NextI),
               Body.begin() + static_cast<long>(CleanupI));
    Changed = true;
  }
  return Changed;
}

static void foldSameTargetSkipGotoNested(std::vector<HighStmt> &Body) {
  for (HighStmt &S : Body) {
    foldSameTargetSkipGotoNested(S.Body);
    foldSameTargetSkipGotoNested(S.ElseBody);
    foldSameTargetSkipGotoNested(S.DefaultBody);
    for (auto &C : S.Cases)
      foldSameTargetSkipGotoNested(C.Body);
    for (auto &Clause : S.EHClauseBodies)
      foldSameTargetSkipGotoNested(Clause);
  }
  foldSameTargetSkipGoto(Body);
}

static size_t nextNonNopIndex(const std::vector<HighStmt> &Body, size_t I) {
  size_t Next = I;
  while (Next < Body.size() &&
         (Body[Next].Kind == StmtKind::Nop ||
          (Body[Next].Kind == StmtKind::Block && Body[Next].Body.empty())))
    ++Next;
  return Next;
}

static bool sameFallthroughLabel(va_t Target, va_t Fallthrough) {
  if (!Target || !Fallthrough || Target == InvalidVA ||
      Fallthrough == InvalidVA)
    return false;
  // Adjacent native blocks can be only a few bytes apart yet assign different
  // join values. Dropping the transfer requires the exact continuation.
  return Target == Fallthrough;
}

/// How many statements of the function being simplified start \p Addr, or
/// 0 when no function is installed.
static unsigned functionStartCount(va_t Addr) {
  if (!IfElseFunctionBody || !Addr || Addr == InvalidVA)
    return 0;
  unsigned Count = 0;
  walkAddressGroups(*IfElseFunctionBody,
                    [&](const HighStmt &S, bool StartsGroup) {
                      if (StartsGroup && S.Addr == Addr)
                        ++Count;
                    });
  return Count;
}

/// `if (c) { T; goto L; } S...` ending a list that falls through into L:
/// S runs only when c is false, and falling off the list reaches L as the
/// jump does, so S becomes the else arm.  L must start exactly one
/// statement, or the jump might resolve elsewhere.
static bool moveRestToElseAtFallthrough(std::vector<HighStmt> &Body,
                                        va_t FallthroughTarget, size_t I) {
  HighStmt &Stmt = Body[I];
  if (Stmt.Kind != StmtKind::If || !Stmt.Cond || !Stmt.ElseBody.empty() ||
      Stmt.Body.empty() || Stmt.Body.back().Kind != StmtKind::Goto)
    return false;
  const va_t Target = Stmt.Body.back().GotoTarget;
  if (!sameFallthroughLabel(Target, FallthroughTarget) ||
      nextNonNopIndex(Body, I + 1) >= Body.size())
    return false;
  AddrMap AM;
  AM.rebuild(Body);
  if (findTargetIndex(AM, Target) != SIZE_MAX ||
      functionStartCount(Target) != 1)
    return false;
  // A jump carrying an entered label keeps it as an empty block.
  HighStmt &Jump = Stmt.Body.back();
  const bool Entered = (Stmt.Body.size() == 1 ||
                        Stmt.Body[Stmt.Body.size() - 2].Addr != Jump.Addr) &&
                       Jump.Addr && Jump.Addr != InvalidVA &&
                       enteredAddresses(*IfElseFunctionBody).count(Jump.Addr);
  if (Entered) {
    HighStmt Anchor;
    Anchor.Kind = StmtKind::Block;
    Anchor.Addr = Jump.Addr;
    Jump = std::move(Anchor);
  } else {
    Stmt.Body.pop_back();
  }
  Stmt.Kind = StmtKind::IfElse;
  Stmt.ElseBody.assign(std::make_move_iterator(Body.begin() + I + 1),
                       std::make_move_iterator(Body.end()));
  Body.erase(Body.begin() + I + 1, Body.end());
  if (Stmt.Body.empty()) {
    Stmt.Kind = StmtKind::If;
    Stmt.Cond = invertHighCond(Stmt.Cond);
    Stmt.Body = std::move(Stmt.ElseBody);
    Stmt.ElseBody.clear();
  }
  return true;
}

/// `if (c) { T } else { copies; goto L; } L:` can fall through after the
/// copies. A nested last IfElse may fall through the parent into L
/// (`FallthroughTarget`). A distant L stays an else-goto.
static bool flattenElseGotoNextLabel(std::vector<HighStmt> &Body,
                                     va_t FallthroughTarget) {
  bool Changed = false;
  // Dropping an else-arm jump changes no entry address or index in Body.
  std::optional<AddrMap> AM;
  for (int I = 0; I < static_cast<int>(Body.size()); ++I) {
    HighStmt &Stmt = Body[I];
    if (Stmt.Kind != StmtKind::IfElse || !ifBodyIsOnlyGoto(Stmt.ElseBody))
      continue;
    const va_t Target = uniqueExitGoto(Stmt.ElseBody);
    if (!Target || Target == InvalidVA || hasSeveralStarts(Target))
      continue;
    if (!AM)
      AM.emplace().rebuild(Body);
    const size_t TargetIndex = findTargetIndex(*AM, Target);
    const size_t NextI = nextNonNopIndex(Body, static_cast<size_t>(I) + 1);
    const bool ParentFallthrough =
        TargetIndex == SIZE_MAX && NextI >= Body.size() &&
        sameFallthroughLabel(Target, FallthroughTarget);
    if (TargetIndex != NextI && !ParentFallthrough)
      continue;
    trimMergeGoto(Stmt.ElseBody, Target);
    if (Stmt.ElseBody.empty())
      Stmt.Kind = StmtKind::If;
    Changed = true;
  }
  return Changed;
}

static void flattenElseGotoNextLabelNested(std::vector<HighStmt> &Body,
                                           va_t FallthroughTarget) {
  for (size_t I = 0; I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    // Keep a labeled empty block; skipping it would lose L and miss a nested
    // `else goto L` that falls through the parent into that label.
    const size_t NextRaw = I + 1;
    va_t ChildFall = FallthroughTarget;
    if (NextRaw < Body.size()) {
      ChildFall = AddrMap::entryAddress(Body[NextRaw]);
      if (!ChildFall) {
        // A statement without an address still runs before whatever follows
        // this list, so S falls into the parent's continuation only when
        // nothing is left to run; otherwise its continuation has no label.
        const size_t NextI = nextNonNopIndex(Body, NextRaw);
        ChildFall = NextI < Body.size() ? AddrMap::entryAddress(Body[NextI])
                                        : FallthroughTarget;
      }
    }
    // Both arms of an if (and a block or try body) run into what follows S.
    // A loop body runs into its next iteration, and a case or handler body
    // into a continuation that is no address here; a jump there only drops
    // when its target is the next statement of that body itself.
    const bool Loop = S.Kind == StmtKind::While ||
                      S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For;
    flattenElseGotoNextLabelNested(S.Body, Loop ? 0 : ChildFall);
    flattenElseGotoNextLabelNested(S.ElseBody, ChildFall);
    flattenElseGotoNextLabelNested(S.DefaultBody, 0);
    for (auto &C : S.Cases)
      flattenElseGotoNextLabelNested(C.Body, 0);
    for (auto &Clause : S.EHClauseBodies)
      flattenElseGotoNextLabelNested(Clause, 0);
  }
  flattenElseGotoNextLabel(Body, FallthroughTarget);
}

/// What runs after each statement list for moveRestToElseAtFallthrough: the
/// statement after an if/else, block or try once an arm or the protected
/// body falls off its end, and the same after an __except handler.  A loop
/// body, a case, and a __finally (which returns to the unwinder when it runs
/// for an exception) continue nowhere fixed.
static bool elseArmsForFallthroughJumpsIn(std::vector<HighStmt> &Body,
                                          va_t FallthroughTarget) {
  bool Changed = false;
  for (size_t I = 0; I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    va_t ChildFall = FallthroughTarget;
    if (I + 1 < Body.size()) {
      const size_t NextI = nextNonNopIndex(Body, I + 1);
      ChildFall = AddrMap::entryAddress(Body[I + 1]);
      if (!ChildFall)
        ChildFall = NextI < Body.size() ? AddrMap::entryAddress(Body[NextI])
                                        : FallthroughTarget;
    }
    const bool Loop = S.Kind == StmtKind::While ||
                      S.Kind == StmtKind::DoWhile || S.Kind == StmtKind::For;
    Changed |= elseArmsForFallthroughJumpsIn(S.Body, Loop ? 0 : ChildFall);
    Changed |= elseArmsForFallthroughJumpsIn(S.ElseBody, ChildFall);
    Changed |= elseArmsForFallthroughJumpsIn(S.DefaultBody, 0);
    for (auto &C : S.Cases)
      Changed |= elseArmsForFallthroughJumpsIn(C.Body, 0);
    for (size_t K = 0; K < S.EHClauseBodies.size(); ++K) {
      const bool Except = S.Kind == StmtKind::SEHTry &&
                          K < S.EHClauses.size() &&
                          S.EHClauses[K].Kind == HighEHClauseKind::SEHExcept;
      Changed |= elseArmsForFallthroughJumpsIn(S.EHClauseBodies[K],
                                               Except ? ChildFall : 0);
    }
  }
  for (size_t I = 0; I < Body.size(); ++I)
    Changed |= moveRestToElseAtFallthrough(Body, FallthroughTarget, I);
  return Changed;
}

/// Statements of \p Stmts that begin a group at \p Addr, the only ones a jump
/// there can land on: a first child sharing its parent's address prints under
/// the parent's label.  \p Found is set to the last of them.
static unsigned groupStartsAt(std::vector<HighStmt> &Stmts, va_t Addr,
                              va_t Parent, HighStmt *&Found) {
  unsigned Count = 0;
  for (size_t I = 0; I < Stmts.size(); ++I) {
    HighStmt &S = Stmts[I];
    if (S.Addr == Addr && Addr != (I == 0 ? Parent : Stmts[I - 1].Addr)) {
      ++Count;
      Found = &S;
    }
    Count += groupStartsAt(S.Body, Addr, S.Addr, Found);
    Count += groupStartsAt(S.ElseBody, Addr, 0, Found);
    for (auto &C : S.Cases)
      Count += groupStartsAt(C.Body, Addr, 0, Found);
    Count += groupStartsAt(S.DefaultBody, Addr, 0, Found);
    for (auto &ClauseBody : S.EHClauseBodies)
      Count += groupStartsAt(ClauseBody, Addr, 0, Found);
  }
  return Count;
}

/// A branch can bypass the checks at the start of an except region and
/// enter the successful arm of the last one. Leave on the short edges,
/// after their own copies, and keep the common work inside the same try.
static bool guardTrySuccess(HighFunc &Func, HighStmt &Try, const HighStmt &Next,
                            GotoUses &Uses) {
  const va_t After = Next.Addr;
  auto &Body = Try.Body;
  if (!Try.EHIsReducible || Try.EHClauses.size() != 1 ||
      Try.EHClauses.front().Kind != HighEHClauseKind::SEHExcept || !After ||
      After == InvalidVA || Body.size() < 2)
    return false;
  auto &First = Body.front();
  if (First.Kind != StmtKind::If || !First.Cond || !First.ElseBody.empty() ||
      First.Body.size() != 1 || First.Body.front().Kind != StmtKind::Goto)
    return false;
  auto Private = [&](const HighStmt &S) {
    return !S.AbnormalExit && !S.LeavesTry && !isBranchEntry(S, Uses) &&
           S.CxxContinuationReturnTargets.empty();
  };
  const auto &Skip = First.Body.front();
  const va_t Target = Skip.GotoTarget;
  if (!Private(First) || !Private(Skip) || Target == After ||
      !isJumpedTo(Target, Uses) || Uses.at(Target) != 1)
    return false;
  auto Step = [&](const HighStmt &S) {
    return Private(S) &&
           (S.Kind == StmtKind::Assign || S.Kind == StmtKind::Store ||
            S.Kind == StmtKind::Call || isEmptyLabel(S));
  };
  size_t At = 1;
  while (At < Body.size() && Step(Body[At]))
    ++At;
  if (At == Body.size())
    return false;
  // Only a location-free scalar edge copy can be needed on each
  // outcome. Never duplicate a load, a call or a labelled instruction.
  const HighStmt *Copy = nullptr;
  for (size_t I = At + 1; I < Body.size(); ++I) {
    const auto &S = Body[I];
    if (Private(S) && isEmptyLabel(S))
      continue;
    if (Copy || !Private(S) || !S.IsPhiCopy || S.sourceAddress() ||
        S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var ||
        !S.Val ||
        (S.Val->Kind != ExprKind::Var && S.Val->Kind != ExprKind::Const))
      return false;
    Copy = &S;
  }

  using List = std::vector<HighStmt>;
  auto Work = [&](HighStmt &S) -> List * {
    if (S.Kind != StmtKind::IfElse || !S.Cond || !Private(S))
      return nullptr;
    auto Short = [&](const List &Arm) {
      return Arm.size() == 1 && Arm.front().IsPhiCopy &&
             Arm.front().Kind == StmtKind::Assign && Private(Arm.front());
    };
    if (Short(S.Body))
      return &S.ElseBody;
    return Short(S.ElseBody) ? &S.Body : nullptr;
  };
  auto &Outer = Body[At];
  auto *Path = Work(Outer);
  if (!Path || Path->empty())
    return false;
  HighStmt *Landing = nullptr;
  if (groupStartsAt(Func.Body, Target, 0, Landing) != 1)
    return false;
  // Either the first choice reaches the arm, or its last statement
  // tests a second result. No suffix may be skipped in either case.
  List *Inner = nullptr;
  if (&Path->front() != Landing) {
    Inner = Work(Path->back());
    if (!Inner || Inner->empty() || &Inner->front() != Landing ||
        !std::all_of(Path->begin(), Path->end() - 1, Step))
      return false;
  }

  HighStmt *Entry = nullptr;
  if (groupStartsAt(Func.Body, After, 0, Entry) != 1 || Entry != &Next)
    return false;
  HighStmt Guard = std::move(First);
  Guard.Cond = invertHighCond(std::move(Guard.Cond));
  Guard.Body.clear();
  std::move(Body.begin() + 1, Body.begin() + At,
            std::back_inserter(Guard.Body));
  auto Take = [&](HighStmt &S, List &Long) {
    List Rest = std::move(Long);
    if (&Long == &S.Body) {
      S.Cond = invertHighCond(std::move(S.Cond));
      S.Body = std::move(S.ElseBody);
    }
    S.Kind = StmtKind::If;
    S.ElseBody.clear();
    if (Copy)
      S.Body.push_back(*Copy);
    auto &Exit = S.Body.emplace_back();
    Exit.Kind = StmtKind::Goto;
    Exit.GotoTarget = After;
    Exit.LeavesTry = true;
    ++Uses[After];
    Guard.Body.push_back(std::move(S));
    return Rest;
  };
  List Rest = Take(Outer, *Path);
  if (Inner) {
    std::move(Rest.begin(), Rest.end() - 1, std::back_inserter(Guard.Body));
    Rest = Take(Rest.back(), *Inner);
  }
  List Result;
  Result.push_back(std::move(Guard));
  std::move(Rest.begin(), Rest.end(), std::back_inserter(Result));
  std::move(Body.begin() + At + 1, Body.end(), std::back_inserter(Result));
  Body = std::move(Result);
  Uses.erase(Target);
  return true;
}

/// The statement of \p Arm that a jump entering the arm at its top lands
/// on: its first statement, past empty anchors that run nothing.
static const HighStmt *armEntry(const std::vector<HighStmt> &Arm) {
  for (const HighStmt &S : Arm) {
    if (S.Kind == StmtKind::Nop ||
        (S.Kind == StmtKind::Block && S.Body.empty()))
      continue;
    return &S;
  }
  return nullptr;
}

bool mergeJumpsIntoNextIfArms(HighFunc &Func,
                              const std::set<va_t> &DispatcherEntries) {
  std::map<va_t, unsigned> Uses;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto)
      ++Uses[S.GotoTarget];
    for (const HighEHClause &Clause : S.EHClauses) {
      ++Uses[Clause.HandlerVA];
      for (va_t Address : Clause.ContinuationVAs)
        ++Uses[Address];
    }
  });
  for (va_t Entry : DispatcherEntries)
    ++Uses[Entry];
  bool Changed = false;
  std::function<void(std::vector<HighStmt> &)> Visit =
      [&](std::vector<HighStmt> &L) {
        for (size_t I = 0; I + 1 < L.size(); ++I) {
          HighStmt &Test = L[I];
          if (Test.Kind == StmtKind::SEHTry &&
              guardTrySuccess(Func, Test, L[I + 1], Uses)) {
            Changed = true;
            continue;
          }
          // Anchors nothing jumps to run nothing between the two tests.
          size_t J = I + 1;
          while (J + 1 < L.size() &&
                 (L[J].Kind == StmtKind::Nop ||
                  (L[J].Kind == StmtKind::Block && L[J].Body.empty())) &&
                 (L[J].Addr == 0 || L[J].Addr == InvalidVA ||
                  !Uses.count(L[J].Addr)))
            ++J;
          HighStmt &Next = L[J];
          if (Test.Kind != StmtKind::If || !Test.Cond ||
              !Test.ElseBody.empty() || Test.Body.size() != 1 ||
              Test.Body[0].Kind != StmtKind::Goto ||
              (Test.Body[0].Addr != Test.Addr &&
               isJumpedTo(Test.Body[0].Addr, Uses)) ||
              (Next.Kind != StmtKind::If && Next.Kind != StmtKind::IfElse) ||
              !Next.Cond)
            continue;
          // A jump to the second if would skip the first test.
          if (Next.Addr != Test.Addr && Next.Addr != 0 &&
              Next.Addr != InvalidVA && Uses.count(Next.Addr))
            continue;
          const va_t Target = Test.Body[0].GotoTarget;
          if (!Target || Target == InvalidVA || Target == Next.Addr)
            continue;
          // The jump lands where the arm starts and nowhere else.
          HighStmt *Landing = nullptr;
          if (groupStartsAt(Func.Body, Target, 0, Landing) != 1)
            continue;
          const bool Then = Landing == armEntry(Next.Body);
          const bool Else = Landing == armEntry(Next.ElseBody);
          if (!Then && !Else)
            continue;
          ExprPtr Merged =
              Then ? HighExpr::makeBinop(NdOp::BOOL_OR, Test.Cond, Next.Cond)
                   : HighExpr::makeBinop(NdOp::BOOL_AND,
                                         invertHighCond(Test.Cond), Next.Cond);
          Merged->Type = NdType::makeInt(1, false);
          // The merged test runs where the first one did and keeps its label.
          const va_t Addr = Test.Addr;
          HighStmt Joined = std::move(Next);
          Joined.Cond = std::move(Merged);
          Joined.Addr = Addr;
          if (--Uses[Target] == 0)
            Uses.erase(Target);
          L[I] = std::move(Joined);
          L.erase(L.begin() + static_cast<ptrdiff_t>(J));
          Changed = true;
        }
        for (HighStmt &S : L) {
          Visit(S.Body);
          Visit(S.ElseBody);
          for (auto &C : S.Cases)
            Visit(C.Body);
          Visit(S.DefaultBody);
          for (auto &ClauseBody : S.EHClauseBodies)
            Visit(ClauseBody);
        }
      };
  Visit(Func.Body);
  return Changed;
}

bool elseArmsForFallthroughJumps(HighFunc &Func,
                                 const std::set<va_t> &DispatcherEntries) {
  const DispatcherEntryScope Dispatched(Func.Body, DispatcherEntries);
  const std::vector<HighStmt> *SavedBody = IfElseFunctionBody;
  IfElseFunctionBody = &Func.Body;
  struct RestoreBody {
    const std::vector<HighStmt> *Saved;
    ~RestoreBody() { IfElseFunctionBody = Saved; }
  } Restore{SavedBody};
  return elseArmsForFallthroughJumpsIn(Func.Body, 0);
}

/// `if (c) { work; goto Join; } elsework; Join:` is if/else when elsework is
/// straight-line. Sibling If/IfElse after the then stays put.
/// A nested `if (outer) { if (c) { work; goto Join; } } elsework; Join` sinks
/// elsework into the inner If.
static bool foldThenSkipOver(std::vector<HighStmt> &Body) {
  bool Changed = false;
  std::optional<AddrMap> AM;
  for (int I = 0; I < static_cast<int>(Body.size()); ++I) {
    HighStmt &Stmt = Body[I];
    HighStmt *Inner = nullptr;
    if (Stmt.Kind == StmtKind::If && Stmt.Cond && !Stmt.Body.empty() &&
        !ifBodyIsOnlyGoto(Stmt.Body) && Stmt.Body.back().Kind == StmtKind::Goto)
      Inner = &Stmt;
    else if (Stmt.Kind == StmtKind::IfElse && !Stmt.Body.empty() &&
             Stmt.Body.back().Kind == StmtKind::If && Stmt.Body.back().Cond &&
             !Stmt.Body.back().Body.empty() &&
             !ifBodyIsOnlyGoto(Stmt.Body.back().Body) &&
             Stmt.Body.back().Body.back().Kind == StmtKind::Goto &&
             // The else work moves under the inner test, so no other path may
             // reach it: the outer else must leave instead of running into it.
             !Stmt.ElseBody.empty() &&
             (Stmt.ElseBody.back().Kind == StmtKind::Goto ||
              Stmt.ElseBody.back().Kind == StmtKind::Return))
      Inner = &Stmt.Body.back();
    if (!Inner)
      continue;
    const va_t Join = Inner->Body.back().GotoTarget;
    if (!Join || Join == InvalidVA || hasSeveralStarts(Join))
      continue;
    if (!AM)
      AM.emplace().rebuild(Body);
    const size_t JoinIdx = findTargetIndex(*AM, Join);
    const size_t NextI = static_cast<size_t>(I) + 1;
    if (JoinIdx == SIZE_MAX || JoinIdx <= NextI)
      continue;
    const size_t ElseEnd = findSkipOverElseEnd(Body, NextI, JoinIdx, Join);
    if (ElseEnd == SIZE_MAX || ElseEnd <= NextI || ElseEnd - NextI > 16)
      continue;
    if (!rangeHasObservableWork(Body, NextI, ElseEnd))
      continue;
    if (!ownsRun(Body, *AM, {NextI, ElseEnd}, static_cast<size_t>(I), nullptr))
      continue;
    const bool JoinFollowsElse = ElseEnd == JoinIdx;
    size_t ElseTake = ElseEnd;
    if (JoinFollowsElse && ElseTake > NextI &&
        Body[ElseTake - 1].Kind == StmtKind::Goto &&
        Body[ElseTake - 1].GotoTarget == Join)
      --ElseTake;
    if (ElseTake <= NextI)
      continue;
    Inner->Kind = StmtKind::IfElse;
    if (JoinFollowsElse)
      trimMergeGoto(Inner->Body, Join);
    Inner->ElseBody.clear();
    Inner->ElseBody.reserve(ElseTake - NextI);
    for (size_t K = NextI; K < ElseTake; ++K)
      Inner->ElseBody.push_back(std::move(Body[K]));
    Body.erase(Body.begin() + static_cast<long>(NextI),
               Body.begin() + static_cast<long>(ElseTake));
    // Erasing the moved statements shifts every following join's index.
    AM.reset();
    Changed = true;
  }
  return Changed;
}

static void foldThenSkipOverNested(std::vector<HighStmt> &Body) {
  for (HighStmt &S : Body) {
    foldThenSkipOverNested(S.Body);
    foldThenSkipOverNested(S.ElseBody);
    foldThenSkipOverNested(S.DefaultBody);
    for (auto &C : S.Cases)
      foldThenSkipOverNested(C.Body);
    for (auto &Clause : S.EHClauseBodies)
      foldThenSkipOverNested(Clause);
  }
  foldThenSkipOver(Body);
}

static bool isSmallJoinWork(const HighStmt &S) {
  if (S.IsPhiCopy || S.Kind == StmtKind::Nop)
    return true;
  return S.Kind == StmtKind::Call || S.Kind == StmtKind::Assign ||
         S.Kind == StmtKind::Store;
}

/// DCE-retained join entry. In this shape, the label sits
/// on an empty Block and the ctor lives on the next Assign.
static bool isEmptyEntryLabel(const HighStmt &S) {
  return S.Kind == StmtKind::Block && S.Body.empty() && S.ElseBody.empty() &&
         S.Cases.empty() && S.DefaultBody.empty() && S.EHClauseBodies.empty();
}

/// One observable call/assign/store plus `goto Cleanup`. A `return` tail
/// is a shared `__wind` cleanup (L_7D6 / L_7DD) and stays put. The first
/// work insn may carry a later VA than the empty entry label.
static bool isSmallExclusiveJoin(const std::vector<HighStmt> &Body, size_t I,
                                 size_t &End) {
  if (I >= Body.size())
    return false;
  const va_t Label = AddrMap::entryAddress(Body[I]);
  if (!Label || Label == InvalidVA)
    return false;
  End = I;
  size_t Work = 0;
  for (; End < Body.size(); ++End) {
    const HighStmt &S = Body[End];
    if (isEmptyEntryLabel(S)) {
      const va_t Next = AddrMap::entryAddress(S);
      if (Next && Next != InvalidVA && Next != Label)
        return false;
      continue;
    }
    if (S.Kind == StmtKind::Goto) {
      if (!S.GotoTarget || S.GotoTarget == InvalidVA || S.GotoTarget == Label)
        return false;
      ++End;
      return Work == 1;
    }
    if (S.Kind == StmtKind::Return)
      return false;
    if (!isSmallJoinWork(S))
      return false;
    if (!S.IsPhiCopy && S.Kind != StmtKind::Nop) {
      ++Work;
      if (Work > 1)
        return false;
    }
  }
  return false;
}

static bool hasFallthroughPred(const std::vector<HighStmt> &Body, size_t I) {
  size_t P = I;
  while (P > 0) {
    --P;
    if (Body[P].Kind == StmtKind::Nop)
      continue;
    return stmtFallsThrough(Body[P]);
  }
  return true;
}

struct ExclusiveJoinUses {
  size_t All = 0;
  size_t ElseOnly = 0;
};
using ExclusiveJoinIndex = std::unordered_map<va_t, ExclusiveJoinUses>;

static void countExclusiveJoinUses(const std::vector<HighStmt> &Body,
                                   ExclusiveJoinIndex &Index) {
  for (const HighStmt &S : Body) {
    if (S.Kind == StmtKind::IfElse && ifBodyIsOnlyGoto(S.ElseBody))
      ++Index[S.ElseBody.back().GotoTarget].ElseOnly;
    if (S.Kind == StmtKind::Goto)
      ++Index[S.GotoTarget].All;
    countExclusiveJoinUses(S.Body, Index);
    countExclusiveJoinUses(S.ElseBody, Index);
    countExclusiveJoinUses(S.DefaultBody, Index);
    for (const auto &C : S.Cases)
      countExclusiveJoinUses(C.Body, Index);
    for (const auto &Clause : S.EHClauseBodies)
      countExclusiveJoinUses(Clause, Index);
  }
}

static bool replaceElseOnlyGotos(std::vector<HighStmt> &Body, va_t Target,
                                 const std::vector<HighStmt> &Fill) {
  bool Changed = false;
  for (HighStmt &S : Body) {
    if (S.Kind == StmtKind::IfElse && ifBodyIsOnlyGoto(S.ElseBody) &&
        S.ElseBody.back().GotoTarget == Target) {
      // The goto is redundant after inlining the exclusive join, but its
      // predecessor's PHI copies still have to execute before the join work.
      S.ElseBody.pop_back();
      S.ElseBody.insert(S.ElseBody.end(), Fill.begin(), Fill.end());
      Changed = true;
    }
    Changed |= replaceElseOnlyGotos(S.Body, Target, Fill);
    Changed |= replaceElseOnlyGotos(S.ElseBody, Target, Fill);
    Changed |= replaceElseOnlyGotos(S.DefaultBody, Target, Fill);
    for (auto &C : S.Cases)
      Changed |= replaceElseOnlyGotos(C.Body, Target, Fill);
    for (auto &Clause : S.EHClauseBodies)
      Changed |= replaceElseOnlyGotos(Clause, Target, Fill);
  }
  return Changed;
}

/// `if (c) { work; goto CleanupA; } else goto L; L: ctor(); goto CleanupB`
/// inlines L into every else-only goto when nothing falls through into L.
/// Then-arm gotos to a shared wind tail keep L_7D6 / L_7DD.
static bool inlineSmallExclusiveJoin(std::vector<HighStmt> &Body,
                                     std::vector<HighStmt> &Root,
                                     std::optional<ExclusiveJoinIndex> &Uses) {
  bool Changed = false;
  for (size_t I = 0; I < Body.size();) {
    size_t End = 0;
    if (!isSmallExclusiveJoin(Body, I, End) || hasFallthroughPred(Body, I)) {
      ++I;
      continue;
    }
    const va_t Label = AddrMap::entryAddress(Body[I]);
    if (!Uses) {
      Uses.emplace();
      countExclusiveJoinUses(Root, *Uses);
      if (IfElseDispatcherEntries)
        for (va_t Entry : *IfElseDispatcherEntries)
          ++(*Uses)[Entry].All;
    }
    const auto [All, ElseOnly] = (*Uses)[Label];
    if (!All || All != ElseOnly) {
      ++I;
      continue;
    }
    std::vector<HighStmt> Fill;
    Fill.reserve(End - I);
    for (size_t J = I; J < End; ++J) {
      if (isEmptyEntryLabel(Body[J]))
        continue;
      Fill.push_back(Body[J]);
      if (Fill.back().Addr == Label)
        Fill.back().Addr = 0;
    }
    if (Fill.empty() || !replaceElseOnlyGotos(Root, Label, Fill)) {
      ++I;
      continue;
    }
    Body.erase(Body.begin() + static_cast<long>(I),
               Body.begin() + static_cast<long>(End));
    // Fill can introduce jumps to another join. Recount after a mutation;
    // unsuccessful candidates reuse the same complete root inventory.
    Uses.reset();
    Changed = true;
  }
  return Changed;
}

static void
inlineSmallExclusiveJoinNestedImpl(std::vector<HighStmt> &Body,
                                   std::vector<HighStmt> &Root,
                                   std::optional<ExclusiveJoinIndex> &Uses) {
  for (HighStmt &S : Body) {
    inlineSmallExclusiveJoinNestedImpl(S.Body, Root, Uses);
    inlineSmallExclusiveJoinNestedImpl(S.ElseBody, Root, Uses);
    inlineSmallExclusiveJoinNestedImpl(S.DefaultBody, Root, Uses);
    for (auto &C : S.Cases)
      inlineSmallExclusiveJoinNestedImpl(C.Body, Root, Uses);
    for (auto &Clause : S.EHClauseBodies)
      inlineSmallExclusiveJoinNestedImpl(Clause, Root, Uses);
  }
  inlineSmallExclusiveJoin(Body, Root, Uses);
}

static void inlineSmallExclusiveJoinNested(std::vector<HighStmt> &Body,
                                           std::vector<HighStmt> &Root) {
  std::optional<ExclusiveJoinIndex> Uses;
  inlineSmallExclusiveJoinNestedImpl(Body, Root, Uses);
}

/// Structures \p Stmts bottom-up; true when anything in it changed.
static bool structureIfElseNested(std::vector<HighStmt> &Stmts, int MaxPasses,
                                  const MedFunc *Med) {
  if (Stmts.empty())
    return false;
  bool ChildrenChanged = false;
  for (HighStmt &S : Stmts) {
    ChildrenChanged |= structureIfElseNested(S.Body, MaxPasses, Med);
    ChildrenChanged |= structureIfElseNested(S.ElseBody, MaxPasses, Med);
    for (auto &C : S.Cases)
      ChildrenChanged |= structureIfElseNested(C.Body, MaxPasses, Med);
    ChildrenChanged |= structureIfElseNested(S.DefaultBody, MaxPasses, Med);
    for (auto &Clause : S.EHClauseBodies)
      ChildrenChanged |= structureIfElseNested(Clause, MaxPasses, Med);
  }
  // A child list gets few passes per visit, so one that just changed may
  // have more to do: it is visited again after this list.
  return structureIfElseList(Stmts, MaxPasses, Med,
                             /*ChildrenStructured=*/!ChildrenChanged) ||
         ChildrenChanged;
}

void structureIfElse(HighFunc &Func, int MaxPasses, const MedFunc *Med) {
  structureIfElse(Func, MaxPasses, Med, {});
}

void structureIfElse(HighFunc &Func, int MaxPasses, const MedFunc *Med,
                     const std::set<va_t> &DispatcherEntries) {
  const DispatcherEntryScope Dispatched(Func.Body, DispatcherEntries);
  const FunctionLabelScope Labels(Func.Body);
  std::set<std::tuple<int, int, int>> ReadOutside;
  llvm::SaveAndRestore SavedReadOutside(IfElseReadOutside, &ReadOutside);
  structureIfElseNested(Func.Body, MaxPasses, Med);
}

static bool structureIfElseList(std::vector<HighStmt> &Body, int MaxPasses,
                                const MedFunc *Med, bool ChildrenStructured) {
  const char *Detail = std::getenv("NEVERD_HIGHIR_DETAIL");
  const bool WantDetail = Detail && Detail[0] == '1' && Detail[1] == '\0';
  auto T0 = std::chrono::steady_clock::now();
  AddrMap AM;
  bool Changed = true;
  bool NestedChanged = false;
  int Pass = 0;
  // The default-assignment sink models Win64 register joins. Keep other
  // calling conventions explicit until their incoming paths are proven.
  const bool CanSinkWin64Join = !Med || Med->CC == CallingConv::Win64;
  while (Changed && Pass++ < MaxPasses) {
    Changed = false;
    AM.rebuild(Body);
    for (int Sinks = 0;
         Sinks < ::neverd::limits::ir::
                     kHighCFSimplifyIfElseStructureIfElseListSinksLimit &&
         ((CanSinkWin64Join && sinkJoinDefaultAssign(Body)) ||
          foldJoinValueGotoChain(Body));
         ++Sinks) {
      Changed = true;
      AM.rebuild(Body);
    }
    std::set<va_t> LiveTargets;
    walkStmts(Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Goto)
        LiveTargets.insert(S.GotoTarget);
    });
    // A sublist does not contain the jumps from a different arm, nor
    // the exception table that enters a cleanup without a visible jump.
    auto Entered = [&](va_t Address) {
      return Address && Address != InvalidVA &&
             (LiveTargets.count(Address) ||
              (IfElseFunctionTargets && IfElseFunctionTargets->count(Address)));
    };
    auto HasEntry = [&](va_t Address) {
      if (!Address || Address == InvalidVA)
        return false;
      if (Entered(Address))
        return true;
      if (Med)
        for (const auto &Block : Med->Blocks) {
          const va_t Start =
              Block.StartAddr
                  ? Block.StartAddr
                  : (Block.Ops.empty() ? 0 : Block.Ops.front().Addr);
          if (Start == Address)
            return true;
          for (const auto &Edge : Block.ExceptionalPreds)
            if (Edge.TargetVA == Address)
              return true;
        }
      return false;
    };

    auto isThrowStmt = [](const HighStmt &S) {
      const HighExpr *E = nullptr;
      if (S.Kind == StmtKind::Call)
        E = S.CallExpr.get();
      else if ((S.Kind == StmtKind::Assign || S.Kind == StmtKind::ExprStmt) &&
               S.Val)
        E = S.Val.get();
      return E && E->Kind == ExprKind::Call &&
             isMsvcCxxThrowCallName(E->CallTarget);
    };
    auto armHasThrow = [&](const std::vector<HighStmt> &Arm) {
      return std::any_of(Arm.begin(), Arm.end(), isThrowStmt);
    };
    auto sameAssignDest = [](const HighStmt &A, const HighStmt &B) {
      return A.Kind == StmtKind::Assign && B.Kind == StmtKind::Assign &&
             A.Dst && B.Dst && A.Dst->Kind == ExprKind::Var &&
             B.Dst->Kind == ExprKind::Var && A.Dst->Var.Id == B.Dst->Var.Id &&
             A.Dst->Var.Kind == B.Dst->Var.Kind;
    };

    for (int I = static_cast<int>(Body.size()) - 1; I >= 0; --I) {
      auto &Stmt = Body[I];
      // A pad, edge copy or transfer in an arm can be a separate entry
      // even when the entire arm looks like a skip from the top.
      auto ArmEntered = [&](const std::vector<HighStmt> &Arm) {
        return llvm::any_of(Arm, [&](const HighStmt &S) {
          return S.Addr != Stmt.Addr && Entered(S.Addr);
        });
      };
      // Identical if/else suffixes are one statement. MSVC `jle` often copies
      // the same call onto both edges of a join PHI, with undef pads on one
      // arm.
      if (Stmt.Kind == StmtKind::IfElse) {
        // A pad at a jump target is that target's label.
        auto deadPad = [&](const HighStmt &S) {
          if (isFunctionJumpTarget(S.Addr, Body))
            return false;
          if (isSkippablePad(S))
            return true;
          MedVar Dest;
          ExprPtr Val;
          return isValueAssign(S, Dest, Val) && Val &&
                 Val->Kind == ExprKind::Undef;
        };
        auto liveEnd = [&](const std::vector<HighStmt> &Arm, size_t End) {
          while (End > 0 && deadPad(Arm[End - 1]))
            --End;
          return End;
        };
        // Pair the arms' trailing statements, matching undef copies too: both
        // paths give the join that value. A pad between two pairs, matching
        // nothing on the other side, is dropped, since the earlier pair moves
        // past it; one ahead of every pair stays. Count first: the arms change
        // only when a pair moves out.
        auto pairs = [&](size_t ThenAt, size_t ElseAt) {
          MedVar DestA, DestB;
          ExprPtr ValA, ValB;
          return isValueAssign(Stmt.Body[ThenAt], DestA, ValA) &&
                 isValueAssign(Stmt.ElseBody[ElseAt], DestB, ValB) && ValA &&
                 ValB && sameJoinDest(DestA, DestB) &&
                 (sameMedVar(DestA, DestB) ||
                  (DestA.RenameTag >= 0 &&
                   DestA.RenameTag == DestB.RenameTag)) &&
                 ValA->structuralEq(*ValB) &&
                 suffixPairKeepsLabels(
                     Stmt.Body, ThenAt, Stmt.ElseBody, ElseAt,
                     [&](va_t Address) {
                       return isFunctionJumpTarget(Address, Body);
                     },
                     deadPad);
        };
        size_t ThenEnd = Stmt.Body.size();
        size_t ElseEnd = Stmt.ElseBody.size();
        size_t ThenCut = ThenEnd;
        size_t ElseCut = ElseEnd;
        std::vector<size_t> Moved;
        std::vector<size_t> Partners;
        while (ThenEnd > 0 && ElseEnd > 0) {
          if (pairs(ThenEnd - 1, ElseEnd - 1)) {
            Moved.push_back(--ElseEnd);
            ThenCut = --ThenEnd;
            Partners.push_back(ThenEnd);
            ElseCut = ElseEnd;
            continue;
          }
          const size_t ThenLive = liveEnd(Stmt.Body, ThenEnd);
          const size_t ElseLive = liveEnd(Stmt.ElseBody, ElseEnd);
          if (ThenLive == ThenEnd && ElseLive == ElseEnd)
            break;
          ThenEnd = ThenLive;
          ElseEnd = ElseLive;
        }
        // Undef copies move only along with a value: alone they would just
        // stand between the if and what follows it.
        if (std::all_of(Moved.begin(), Moved.end(),
                        [&](size_t At) { return deadPad(Stmt.ElseBody[At]); }))
          Moved.clear();
        std::vector<HighStmt> Joins;
        if (!Moved.empty()) {
          for (size_t K = Moved.size(); K-- > 0;) {
            Joins.push_back(std::move(Stmt.ElseBody[Moved[K]]));
            Joins.back().Val = withMergedCallSites(Joins.back().Val,
                                                   Stmt.Body[Partners[K]].Val);
          }
          Stmt.Body.erase(Stmt.Body.begin() + static_cast<long>(ThenCut),
                          Stmt.Body.end());
          Stmt.ElseBody.erase(Stmt.ElseBody.begin() +
                                  static_cast<long>(ElseCut),
                              Stmt.ElseBody.end());
        }
        if (!Joins.empty()) {
          const bool Drop = Stmt.Body.empty() && Stmt.ElseBody.empty() &&
                            !Entered(Stmt.Addr) &&
                            !(Stmt.Cond && highEvaluationActs(*Stmt.Cond));
          if (Drop)
            Body.erase(Body.begin() + I);
          size_t At =
              Drop ? static_cast<size_t>(I) : static_cast<size_t>(I + 1);
          for (HighStmt &Join : Joins)
            Body.insert(Body.begin() + static_cast<long>(At++),
                        std::move(Join));
          Changed = true;
          continue;
        }
      }
      if ((Stmt.Kind == StmtKind::If || Stmt.Kind == StmtKind::IfElse) &&
          Stmt.Body.empty() && Stmt.ElseBody.empty() && !Entered(Stmt.Addr) &&
          !(Stmt.Cond && highEvaluationActs(*Stmt.Cond))) {
        Body.erase(Body.begin() + I);
        Changed = true;
        continue;
      }
      // `if (!c) { v = 0; } else { throw; v = 0; }` → `if (c) throw; v = 0;`
      // A block that starts after the throw is entered some other way, as a
      // catch continuation is: what follows it there runs.
      auto liveAfterThrow = [&](const std::vector<HighStmt> &Arm) {
        bool Thrown = false;
        for (const HighStmt &S : Arm) {
          if (Thrown && HasEntry(S.Addr))
            return true;
          Thrown |= isThrowStmt(S);
        }
        return false;
      };
      if (Stmt.Kind == StmtKind::IfElse && Stmt.Cond &&
          armHasThrow(Stmt.Body) != armHasThrow(Stmt.ElseBody) &&
          !liveAfterThrow(armHasThrow(Stmt.Body) ? Stmt.Body : Stmt.ElseBody)) {
        if (!armHasThrow(Stmt.Body)) {
          Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
          std::swap(Stmt.Body, Stmt.ElseBody);
          Changed = true;
        }
        std::vector<HighStmt> Joins;
        while (!Stmt.Body.empty() && !Stmt.ElseBody.empty() &&
               sameAssignDest(Stmt.Body.back(), Stmt.ElseBody.back())) {
          Joins.push_back(std::move(Stmt.ElseBody.back()));
          Stmt.Body.pop_back();
          Stmt.ElseBody.pop_back();
        }
        if (!ArmEntered(Stmt.ElseBody) &&
            std::all_of(Stmt.ElseBody.begin(), Stmt.ElseBody.end(),
                        [](const HighStmt &S) {
                          return S.Kind == StmtKind::Nop ||
                                 (S.Kind == StmtKind::Block && S.Body.empty());
                        })) {
          Stmt.Kind = StmtKind::If;
          Stmt.ElseBody.clear();
          Changed = true;
        }
        // Inserting into Body can invalidate Stmt. Finish both arms first.
        if (!Joins.empty()) {
          Body.insert(Body.begin() + I + 1,
                      std::make_move_iterator(Joins.rbegin()),
                      std::make_move_iterator(Joins.rend()));
          Changed = true;
        }
        continue;
      }
      // `goto Join` along the trailing spine is redundant when Join is next.
      if (Stmt.Kind == StmtKind::IfElse && Stmt.Cond) {
        va_t SpineJoin = 0;
        auto SpineGoto = [&](auto &&Self,
                             const std::vector<HighStmt> &Arm) -> va_t {
          if (Arm.empty())
            return 0;
          const HighStmt &Last = Arm.back();
          if (Last.Kind == StmtKind::Goto)
            return Last.GotoTarget;
          if (Last.Kind == StmtKind::IfElse) {
            const va_t ThenJ = Self(Self, Last.Body);
            const va_t ElseJ = Self(Self, Last.ElseBody);
            return ThenJ && ThenJ == ElseJ ? ThenJ : ThenJ;
          }
          if (Last.Kind == StmtKind::If)
            return Self(Self, Last.Body);
          return 0;
        };
        SpineJoin = SpineGoto(SpineGoto, Stmt.Body);
        if (SpineJoin && SpineJoin != InvalidVA &&
            !hasSeveralStarts(SpineJoin)) {
          AM.rebuild(Body);
          const size_t JoinIdx =
              findTargetIndexOrBlock(AM, SpineJoin, Body, Med);
          if (JoinIdx == static_cast<size_t>(I) + 1) {
            size_t Before = 0;
            walkStatementTree(Stmt, [&](const HighStmt &S) {
              if (S.Kind == StmtKind::Goto && S.GotoTarget == SpineJoin)
                ++Before;
            });
            trimJoinGotos(Stmt.Body, SpineJoin);
            trimJoinGotos(Stmt.ElseBody, SpineJoin);
            size_t After = 0;
            walkStatementTree(Stmt, [&](const HighStmt &S) {
              if (S.Kind == StmtKind::Goto && S.GotoTarget == SpineJoin)
                ++After;
            });
            if (After < Before) {
              Changed = true;
              continue;
            }
          }
        }
      }
      if (Stmt.Kind == StmtKind::IfElse && !Stmt.Body.empty() &&
          !Stmt.ElseBody.empty() && Stmt.Body.back().Kind == StmtKind::Goto &&
          Stmt.ElseBody.back().Kind == StmtKind::Goto) {
        const va_t Target = Stmt.Body.back().GotoTarget;
        if (!Target || Target == InvalidVA ||
            Stmt.ElseBody.back().GotoTarget != Target)
          continue;
        AM.rebuild(Body);
        const size_t TargetIndex = findTargetIndex(AM, Target);
        if (TargetIndex == SIZE_MAX || TargetIndex <= static_cast<size_t>(I))
          continue;
        if (HasEntry(Stmt.Body.back().Addr) ||
            HasEntry(Stmt.ElseBody.back().Addr))
          continue;
        // Make the common transfer visible to an enclosing flat conditional.
        // Neither removed transfer owns a live label or native block entry.
        Stmt.Body.pop_back();
        Stmt.ElseBody.pop_back();
        if (TargetIndex != static_cast<size_t>(I) + 1) {
          HighStmt Transfer;
          Transfer.Kind = StmtKind::Goto;
          Transfer.GotoTarget = Target;
          Body.insert(Body.begin() + I + 1, std::move(Transfer));
        }
        Changed = true;
        continue;
      }
      // `if (p == 0) {} else { v = id; goto L; } v = 0; L:` is a join PHI.
      // Sink the fallthrough copies into the empty arm and drop the goto.
      if (Stmt.Kind == StmtKind::IfElse) {
        auto ArmEmpty = [&](const std::vector<HighStmt> &Arm) {
          if (ArmEntered(Arm))
            return false;
          return std::all_of(Arm.begin(), Arm.end(), [](const HighStmt &S) {
            return S.Kind == StmtKind::Nop ||
                   (S.Kind == StmtKind::Block && S.Body.empty());
          });
        };
        const bool EmptyThen = ArmEmpty(Stmt.Body) && !Stmt.ElseBody.empty() &&
                               Stmt.ElseBody.back().Kind == StmtKind::Goto;
        const bool EmptyElse = ArmEmpty(Stmt.ElseBody) && !Stmt.Body.empty() &&
                               Stmt.Body.back().Kind == StmtKind::Goto;
        if (EmptyThen || EmptyElse) {
          auto &Taken = EmptyThen ? Stmt.ElseBody : Stmt.Body;
          const va_t Target = Taken.back().GotoTarget;
          if (Target && Target != InvalidVA) {
            AM.rebuild(Body);
            const size_t TargetIndex = findTargetIndex(AM, Target);
            const size_t NextI = static_cast<size_t>(I) + 1;
            if (TargetIndex != SIZE_MAX &&
                TargetIndex > static_cast<size_t>(I) && NextI <= TargetIndex) {
              size_t PrefixEnd = NextI;
              size_t PhiCount = 0;
              while (PrefixEnd < Body.size()) {
                const HighStmt &P = Body[PrefixEnd];
                if (P.Kind == StmtKind::Nop || P.Kind == StmtKind::Block) {
                  ++PrefixEnd;
                  continue;
                }
                if (P.IsPhiCopy) {
                  ++PhiCount;
                  ++PrefixEnd;
                  continue;
                }
                break;
              }
              if (PhiCount > 0 && TargetIndex <= PrefixEnd &&
                  ownsRun(Body, AM, {NextI, PrefixEnd}, static_cast<size_t>(I),
                          Med)) {
                bool GotoIsEntry = LiveTargets.count(Taken.back().Addr) != 0;
                if (Med && Taken.back().Addr) {
                  for (const auto &Block : Med->Blocks) {
                    const va_t Start =
                        Block.StartAddr
                            ? Block.StartAddr
                            : (Block.Ops.empty() ? 0 : Block.Ops.front().Addr);
                    if (Start == Taken.back().Addr)
                      GotoIsEntry = true;
                  }
                }
                if (!GotoIsEntry) {
                  Taken.pop_back();
                  std::vector<HighStmt> Prefix;
                  Prefix.reserve(PrefixEnd - NextI);
                  for (size_t K = NextI; K < PrefixEnd; ++K)
                    Prefix.push_back(std::move(Body[K]));
                  if (EmptyThen)
                    Stmt.Body = std::move(Prefix);
                  else
                    Stmt.ElseBody = std::move(Prefix);
                  Body.erase(Body.begin() + static_cast<long>(NextI),
                             Body.begin() + static_cast<long>(PrefixEnd));
                  Changed = true;
                  continue;
                }
              }
            }
          }
        }
      }
      // `if (c) {} else { work; goto Join; }` is the taken arm of an inverted
      // if. Rewrite so the work+goto fold below can attach the sibling else.
      if (Stmt.Kind == StmtKind::IfElse && Stmt.ElseBody.empty()) {
        Stmt.Kind = StmtKind::If;
        Changed = true;
      }
      if (Stmt.Kind == StmtKind::IfElse && Stmt.Cond) {
        if (armIsSkippable(Stmt.Body) && !ArmEntered(Stmt.Body) &&
            !Stmt.ElseBody.empty() && !ifBodyIsOnlyGoto(Stmt.ElseBody)) {
          bool ThenUsed = false;
          bool ThenHasIncoming = false;
          walkStmts(Stmt.Body, [&](const HighStmt &S) {
            MedVar Dest;
            ExprPtr Val;
            if (!isValueAssign(S, Dest, Val) || !Val)
              return;
            if (stmtsUseJoinDest(Stmt.ElseBody, Dest))
              ThenUsed = true;
            if (Val->Kind != ExprKind::Undef && Val->Kind != ExprKind::Var &&
                Val->Kind != ExprKind::Const && Val->Kind != ExprKind::Load)
              ThenHasIncoming = true;
            for (size_t J = static_cast<size_t>(I) + 1; J < Body.size(); ++J)
              if (stmtUsesJoinDest(Body[J], Dest))
                ThenHasIncoming = true;
          });
          // A statement after this list can read a then-arm copy too.
          if (!ThenUsed && !ThenHasIncoming &&
              !armDefinesReadValue(Stmt.Body)) {
            Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
            Stmt.Kind = StmtKind::If;
            Stmt.Body = std::move(Stmt.ElseBody);
            Stmt.ElseBody.clear();
            Changed = true;
          }
        } else if (armIsSkippable(Stmt.ElseBody) &&
                   !ArmEntered(Stmt.ElseBody) && uniqueExitGoto(Stmt.Body) &&
                   !ifBodyIsOnlyGoto(Stmt.Body) &&
                   !armDefinesReadValue(Stmt.ElseBody)) {
          Stmt.Kind = StmtKind::If;
          Stmt.ElseBody.clear();
          Changed = true;
        }
      }
      // `if (c) { if (d) S }` → `if (c && d) S` when d is independent.
      // If d already starts with c, drop those conjuncts (or flatten when
      // the inner cond is implied). Do not pull an inner IfElse into the
      // else (that would run the else when `!c`).
      // A jump into the prefix or onto the inner test would lose its label,
      // or run the inner body without that test.
      auto EntersPrefix = [&](size_t InnerI) {
        bool Entered = isFunctionJumpTarget(Stmt.Body[InnerI].Addr, Body);
        for (size_t K = 0; K < InnerI && !Entered; ++K)
          walkStatementTree(Stmt.Body[K], [&](const HighStmt &N) {
            Entered |= isFunctionJumpTarget(N.Addr, Body);
          });
        return Entered;
      };
      if (Stmt.Kind == StmtKind::If && Stmt.Cond && Stmt.ElseBody.empty()) {
        size_t InnerI = SIZE_MAX;
        if (bodyIsNestedIf(Stmt.Body, InnerI) && !EntersPrefix(InnerI)) {
          HighStmt Inner = std::move(Stmt.Body[InnerI]);
          const ExprPtr OriginalInnerCond = Inner.Cond;
          bool FoldPrefix = InnerI > 0;
          bool DidCompose = false;
          std::vector<bool> Substituted;
          bool SideEffectPrefix = false;
          for (size_t K = 0; K < InnerI; ++K)
            if (Stmt.Body[K].Kind == StmtKind::Call ||
                Stmt.Body[K].Kind == StmtKind::Store)
              SideEffectPrefix = true;
          if (FoldPrefix) {
            bool UsedLater = false;
            for (size_t K = 0; K < InnerI; ++K) {
              MedVar Dest;
              ExprPtr Val;
              if (isValueAssign(Stmt.Body[K], Dest, Val) &&
                  stmtsUseVar(Inner.Body, Dest))
                UsedLater = true;
            }
            ExprPtr Before = Inner.Cond;
            auto Folded = composePrefixesIntoCond(Stmt.Body, 0, InnerI,
                                                  Inner.Cond, &Substituted);
            if (!Folded || UsedLater)
              FoldPrefix = false;
            else {
              Inner.Cond = std::move(*Folded);
              DidCompose = !sameTruth(Before.get(), Inner.Cond.get());
            }
          }
          // Calls of the prefix values that composition moved into the test.
          unsigned MovedCalls = 0;
          for (size_t K = 0; DidCompose && K < InnerI && K < Substituted.size();
               ++K) {
            MedVar Dest;
            ExprPtr Val;
            if (Substituted[K] && isValueAssign(Stmt.Body[K], Dest, Val))
              MovedCalls += callOccurrences(Val.get());
          }
          const bool SameTempId = prefixesAllowSameTempId(Stmt.Body, 0, InnerI);
          ExprPtr OuterForPeel =
              outerCondFromSiblings(Body, static_cast<size_t>(I), Stmt.Cond);
          ExprPtr PredForDce = OuterForPeel ? OuterForPeel : Stmt.Cond;
          // A folded prefix value that another statement still reads keeps
          // its assignment.
          auto PrefixDrops = [&](const ExprPtr &Pred, bool RefuseReadCalls) {
            if (!DidCompose)
              return std::optional<std::vector<bool>>(
                  std::vector<bool>(Stmt.Body.size(), false));
            return composedPrefixDrops(Stmt.Body, InnerI, Pred, RefuseReadCalls,
                                       Substituted);
          };
          std::optional<std::vector<bool>> DropsB;
          auto Rest = dropAndPrefix(OuterForPeel, Inner.Cond, SameTempId);
          // The outer test proves the inner one only while the prefix leaves
          // what it reads alone: a store to the slot it loaded does not.
          if (Rest && !condHoldsThrough(OuterForPeel, Stmt.Body, InnerI))
            Rest.reset();
          // A remainder the uncomposed test already leaves keeps reading the
          // prefix, so every prefix call still runs where it did. Otherwise
          // the dropped test held the outer test's own call: its prefix copy
          // goes. A remainder that gained a prefix call, or a value with
          // another reader, keeps the inner test uncomposed and unmerged.
          std::optional<std::vector<bool>> DropsR;
          bool KeepInnerTest = false;
          if (Rest && !isConstTrue(*Rest) && DidCompose) {
            auto Plain =
                dropAndPrefix(OuterForPeel, OriginalInnerCond, SameTempId);
            if (Plain && !isConstTrue(*Plain))
              Rest = std::move(Plain);
            else if (!remainderGainsNoCall(OuterForPeel.get(),
                                           OriginalInnerCond, Inner.Cond,
                                           SameTempId) ||
                     !(DropsR = PrefixDrops(*Rest, true))) {
              Rest.reset();
              KeepInnerTest = true;
            }
          }
          // The merged test also guards the prefix it keeps, which then must
          // do nothing that a skipped run would lose.
          auto KeptPrefixActs = [&](const std::vector<bool> &Drops) {
            for (size_t K = 0; K < InnerI; ++K) {
              if (DidCompose && Drops[K])
                continue;
              MedVar Dest;
              ExprPtr Val;
              if (stmtHasObservableEffect(Stmt.Body[K]) ||
                  (isValueAssign(Stmt.Body[K], Dest, Val) &&
                   functionReadsVar(Body, Dest, {}, &Stmt.Body)))
                return true;
            }
            return false;
          };
          // A label on a trailing pad still bypasses the inner body. Splice
          // the body in place instead of moving those pads ahead of it.
          auto Unwrap = [&](const std::vector<bool> &Drops) {
            std::vector<HighStmt> Result;
            Result.reserve(Stmt.Body.size() - 1 + Inner.Body.size());
            for (size_t K = 0; K < Stmt.Body.size(); ++K) {
              if (K == InnerI) {
                for (HighStmt &Nested : Inner.Body)
                  Result.push_back(std::move(Nested));
              } else if (!DidCompose || K > InnerI || !Drops[K]) {
                Result.push_back(std::move(Stmt.Body[K]));
              }
            }
            Stmt.Body = std::move(Result);
          };
          if (Rest) {
            if (isConstTrue(*Rest)) {
              Unwrap(*PrefixDrops(PredForDce, false));
            } else {
              Inner.Cond = std::move(*Rest);
              std::vector<HighStmt> Kept;
              Kept.reserve(Stmt.Body.size());
              size_t KeptInnerI = 0;
              for (size_t K = 0; K < Stmt.Body.size(); ++K) {
                if (K == InnerI) {
                  KeptInnerI = Kept.size();
                  Kept.push_back(std::move(Inner));
                  continue;
                }
                if (DropsR && K < InnerI && (*DropsR)[K])
                  continue;
                Kept.push_back(std::move(Stmt.Body[K]));
              }
              Stmt.Body = std::move(Kept);
              NestedChanged |= dropUnusedTrailingAssigns(Stmt.Body, KeptInnerI,
                                                         PredForDce, Med);
            }
            Changed = true;
          } else if (!KeepInnerTest && !SideEffectPrefix &&
                     (InnerI == 0 || FoldPrefix) &&
                     (DropsB = PrefixDrops(Inner.Cond, true)) &&
                     !KeptPrefixActs(*DropsB) &&
                     composedCallsRunFirst(OriginalInnerCond, Inner.Cond,
                                           MovedCalls)) {
            Stmt.Cond = HighExpr::makeBinop(
                NdOp::BOOL_AND, std::move(Stmt.Cond), std::move(Inner.Cond));
            Unwrap(*DropsB);
            Changed = true;
          } else {
            // The prefix stays before the unfolded test, which reads it.
            if (DidCompose)
              Inner.Cond = OriginalInnerCond;
            Stmt.Body[InnerI] = std::move(Inner);
            NestedChanged |=
                dropUnusedTrailingAssigns(Stmt.Body, InnerI, PredForDce, Med);
          }
        } else {
          // The outer test composed once: peeling each inner test and the
          // predicate-copy cleanup read the same assignments before it.
          const ExprPtr Outer =
              outerCondFromSiblings(Body, static_cast<size_t>(I), Stmt.Cond);
          for (size_t J = 0; J < Stmt.Body.size();) {
            // A jump onto a test reaches it without the outer test's proof,
            // and a flattened test would lose its label: the tests from
            // there on stay.
            const HighStmt &At = Stmt.Body[J];
            bool BypassesOuter = false;
            walkStatementTree(At, [&](const HighStmt &N) {
              BypassesOuter |= Entered(N.Addr) || (N.Kind == StmtKind::While &&
                                                   Entered(N.LoopHeaderAddr));
            });
            if (BypassesOuter)
              break;
            auto Rest = peelInnerAgainstOuter(Stmt, Outer, J);
            if (!Rest) {
              NestedChanged |=
                  dropUnusedTrailingAssigns(Stmt.Body, J, Outer, Med);
              ++J;
              continue;
            }
            if (isConstTrue(*Rest) && Stmt.Body[J].ElseBody.empty()) {
              HighStmt Inner = std::move(Stmt.Body[J]);
              const size_t Inserted = Inner.Body.size();
              Stmt.Body.erase(Stmt.Body.begin() + static_cast<long>(J));
              Stmt.Body.insert(Stmt.Body.begin() + static_cast<long>(J),
                               std::make_move_iterator(Inner.Body.begin()),
                               std::make_move_iterator(Inner.Body.end()));
              size_t DropAt = J + Inserted;
              for (size_t K = J; K < J + Inserted; ++K) {
                if (Stmt.Body[K].Kind == StmtKind::If ||
                    Stmt.Body[K].Kind == StmtKind::IfElse) {
                  DropAt = K;
                  break;
                }
              }
              NestedChanged |=
                  dropUnusedTrailingAssigns(Stmt.Body, DropAt, Outer, Med);
            } else if (isConstTrue(*Rest)) {
              // The outer test proves the inner one, whose else arm keeps it
              // a test: nothing changes, and a change reported here would
              // send every list above back over its children.
              ++J;
              continue;
            } else {
              Stmt.Body[J].Cond = std::move(*Rest);
              NestedChanged |=
                  dropUnusedTrailingAssigns(Stmt.Body, J, Outer, Med);
              ++J;
            }
            Changed = true;
          }
          for (size_t J = 0; J < Stmt.Body.size(); ++J) {
            if (Stmt.Body[J].Kind == StmtKind::If ||
                Stmt.Body[J].Kind == StmtKind::IfElse)
              NestedChanged |=
                  dropUnusedTrailingAssigns(Stmt.Body, J, Outer, Med);
          }
        }
      }
      // `if (c) { work; goto Join; } elseWork; Join:` and the title shape
      // where every then-exit is `goto Join` (nested ifs included). Invert-skip
      // still owns `if (c) goto L` with only PHI copies in the body.
      if (Stmt.Kind == StmtKind::If && Stmt.Cond && !Stmt.Body.empty() &&
          !ifBodyIsOnlyGoto(Stmt.Body)) {
        const va_t Join = uniqueExitGoto(Stmt.Body);
        if (Join) {
          bool HasEnteredTransfer = false;
          walkStmts(Stmt.Body, [&](const HighStmt &S) {
            if (S.Kind == StmtKind::Goto && HasEntry(S.Addr))
              HasEnteredTransfer = true;
          });
          if (HasEnteredTransfer)
            continue;
          AM.rebuild(Body);
          const size_t NextI = static_cast<size_t>(I) + 1;
          const size_t JoinIdx = findTargetIndexOrBlock(AM, Join, Body, Med);
          if (JoinIdx != SIZE_MAX && JoinIdx < NextI) {
            // Join is above this if; leave the gotos in place.
          } else if (JoinIdx == NextI) {
            trimJoinGotos(Stmt.Body, Join);
            Changed = true;
            continue;
          } else {
            const bool JoinInList = JoinIdx != SIZE_MAX && JoinIdx > NextI;
            const size_t ElseEnd = JoinInList ? JoinIdx : Body.size();
            if (ElseEnd > NextI && !rangeHasLoop(Body, NextI, ElseEnd)) {
              bool RestOk = JoinInList;
              if (!JoinInList) {
                std::vector<HighStmt> Rest(
                    Body.begin() + static_cast<long>(NextI), Body.end());
                const va_t RestJoin = uniqueExitGoto(Rest);
                RestOk = RestJoin == Join || stmtListFallsThrough(Rest);
              }
              if (RestOk && ownsRunHighIR(Body, AM, {NextI, ElseEnd},
                                          static_cast<size_t>(I))) {
                Stmt.Kind = StmtKind::IfElse;
                Stmt.ElseBody.clear();
                Stmt.ElseBody.reserve(ElseEnd - NextI);
                for (size_t K = NextI; K < ElseEnd; ++K)
                  Stmt.ElseBody.push_back(std::move(Body[K]));
                Body.erase(Body.begin() + static_cast<long>(NextI),
                           Body.begin() + static_cast<long>(ElseEnd));
                if (JoinInList) {
                  trimJoinGotos(Stmt.Body, Join);
                  trimJoinGotos(Stmt.ElseBody, Join);
                }
                structureIfElseList(Stmt.Body, limits::kIfElseNestedArmPasses,
                                    Med);
                structureIfElseList(Stmt.ElseBody,
                                    limits::kIfElseNestedArmPasses, Med);
                Changed = true;
                continue;
              }
            }
          }
        }
      }
      // Fallthrough if-chain whose only transfer is `goto Join`, then elseWork
      // and Join: `if (c1 && c2 && c3) work; else elseWork;`.
      if ((Stmt.Kind == StmtKind::If || Stmt.Kind == StmtKind::IfElse) &&
          Stmt.Cond && stmtFallsThrough(Stmt)) {
        const va_t Join = uniqueNestedGoto(Stmt);
        if (Join) {
          auto Chain = collectPredChain(Stmt, Join, nullptr);
          if (Chain && Chain->Cond && !Chain->Work.empty()) {
            // Combining the tests removes the inner tests and the jump
            // to the join. A dispatch or a goto can enter either directly,
            // without evaluating the combined condition.
            bool HasInnerEntry = false;
            auto CheckEntry = [&](const HighStmt &S) {
              HasInnerEntry |= Entered(S.Addr);
            };
            walkStmts(Stmt.Body, CheckEntry);
            walkStmts(Stmt.ElseBody, CheckEntry);
            if (HasInnerEntry)
              continue;
            AM.rebuild(Body);
            const size_t NextI = static_cast<size_t>(I) + 1;
            size_t JoinIdx = findTargetIndexOrBlock(AM, Join, Body, Med);
            // AddrMap keeps the first top-level owner. A later join label
            // after elseWork must win over an earlier copy of the same VA.
            // A statement sharing its predecessor's address continues that
            // instruction rather than starting a label.
            if (JoinIdx == SIZE_MAX || JoinIdx <= NextI) {
              for (size_t K = NextI + 1; K < Body.size(); ++K) {
                if (AddrMap::entryAddress(Body[K]) == Join &&
                    AddrMap::entryAddress(Body[K - 1]) != Join) {
                  JoinIdx = K;
                  break;
                }
              }
            }
            if (JoinIdx != SIZE_MAX && JoinIdx > NextI &&
                !rangeHasLoop(Body, NextI, JoinIdx)) {
              bool SharedLabel = false;
              for (size_t K = NextI; K < JoinIdx; ++K) {
                const va_t Address = AddrMap::entryAddress(Body[K]);
                if (Address && Address != InvalidVA &&
                    LiveTargets.count(Address))
                  SharedLabel = true;
              }
              // A value the kept prefix sets goes unset where the inner test
              // fails. Nothing outside the chain may read it, unless the else
              // work sets it again before any read.
              std::set<const HighStmt *> Own;
              walkStatementTree(Stmt,
                                [&](const HighStmt &N) { Own.insert(&N); });
              auto SetAgainBeforeRead = [&](const MedVar &Dest) {
                for (size_t K = NextI; K < JoinIdx; ++K) {
                  if (isSkippablePad(Body[K]))
                    continue;
                  bool Reads = false;
                  walkStatementTree(Body[K], [&](const HighStmt &N) {
                    Reads = Reads || stmtReadsVar(N, Dest);
                  });
                  if (Reads)
                    return false;
                  MedVar Written;
                  ExprPtr Value;
                  if (isValueAssign(Body[K], Written, Value) &&
                      sameMedVar(Written, Dest))
                    return true;
                  if (Body[K].Kind != StmtKind::Assign &&
                      Body[K].Kind != StmtKind::Store &&
                      Body[K].Kind != StmtKind::Call)
                    return false;
                }
                return false;
              };
              const bool KeptValuesSafe =
                  std::all_of(Chain->KeptDests.begin(), Chain->KeptDests.end(),
                              [&](const MedVar &Dest) {
                                return !functionReadsVar(Body, Dest, Own) ||
                                       SetAgainBeforeRead(Dest);
                              });
              if (KeptValuesSafe &&
                  (!SharedLabel || ownsRunHighIR(Body, AM, {NextI, JoinIdx},
                                                 static_cast<size_t>(I)))) {
                Stmt.Kind = StmtKind::IfElse;
                Stmt.Cond = std::move(Chain->Cond);
                Stmt.Body = std::move(Chain->Work);
                Stmt.ElseBody.clear();
                Stmt.ElseBody.reserve(Chain->SkipPrefix.size() + JoinIdx -
                                      NextI);
                for (HighStmt &Skip : Chain->SkipPrefix)
                  Stmt.ElseBody.push_back(std::move(Skip));
                for (size_t K = NextI; K < JoinIdx; ++K)
                  Stmt.ElseBody.push_back(std::move(Body[K]));
                Body.erase(Body.begin() + static_cast<long>(NextI),
                           Body.begin() + static_cast<long>(JoinIdx));
                trimJoinGotos(Stmt.Body, Join);
                trimJoinGotos(Stmt.ElseBody, Join);
                Changed = true;
                continue;
              }
            }
          }
        }
      }
      if (Stmt.Kind != StmtKind::If)
        continue;
      if (!bodyIsSkipGoto(Stmt.Body) || ArmEntered(Stmt.Body))
        continue;
      std::vector<HighStmt> TakenCopies(Stmt.Body.begin(), Stmt.Body.end() - 1);

      // Earlier folds in this same pass may erase statements after I.
      // Address ownership must describe the current list, not stale indices.
      AM.rebuild(Body);
      va_t IfTarget = Stmt.Body.back().GotoTarget;
      if (IfTarget == 0 || IfTarget == InvalidVA)
        continue;

      size_t NextI = static_cast<size_t>(I) + 1;
      if (NextI >= Body.size())
        continue;

      // A block can start before its first surviving HighIR statement (for
      // example COPY return-register, RET). Its own return is never part of
      // the conditional's fallthrough arm. Peeled PHI copies leave the
      // COND_BR target without an exact HighIR address — look inside the
      // Med block when the slack window misses.
      const size_t TargetIndex =
          findTargetIndexOrBlock(AM, IfTarget, Body, Med);
      if (TargetIndex == SIZE_MAX || TargetIndex <= static_cast<size_t>(I))
        continue;

      // A later `goto Join` that lands inside (NextI, TargetIndex) is the
      // else arm of `if (c) goto L_else; then; Join: ...; L_else: else; goto
      // Join`.
      size_t BackEdgeGoto = SIZE_MAX;
      va_t JoinAddr = 0;
      if (TakenCopies.empty()) {
        for (size_t K = TargetIndex; K < Body.size(); ++K) {
          const HighStmt &S = Body[K];
          if (K > TargetIndex &&
              (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse ||
               S.Kind == StmtKind::While || S.Kind == StmtKind::CxxTry ||
               S.Kind == StmtKind::SEHTry))
            break;
          if (S.Kind != StmtKind::Goto)
            continue;
          const size_t JoinIdx = findTargetIndex(AM, S.GotoTarget);
          if (JoinIdx != SIZE_MAX && JoinIdx > static_cast<size_t>(I) &&
              JoinIdx < TargetIndex) {
            BackEdgeGoto = K;
            JoinAddr = S.GotoTarget;
          }
          break;
        }
      }
      if (BackEdgeGoto != SIZE_MAX) {
        const size_t JoinIdx = findTargetIndex(AM, JoinAddr);
        if (JoinIdx != SIZE_MAX && JoinIdx >= NextI &&
            ownsRun(Body, AM, {NextI, JoinIdx}, I, Med) &&
            ownsRun(Body, AM, {TargetIndex, BackEdgeGoto + 1}, I, Med)) {
          Stmt.Kind = StmtKind::IfElse;
          Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
          std::vector<HighStmt> ThenBody;
          for (size_t K = NextI; K < JoinIdx; ++K)
            ThenBody.push_back(std::move(Body[K]));
          std::vector<HighStmt> ElseBody;
          for (size_t K = TargetIndex; K < BackEdgeGoto; ++K)
            ElseBody.push_back(std::move(Body[K]));
          Stmt.Body = std::move(ThenBody);
          Stmt.ElseBody = std::move(ElseBody);
          Body.erase(Body.begin() + static_cast<long>(TargetIndex),
                     Body.begin() + static_cast<long>(BackEdgeGoto + 1));
          Body.erase(Body.begin() + static_cast<long>(NextI),
                     Body.begin() + static_cast<long>(JoinIdx));
          Changed = true;
          continue;
        }
      }

      // `if (c) goto Else; then; goto Join; Else: else; Join:` is if/else.
      // Assign-only diamonds (id PHI) move without ownsRun; richer arms still
      // need exclusive ownership.
      if (TakenCopies.empty() && BackEdgeGoto == SIZE_MAX &&
          TargetIndex > NextI) {
        size_t ThenGoto = SIZE_MAX;
        va_t JoinAddr = 0;
        for (size_t K = NextI; K < TargetIndex; ++K) {
          if (Body[K].Kind == StmtKind::Goto && Body[K].GotoTarget &&
              Body[K].GotoTarget != InvalidVA) {
            ThenGoto = K;
            JoinAddr = Body[K].GotoTarget;
          }
        }
        const size_t JoinIdx = findTargetIndexOrBlock(AM, JoinAddr, Body, Med);
        bool AdjacentElse = ThenGoto != SIZE_MAX && ThenGoto + 1 == TargetIndex;
        if (!AdjacentElse && ThenGoto != SIZE_MAX &&
            ThenGoto + 1 < TargetIndex) {
          AdjacentElse = true;
          for (size_t K = ThenGoto + 1; K < TargetIndex; ++K) {
            if (Body[K].Kind != StmtKind::Nop &&
                Body[K].Kind != StmtKind::Block) {
              AdjacentElse = false;
              break;
            }
          }
        }
        if (ThenGoto != SIZE_MAX && JoinIdx != SIZE_MAX &&
            JoinIdx >= TargetIndex && ThenGoto > NextI && AdjacentElse) {
          auto RangeAssignLike = [&](size_t Begin, size_t End) {
            for (size_t K = Begin; K < End; ++K)
              if (!stmtIsAssignLike(Body[K]))
                return false;
            return Begin < End;
          };
          const bool AssignDiamond =
              RangeAssignLike(NextI, ThenGoto) &&
              RangeAssignLike(TargetIndex, JoinIdx) &&
              ownsRunHighIR(Body, AM, {NextI, ThenGoto},
                            static_cast<size_t>(I)) &&
              ownsRunHighIR(Body, AM, {TargetIndex, JoinIdx},
                            static_cast<size_t>(I));
          if (AssignDiamond) {
            Stmt.Kind = StmtKind::IfElse;
            Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
            std::vector<HighStmt> ThenBody;
            for (size_t K = NextI; K < ThenGoto; ++K)
              ThenBody.push_back(std::move(Body[K]));
            std::vector<HighStmt> ElseBody;
            for (size_t K = TargetIndex; K < JoinIdx; ++K)
              ElseBody.push_back(std::move(Body[K]));
            Stmt.Body = std::move(ThenBody);
            Stmt.ElseBody = std::move(ElseBody);
            Body.erase(Body.begin() + static_cast<long>(TargetIndex),
                       Body.begin() + static_cast<long>(JoinIdx));
            Body.erase(Body.begin() + static_cast<long>(NextI),
                       Body.begin() + static_cast<long>(ThenGoto + 1));
            Changed = true;
            continue;
          }
          // Call / store arms of the same diamond. A later sibling (Format)
          // between Else and Join is not the else arm; keep `goto Join` so
          // the then-arm does not fall into it.
          const size_t ElseEnd =
              findDiamondElseEnd(Body, TargetIndex, JoinIdx, JoinAddr);
          if (ElseEnd != SIZE_MAX && ElseEnd > TargetIndex &&
              rangeHasObservableWork(Body, NextI, ThenGoto) &&
              rangeHasObservableWork(Body, TargetIndex, ElseEnd) &&
              ownsRun(Body, AM, {NextI, ThenGoto}, static_cast<size_t>(I),
                      Med) &&
              ownsRun(Body, AM, {TargetIndex, ElseEnd}, static_cast<size_t>(I),
                      Med)) {
            const bool JoinFollowsElse = ElseEnd == JoinIdx;
            size_t ElseTake = ElseEnd;
            if (JoinFollowsElse && ElseTake > TargetIndex &&
                Body[ElseTake - 1].Kind == StmtKind::Goto &&
                Body[ElseTake - 1].GotoTarget == JoinAddr)
              --ElseTake;
            Stmt.Kind = StmtKind::IfElse;
            Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
            std::vector<HighStmt> ThenBody;
            const size_t ThenTake = JoinFollowsElse ? ThenGoto : ThenGoto + 1;
            for (size_t K = NextI; K < ThenTake; ++K)
              ThenBody.push_back(std::move(Body[K]));
            std::vector<HighStmt> ElseBody;
            for (size_t K = TargetIndex; K < ElseTake; ++K)
              ElseBody.push_back(std::move(Body[K]));
            Stmt.Body = std::move(ThenBody);
            Stmt.ElseBody = std::move(ElseBody);
            Body.erase(Body.begin() + static_cast<long>(TargetIndex),
                       Body.begin() + static_cast<long>(ElseEnd));
            Body.erase(Body.begin() + static_cast<long>(NextI),
                       Body.begin() + static_cast<long>(ThenGoto + 1));
            Changed = true;
            continue;
          }
        }
      }

      // `if (c) goto L; <fallthrough>; L:` with no else back-edge is
      // `if (!c) { fallthrough; } L:`. Skip assign-only prefixes (throw
      // joins / PHI copies) so `if (arg0 == 7) throw` stays that shape.
      // A trailing `goto Join` in the skip range is real work: hiding it
      // leaves the else arm dead after an unconditional jump.
      auto RangeHasWork = [&](size_t Begin, size_t End) {
        for (size_t K = Begin; K < End; ++K) {
          const HighStmt &S = Body[K];
          if (S.Kind == StmtKind::Call || S.Kind == StmtKind::If ||
              S.Kind == StmtKind::IfElse || S.Kind == StmtKind::Store ||
              S.Kind == StmtKind::CxxTry || S.Kind == StmtKind::SEHTry ||
              S.Kind == StmtKind::While)
            return true;
          if (S.Kind == StmtKind::Assign && S.Val &&
              S.Val->Kind == ExprKind::Call)
            return true;
        }
        return false;
      };
      bool SkipIsElseGoto = false;
      bool SkipHasLoop = false;
      for (size_t K = NextI; K < TargetIndex; ++K) {
        const HighStmt &S = Body[K];
        if (S.Kind == StmtKind::While)
          SkipHasLoop = true;
        if (S.Kind == StmtKind::Goto && S.GotoTarget &&
            S.GotoTarget != InvalidVA && S.GotoTarget != IfTarget)
          SkipIsElseGoto = true;
      }
      // A PHI copy on the taken edge may feed a use beyond the first few
      // statements at the target (including a nested loop or call). Keep that
      // edge intact; liveness cleanup can remove truly unused copies later.
      if (TakenCopies.empty() && BackEdgeGoto == SIZE_MAX &&
          TargetIndex > NextI && TargetIndex < Body.size() &&
          AddrMap::entryAddress(Body[TargetIndex]) == IfTarget &&
          !SkipIsElseGoto && !SkipHasLoop &&
          RangeHasWork(NextI, TargetIndex) &&
          ownsRun(Body, AM, {NextI, TargetIndex}, I, Med)) {
        Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
        Stmt.Body.clear();
        for (size_t K = NextI; K < TargetIndex; ++K)
          Stmt.Body.push_back(std::move(Body[K]));
        Body.erase(Body.begin() + static_cast<long>(NextI),
                   Body.begin() + static_cast<long>(TargetIndex));
        Changed = true;
        continue;
      }

      auto Else = findElseTarget(Body, NextI, IfTarget, TargetIndex);

      // Early-return fold.
      if (TakenCopies.empty() && Else.HasEarlyReturn && Else.Target == 0 &&
          Else.ReturnIdx != SIZE_MAX &&
          Else.FallthroughIndices.size() == Else.ReturnIdx - NextI + 1 &&
          ownsRun(Body, AM, {NextI, Else.ReturnIdx + 1}, I, Med)) {
        // The complete false-edge prefix, including its PHI copies, belongs
        // before this return. Shared entries must retain their original scope.
        Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
        Stmt.Body.clear();
        for (size_t Idx : Else.FallthroughIndices)
          Stmt.Body.push_back(std::move(Body[Idx]));
        for (auto It = Else.FallthroughIndices.rbegin();
             It != Else.FallthroughIndices.rend(); ++It)
          Body.erase(Body.begin() + static_cast<long>(*It));
        // The taken edge can skip entries owned by other branches after the
        // return. Inverting the test does not turn those entries into its
        // fallthrough. Keep the original transfer unless its target is next.
        if (NextI >= Body.size() ||
            AddrMap::entryAddress(Body[NextI]) != IfTarget) {
          HighStmt Transfer;
          Transfer.Kind = StmtKind::Goto;
          Transfer.GotoTarget = IfTarget;
          Body.insert(Body.begin() + static_cast<long>(NextI),
                      std::move(Transfer));
        }
        Changed = true;
        continue;
      }

      // Same-target fold: both branches goto the same address.
      if (IfTarget == Else.Target) {
        if (!ownsRun(Body, AM, {NextI, Else.GotoIdx + 1}, I, Med))
          continue;
        // Both arms reach this target, but it need not be their physical
        // continuation: another branch can own statements between the common
        // transfer and its target. Keep that transfer unless the next emitted
        // statement is exactly the target; never fall through the intervening
        // code merely because both arms agree where to jump.
        const bool TargetFollows =
            Else.GotoIdx + 1 < Body.size() &&
            AddrMap::entryAddress(Body[Else.GotoIdx + 1]) == IfTarget;
        if (TakenCopies.empty()) {
          Stmt.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Stmt.Cond);
          Stmt.Body.clear();
          for (size_t K = NextI; K < Else.GotoIdx; ++K)
            Stmt.Body.push_back(std::move(Body[K]));
        } else {
          Stmt.Kind = StmtKind::IfElse;
          Stmt.Body = std::move(TakenCopies);
          for (size_t K = NextI; K < Else.GotoIdx; ++K)
            Stmt.ElseBody.push_back(std::move(Body[K]));
        }
        Body.erase(Body.begin() + static_cast<long>(NextI),
                   Body.begin() +
                       static_cast<long>(Else.GotoIdx + TargetFollows));
        Changed = true;
        continue;
      }

      // General if/else structuring with merge-point inference.
      va_t IfDest = findGotoDestination(Body, AM, IfTarget);
      va_t ElseDest =
          Else.Target != 0 ? findGotoDestination(Body, AM, Else.Target) : 0;
      va_t MergeTarget =
          inferMergeTarget(IfTarget, IfDest, Else.Target, ElseDest);

      auto IfResult = collectStmtsForTarget(Body, AM, IfTarget, MergeTarget);
      const size_t InlineEnd = Else.Target != 0 ? Else.GotoIdx + 1 : NextI;
      auto FoldSharedTail = [&]() {
        if (TargetIndex >= Body.size() ||
            AddrMap::entryAddress(Body[TargetIndex]) != IfTarget)
          return false;
        if (TargetIndex > NextI &&
            !ownsRun(Body, AM, {NextI, TargetIndex}, I, Med))
          return false;
        // Both arms now continue at the original target. Only the exclusive
        // false prefix moves; shared tail labels and statements stay in place.
        std::vector<HighStmt> FalseBody;
        for (size_t K = NextI; K < TargetIndex; ++K)
          FalseBody.push_back(std::move(Body[K]));
        Stmt.Kind = FalseBody.empty() ? StmtKind::If : StmtKind::IfElse;
        Stmt.Body = std::move(TakenCopies);
        Stmt.ElseBody = std::move(FalseBody);
        Body.erase(Body.begin() + static_cast<long>(NextI),
                   Body.begin() + static_cast<long>(TargetIndex));
        return true;
      };
      // The immediately following target also belongs to the false edge.
      if (IfResult.Start == NextI || !ownsRun(Body, AM, IfResult, I, Med) ||
          (InlineEnd > NextI &&
           (!ownsRun(Body, AM, {NextI, InlineEnd}, I, Med) ||
            (IfResult.Start < InlineEnd && IfResult.End > NextI)))) {
        Changed |= FoldSharedTail();
        continue;
      }

      // A run stopped at the merge still has a fallthrough successor. Moving
      // it must preserve that edge even when the merge is not adjacent to I.
      // PHI copies belong to the fallthrough edge, not to an instruction
      // entry. Their address can be the loop latch still inside the moved run;
      // naming it would reenter the latch or create a second label for it.
      const bool NeedsSuccessor = !endsWithTransfer(Body[IfResult.End - 1]);
      const va_t Successor = IfResult.End < Body.size()
                                 ? AddrMap::entryAddress(Body[IfResult.End])
                                 : 0;
      if (NeedsSuccessor && (!Successor || Body[IfResult.End].IsPhiCopy)) {
        Changed |= FoldSharedTail();
        continue;
      }

      std::vector<std::pair<size_t, size_t>> Ranges{
          {IfResult.Start, IfResult.End}};
      if (InlineEnd > NextI)
        Ranges.push_back({NextI, InlineEnd});
      size_t Continuation = NextI;
      for (size_t N = 0; N < Ranges.size(); ++N)
        for (auto [Start, End] : Ranges)
          if (Continuation >= Start && Continuation < End)
            Continuation = End;
      const bool MergeIsContinuation =
          MergeTarget != 0 && Continuation < Body.size() &&
          findTargetIndex(AM, MergeTarget) == Continuation;

      std::vector<HighStmt> IfBody = std::move(TakenCopies);
      for (size_t K = IfResult.Start; K < IfResult.End; ++K)
        IfBody.push_back(std::move(Body[K]));
      if (NeedsSuccessor) {
        HighStmt Transfer;
        Transfer.Kind = StmtKind::Goto;
        Transfer.GotoTarget = Successor;
        LiveTargets.insert(Transfer.GotoTarget);
        IfBody.push_back(std::move(Transfer));
      }
      std::vector<HighStmt> ElseBody;
      for (size_t K = NextI; K < InlineEnd; ++K)
        ElseBody.push_back(std::move(Body[K]));
      if (MergeIsContinuation) {
        trimMergeGoto(IfBody, MergeTarget);
        trimMergeGoto(ElseBody, MergeTarget);
      }
      if (!ElseBody.empty())
        Stmt.Kind = StmtKind::IfElse;
      Stmt.Body = std::move(IfBody);
      Stmt.ElseBody = std::move(ElseBody);

      // Erase moved ranges largest-first; the preflight proved disjointness.
      std::sort(Ranges.begin(), Ranges.end(),
                [](auto &A, auto &B) { return A.first > B.first; });
      for (auto &[Start, End] : Ranges) {
        if (End <= Body.size())
          Body.erase(Body.begin() + static_cast<long>(Start),
                     Body.begin() + static_cast<long>(End));
      }

      Changed = true;
    }
    NestedChanged |= Changed;
  }
  {
    // The list's own targets are collected only when a pair could fold, and
    // the function's are not copied: this runs for every list on every visit.
    std::optional<std::set<va_t>> Targets;
    VariableReaders Readers(IfElseFunctionBody ? *IfElseFunctionBody : Body);
    NestedChanged |= dropDuplicateSkipGotos(
        Body,
        [&](va_t Address) {
          if (!Targets)
            Targets = enteredAddresses(Body);
          return Targets->count(Address) ||
                 (IfElseFunctionTargets &&
                  IfElseFunctionTargets->count(Address));
        },
        Readers);
  }
  for (size_t I = 0; dropsPredicateCopies(Med) && I < Body.size(); ++I) {
    HighStmt &S = Body[I];
    if ((S.Kind != StmtKind::If && S.Kind != StmtKind::IfElse) || !S.Cond)
      continue;
    // Composed only for a nested test that can use it.
    ExprPtr Pred;
    for (size_t J = 0; J < S.Body.size(); ++J)
      if (S.Body[J].Kind == StmtKind::If ||
          S.Body[J].Kind == StmtKind::IfElse) {
        if (!Pred)
          Pred = outerCondFromSiblings(Body, I, S.Cond);
        NestedChanged |= dropUnusedTrailingAssigns(S.Body, J, Pred, Med);
      }
  }
  // The bottom-up traversal already visited every child.  Visiting them
  // again doubles work at each nesting level, so it happens only when they
  // may have more to do: a child that changed on its last visit, newly
  // assembled arms, or a rewrite of this list.
  if (!ChildrenStructured || NestedChanged)
    for (HighStmt &S : Body) {
      NestedChanged |=
          structureIfElseNested(S.Body, limits::kIfElseNestedArmPasses, Med);
      NestedChanged |= structureIfElseNested(
          S.ElseBody, limits::kIfElseNestedArmPasses, Med);
      for (auto &C : S.Cases)
        NestedChanged |=
            structureIfElseNested(C.Body, limits::kIfElseNestedArmPasses, Med);
      NestedChanged |= structureIfElseNested(
          S.DefaultBody, limits::kIfElseNestedArmPasses, Med);
      for (auto &Clause : S.EHClauseBodies)
        NestedChanged |=
            structureIfElseNested(Clause, limits::kIfElseNestedArmPasses, Med);
    }
  if (WantDetail) {
    auto Ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - T0)
                  .count();
    if (Body.size() >=
            ::neverd::limits::ir::
                kHighCFSimplifyIfElseStructureIfElseListBodySizeLimit ||
        Ms >= 2)
      syncWarning() << "m2h-ifelse-list: size=" << Body.size()
                    << " passes=" << Pass << " cap=" << MaxPasses
                    << " ms=" << Ms << "\n";
  }
  return NestedChanged;
}

} // namespace neverd
