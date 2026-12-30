//===- MedFrameBorrow.h - Frame address arguments --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match a frame address to the call operand that borrows it.

#ifndef NEVERD_IR_MED_PASS_MEDFRAMEBORROW_H
#define NEVERD_IR_MED_PASS_MEDFRAMEBORROW_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>

namespace neverd {

struct BinaryImage;
class EntryStackOffsetProof;

namespace detail {

/// Input zero is the target. The same SSA value read at another width or
/// in another position is not the recovered argument.
inline bool boundFrameInput(const MedCallInfo &Call, const MedOp &Op,
                            unsigned Input) {
  return Input && Input < Op.NumInputs && Input <= Call.Args.size() &&
         Op.Inputs[Input] == Call.Args[Input - 1] &&
         Op.Inputs[Input].Size == Call.Args[Input - 1].Size;
}

/// Check a direct borrow that reaches a verified byte transfer. This can
/// exclude numeric uses, not establish that an argument word is unread.
bool fixedTransferBorrow(const MedFunc &Caller, const MedCallInfo &Call,
                         const MedFunc &Body, const BinaryImage &Image,
                         llvm::ArrayRef<unsigned> Positions,
                         EntryStackOffsetProof &Offsets, size_t &Work);

} // namespace detail
} // namespace neverd

#endif // NEVERD_IR_MED_PASS_MEDFRAMEBORROW_H
