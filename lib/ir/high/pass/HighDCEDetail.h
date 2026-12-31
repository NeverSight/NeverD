//===- HighDCEDetail.h - Shared DCE utilities -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal types and utilities shared between the dead-code elimination
/// framework (HighDCE.cpp) and copy propagation passes (HighCopyProp.cpp).
///
/// This header is an implementation detail of the high/ library and
/// should NOT be included by code outside lib/ir/high/pass/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_PASS_HIGHDCEDETAIL_H
#define NEVERD_IR_HIGH_PASS_HIGHDCEDETAIL_H

#include "../HighExprUseCounts.h"

#include "neverd/ir/high/HighIR.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace neverd {

/// Short alias used pervasively in DCE / copy-prop code.
inline VarKey VK(const MedVar &V) { return varKey(V); }

/// The two DenseMap sentinel pairs must lie outside the range of VarKey.
/// Widen only the id and keep the same SSA and parameter identities.
using DenseVarKey = std::pair<int64_t, int>;

//===----------------------------------------------------------------------===//
// Shared helpers  (defined in HighCopyProp.cpp)
//===----------------------------------------------------------------------===//

void filterStableCopyCandidates(const std::vector<HighStmt> &Stmts,
                                VarKeyMap<ExprPtr> &Candidates);
void resolveCopyChains(VarKeyMap<ExprPtr> &Map);
/// Drop a jump to the loop right after it when falling in does the same.
void eliminateGotoToLoop(std::vector<HighStmt> &Stmts);
void rewriteRhsVars(std::vector<HighStmt> &Stmts,
                    const VarKeyMap<ExprPtr> &Map);
/// Reads and effects belong to their original statement. Without an ordering
/// proof, expression propagation cannot move or duplicate them at a use.
bool containsNonMovableEffect(const ExprPtr &E);
/// Whether evaluating \p E makes a call, at any depth: a conversion of a
/// call's result, or a part of it, makes the call as much as the result does.
bool containsCall(const HighExpr *E);
/// Nothing reads the value \p S assigns. Make \p S the statement of the calls
/// and stores the value makes; \returns false where it makes none, and \p S
/// can go.
bool keepOnlyEffects(HighStmt &S);
/// Nothing reads the value \p S assigns, a conversion of one read that must
/// happen (HighExpr::SourceObservedLoad): make \p S the statement of that
/// read. \returns false where the value is anything else.
bool keepObservedRead(HighStmt &S);
/// Return whether a use was replaced after the stability proof admitted it.
bool inlineSingleDefs(std::vector<HighStmt> &Stmts,
                      const VarKeyMap<ExprPtr> &Defs);

//===----------------------------------------------------------------------===//
// Copy propagation phases  (defined in HighCopyProp.cpp)
//===----------------------------------------------------------------------===//

void resolveRegAliases(std::vector<HighStmt> &Stmts);
void foldCopyChains(HighFunc &Func);
void propagatePhiCopies(std::vector<HighStmt> &Stmts);
void foldMultiUseCopies(std::vector<HighStmt> &Stmts);
void inlineSingleDefSingleUse(std::vector<HighStmt> &Stmts);
void scopedCopyPropagation(std::vector<HighStmt> &Stmts);
void eliminateRegAliasCopies(HighFunc &Func);
void eliminateLoopAliases(std::vector<HighStmt> &Stmts);

//===----------------------------------------------------------------------===//
// Dead store elimination  (defined in HighDeadStoreElim.cpp)
//===----------------------------------------------------------------------===//

void elimConsecutiveDeadStores(std::vector<HighStmt> &Stmts);
void elimUnreadPrivateFrameStores(HighFunc &Func, Arch Architecture);
/// Drop each private frame store of a scratch register's incoming value that
/// nothing observes. Where \p Format's convention leaves the value undefined
/// (an alignment `push rax`), the store goes unless the function reads one of
/// its bytes back before it overwrites it. A scratch register the function
/// takes no parameter in may still hold a value (i386 `push eax`, and any in a
/// function that keeps the registers of the code it interrupted): its store
/// goes only if the function also makes no call and hands no frame address on
/// before it has overwritten every byte it reads.
void elimUndefinedEntryScratchStores(HighFunc &Func, Arch Architecture,
                                     BinaryFormat Format);
void forwardPrivateFrameLoads(HighFunc &Func, Arch Architecture);
/// The same forwarding; writebacks are proven across joins only when
/// \p AcrossJoins is set. \returns whether that proof changed \p Func.
bool forwardPrivateFrameLoads(HighFunc &Func, Arch Architecture,
                              bool AcrossJoins);
/// Forward scalar copies through nonescaping private slots on the shared
/// source-flow graph. Calls must already carry complete source ABI bindings.
/// Every reaching context must agree; cycles and exhausted budgets do nothing.
bool forwardBoundPrivateFrameCopies(HighFunc &Func, Arch Architecture);
void narrowSourceConcatLocals(HighFunc &Func);
/// Define each register value whose every read selects the same low bytes as
/// that zero-extended prefix, dropping only pure upper bytes.
void narrowUnreadRegisterBytes(HighFunc &Func,
                               Arch Architecture = Arch::Unknown);
/// Propagate exact observed bits through definitions, project unread integer
/// computations, and zero unknown leaves with no observed bit. Effects stay.
void zeroUndemandedUnknownBytes(HighFunc &Func, Arch Architecture);
/// Whether evaluating an unused integer value can be discarded without a
/// memory access, call, or trap. This never supplies values for unknown bits.
bool discardableIntegerValue(const ExprPtr &Root, size_t &Budget);
/// Whether the expanded operand tree fits the comparison budget and its
/// values can be repeated or discarded without changing any observation.
bool canCompareIntegerTree(const ExprPtr &Root, size_t Budget);
/// Reuse the same discardability proof across an expression-cleanup pass.
/// Classified nodes stay alive; rewrites may discard effects but must not
/// introduce an effect into a value already proved discardable.
class DiscardableIntegerValues {
  enum class State { Visiting, Required, Discardable };
  std::unordered_map<ExprPtr, State> States;

public:
  bool canDiscard(const ExprPtr &Root);
};
/// Whether an integer value may go unevaluated: arithmetic, bit operations,
/// comparisons and selections of locals and constants, which cannot access
/// memory, call, divide or trap.
bool harmlessIntegerValue(const ExprPtr &Root, size_t &Budget);

//===----------------------------------------------------------------------===//
// Expression simplification  (defined in HighExprSimplify.cpp)
//===----------------------------------------------------------------------===//

/// The words single-assignment locals hold while names are still SSA, for
/// the word identities to look through: `t = x & y; (x ^ y) + (t + t)` folds
/// as `(x ^ y) + 2 * (x & y)` does. A register or temporary local counts
/// when one assignment, no phi copy, writes it, and it holds a plain AND, OR
/// or XOR of two leaves that are just as stable: constants and parameters,
/// registers and temporaries written at most once. Nothing whose address is
/// taken or that an intrinsic writes counts. Valid until names merge
/// (renameVars), and only for the statements it was built from.
class HighSSAWords {
public:
  explicit HighSSAWords(const std::vector<HighStmt> &Stmts);
  /// The word \p Local holds, or null.
  ExprPtr wordOf(const HighExpr &Local) const;
  /// The truth \p Local holds where it is a boolean combination of
  /// comparisons of one floating pair of stable leaves, or null: x86's flags
  /// of one UCOMISD, which a SETA and a JBE both test, are such locals.
  ExprPtr truthOf(const HighExpr &Local) const;
  bool empty() const { return Words.empty() && Truths.empty(); }

private:
  VarKeyMap<ExprPtr> Words;
  VarKeyMap<ExprPtr> Truths;
};

/// Return whether an expression or a shared node's operands were rewritten.
bool simplifyAllExprs(std::vector<HighStmt> &Stmts);
/// Apply the word identities alone, reading through the locals of \p Words,
/// which were built from \p Stmts as they are. Whether anything changed.
bool foldWordIdentities(std::vector<HighStmt> &Stmts,
                        const HighSSAWords &Words);
void removeUnreachableCode(std::vector<HighStmt> &Stmts);
/// Normalize native entry ownership before dead edge copies lose their PHI
/// provenance. Uses the same coalescer as final source normalization.
void coalesceBranchEntryStatements(std::vector<HighStmt> &Stmts);
void eliminateUnusedValues(std::vector<HighStmt> &Stmts);
void eliminateUnusedValues(HighFunc &Func);

//===----------------------------------------------------------------------===//
// Variable renaming and post-rename cleanup  (defined in HighVarRename.cpp)
//===----------------------------------------------------------------------===//

void renameVars(std::vector<HighStmt> &Stmts);
void renameVars(HighFunc &Func);
void postRenameCleanup(HighFunc &Func);
void postRenameCleanup(std::vector<HighStmt> &Stmts);

} // namespace neverd

#endif // NEVERD_IR_HIGH_PASS_HIGHDCEDETAIL_H
