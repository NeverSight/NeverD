//===- NumberResult.h - What a body returns as a number ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What a body leaves in the floating-point return register where it returns.
/// Compiled code copies memory through that register too, and only the ways a
/// routine returns tell such a copy from its result.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_NUMBERRESULT_H
#define NEVERD_LIB_IR_LOW_NUMBERRESULT_H

#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/ArrayRef.h"

#include <optional>

namespace neverd {

class BodyBlockIndex;
struct TargetRegInfo;

/// What each way the body of \p Blocks returns leaves in the floating-point
/// return register of \p Registers. The first block is the entry. Reuse the
/// body's block IDs and branch targets. An unresolved predecessor leaves the
/// summary unknown, including whether a floating result can be ruled out.
std::optional<NumberResult> numberResult(llvm::ArrayRef<LowBlock> Blocks,
                                         const TargetRegInfo &Registers,
                                         const BodyBlockIndex &Index);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_NUMBERRESULT_H
