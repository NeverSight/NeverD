//===- HighCFSimplifyDetail.h - CF simplification internals ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal types and function declarations shared between the
/// control-flow simplification files: HighCFSimplify.cpp,
/// HighCFSimplifyIfElse.cpp, HighLoopRecovery.cpp, and
/// HighIfChainToSwitch.cpp.
///
/// This header is an implementation detail of the high/ library and
/// should NOT be included by code outside lib/ir/high/structure/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_STRUCTURE_HIGHCFSIMPLIFYDETAIL_H
#define NEVERD_IR_HIGH_STRUCTURE_HIGHCFSIMPLIFYDETAIL_H

#include "../HighFaults.h"

#include "neverd/ir/high/HighIR.h"

#include <algorithm>
#include <set>
#include <unordered_map>
#include <vector>

namespace neverd {

/// Whether a call can be copied onto mutually exclusive return paths.
bool isDuplicableTailCall(const HighExpr &Call);

/// The first child of a statement can share its parent's instruction. The C
/// label then belongs to the parent, just as adjacent statements at one
/// address share the label on the first one.
inline bool beginsAddressGroup(const std::vector<HighStmt> &L, size_t I,
                               va_t Parent) {
  const va_t Addr = L[I].Addr;
  return Addr != 0 && Addr != InvalidVA &&
         Addr != (I == 0 ? Parent : L[I - 1].Addr);
}

/// Visit every statement and whether it starts an address group. Only the
/// first body continues the parent's instruction. Other arms start afresh.
template <typename F>
void walkAddressGroups(const std::vector<HighStmt> &L, const F &Visit,
                       va_t Parent = 0) {
  for (size_t I = 0; I < L.size(); ++I) {
    const HighStmt &S = L[I];
    Visit(S, beginsAddressGroup(L, I, Parent));
    walkAddressGroups(S.Body, Visit, S.Addr);
    walkAddressGroups(S.ElseBody, Visit);
    for (const auto &C : S.Cases)
      walkAddressGroups(C.Body, Visit);
    walkAddressGroups(S.DefaultBody, Visit);
    for (const auto &ClauseBody : S.EHClauseBodies)
      walkAddressGroups(ClauseBody, Visit);
  }
}

using StatementStarts = std::unordered_map<va_t, unsigned>;

inline StatementStarts statementStarts(const std::vector<HighStmt> &Body) {
  StatementStarts Starts;
  walkAddressGroups(Body, [&](const HighStmt &S, bool StartsGroup) {
    if (StartsGroup)
      ++Starts[S.Addr];
  });
  return Starts;
}

/// Address-to-statement-index map used by multiple CF simplification passes.
struct AddrMap {
  // Generated continuation guards use the last valid addresses as labels.
  // An in-band sentinel must not exclude those labels from the index.
  std::unordered_map<va_t, size_t> Idx;
  std::vector<std::pair<va_t, size_t>> Sorted;
  bool SortedValid = false;

  /// A synthetic always-true loop executes its first instruction immediately.
  /// It can share that continuation without acquiring another emitted label.
  /// A conditional loop or any prefix before the header is not equivalent.
  static va_t entryAddress(const HighStmt &S) {
    if (S.Addr)
      return S.Addr;
    if (S.Kind == StmtKind::While && S.LoopHeaderAddr &&
        S.LoopHeaderAddr != InvalidVA && S.Cond &&
        S.Cond->Kind == ExprKind::Const && S.Cond->ConstVal &&
        S.Cond->Operands.empty() &&
        S.Cond->MemoryOrdering == NdMemoryOrdering::None &&
        S.Cond->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !S.Body.empty() && !S.Body.front().IsPhiCopy &&
        S.Body.front().Addr == S.LoopHeaderAddr)
      return S.LoopHeaderAddr;
    return 0;
  }

  void rebuild(const std::vector<HighStmt> &Stmts) {
    Idx.clear();
    Idx.reserve(Stmts.size());
    for (size_t I = 0; I < Stmts.size(); ++I)
      if (const va_t Address = entryAddress(Stmts[I]))
        Idx.try_emplace(Address, I);
    SortedValid = false;
  }

  void ensureSorted() {
    if (SortedValid)
      return;
    Sorted.clear();
    Sorted.reserve(Idx.size());
    for (auto &[Addr, I] : Idx)
      Sorted.push_back({Addr, I});
    std::sort(Sorted.begin(), Sorted.end());
    SortedValid = true;
  }
};

struct MedFunc;

/// Convert layout-backward gotos only after proving their native loop region.
/// Defined in HighLoopRecovery.cpp.
void detectAndConvertLoops(HighFunc &Func,
                           const std::unordered_map<va_t, int> &AddrToBlock,
                           const MedFunc &Med, bool IsMega);

/// Recover switch statements from if-chains comparing the same variable.  An
/// exception dispatcher enters \p DispatcherEntries without a jump.
/// Defined in HighIfChainToSwitch.cpp.
void recoverSwitchStatements(HighFunc &Func,
                             const std::set<va_t> &DispatcherEntries);
/// True when control never reaches the statement after \p S: a return,
/// jump, noreturn call or endless loop.
bool highStmtEndsItsBlock(const HighStmt &S);
/// Whether control never runs past \p S, a switch recovered from a jump table:
/// every value that reaches the table's jump has a case, and each case leaves.
bool leavesByItsTable(const HighFunc &Func, const HighStmt &S);
void cleanupGuardBeforeSwitch(HighFunc &Func);

/// Fold if(cond){goto} patterns into if/else trees, up to \p MaxPasses
/// iterations.  Something other than a jump, such as the unwinder, enters
/// \p DispatcherEntries.  Defined in HighCFSimplifyIfElse.cpp.
void structureIfElse(HighFunc &Func, int MaxPasses, const MedFunc *Med,
                     const std::set<va_t> &DispatcherEntries);
void structureIfElse(HighFunc &Func, int MaxPasses,
                     const MedFunc *Med = nullptr);

/// Negate one condition without reevaluating its operands. Equality trees
/// retain readable comparisons; other expressions keep an explicit Boolean NOT.
ExprPtr invertHighCond(ExprPtr Condition);

/// True when exceptions enter or leave \p Func in ways its statement tree does
/// not spell: a language exception table, an exception statement or clause,
/// or a MedIR block with exceptional edges. The unwinder enters catch
/// continuations and landing pads without a goto, so a fold that deletes or
/// moves statements because two copies compare equal leaves such a function
/// unchanged. Defined in HighCFSimplifyIfElse.cpp.
bool hasExceptionFlow(const HighFunc &Func, const MedFunc *Med);

} // namespace neverd

#endif // NEVERD_IR_HIGH_STRUCTURE_HIGHCFSIMPLIFYDETAIL_H
