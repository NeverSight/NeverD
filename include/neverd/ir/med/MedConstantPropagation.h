//===- MedConstantPropagation.h - Stable MedIR constants --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared SSA identity rules and bounded invariant-value propagation.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDCONSTANTPROPAGATION_H
#define NEVERD_IR_MED_MEDCONSTANTPROPAGATION_H

#include "neverd/ir/NdOps.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>
#include <set>

namespace neverd {
struct MedFunc;
struct MedBlock;
struct MedOp;
struct PhiNode;
struct BinaryImage;
struct MedVar;

/// Evaluate a scalar extension or byte slice of a known constant. Keep its
/// provenance and decline views of addresses or values wider than a word.
std::optional<MedVar> medConstantView(const MedOp &View, const MedVar &Input);

/// Shift known scalar operands at their declared widths. Return the shifted
/// input bits before conversion to the destination. A wider operand needs
/// more than the scalar folder's word; leave that operation intact.
std::optional<uint64_t> medConstantShift(const MedOp &Op, uint64_t Value,
                                         uint64_t Count);

/// A boolean fixed by comparing the same, equally sized SSA observation.
/// Unspecified values and distinct occurrences remain input-dependent.
std::optional<bool> selfComparisonConstant(NdOp Opcode, const MedVar &A,
                                           const MedVar &B);

/// A PHI supplies one same-width value for every actual ordinary incoming
/// edge, with no extra, duplicate, or implicit exceptional entry value.
bool hasCompleteOrdinaryPhiInputs(const MedBlock &Block, const PhiNode &Phi,
                                  const std::set<int> &Incoming);

/// A literal INDIR_CALL target denotes implicit pointer storage, whereas its
/// register/temp operand is already a callable value. Keep that value's SSA
/// occurrence even when its producer becomes constant; substituting the bits
/// would introduce a memory read. Ordinary arguments retain constant folding.
constexpr bool canPropagateConstantToOperand(NdOp Opcode, unsigned Index) {
  return Opcode != NdOp::INDIR_CALL || Index != 0;
}

/// Whether \p Op of \p Block defines a constant the exception runtime leaves
/// in a register where it resumes the function.  It keeps its name: a return
/// of it hands back nothing the function wrote (settleReturnContracts).
bool isRuntimeConstant(const MedBlock &Block, const MedOp &Op);

/// Propagate equal, fully seeded constants through pure same-width SSA copies
/// and complete PHIs. Preserve occurrence-sensitive address provenance and
/// reject uninitialized cycles. Returns whether any operand changed; exhausted
/// analysis budgets leave the function unchanged.
bool propagateInvariantConstants(MedFunc &Func);

/// Names each value the solver finds constant in \p Func as it stands, with
/// its constant, and changes nothing. A reader that cannot wait for the
/// operands to be replaced asks here, so one solver decides what copies and
/// PHIs carry. Exhausted analysis budgets name no value. Propagation replaces
/// nothing in a function that exceptions cross; this still names what its
/// copies carry and its complete PHIs outside the blocks an exception enters.
void forEachInvariantConstant(
    const MedFunc &Func,
    llvm::function_ref<void(const MedVar &Value, const MedVar &Constant)>
        Report);

/// Evaluate bounded, side-effect-free scans of immutable linked-image tables.
/// A scan is replaced only after every iteration and its exit values have
/// been proved. Mutable/volatile memory, unknown control, and exhausted bounds
/// leave that loop intact.
bool foldImmutableTableScans(MedFunc &Func, const BinaryImage &Image);
} // namespace neverd

#endif // NEVERD_IR_MED_MEDCONSTANTPROPAGATION_H
