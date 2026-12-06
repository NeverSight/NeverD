//===- RegistrationCallFault.h - Bound PE32 memory faults -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identify the physical fault reached with one caller's actual arguments.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONCALLFAULT_H
#define NEVERD_IR_LOW_X86_REGISTRATIONCALLFAULT_H

#include "RegistrationFrame.h"

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct LowOp;
namespace registration_state {
/// Private callee writes and initialized reads may precede the access. A
/// caller must still prove filter disposition and the resulting unwind.
std::optional<SEHExceptionOrigin> checkedPlainCallReadFault(
    const BinaryImage &Image, const LowFunc &Caller, const LowOp &Call,
    const FrameState &Parent, const std::set<int32_t> &Initialized,
    size_t &Work, const std::map<int32_t, FrameValue> *BorrowedWords = nullptr,
    std::set<std::pair<int32_t, int32_t>> *BorrowedReads = nullptr);
} // namespace registration_state
} // namespace neverd
#endif
