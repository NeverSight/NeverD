//===- ARMCallRegisters.h - ARM32 argument observations ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Incoming argument registers a direct ARM32 callee does not observe.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_ARMCALLREGISTERS_H
#define NEVERD_IR_LOW_ARMCALLREGISTERS_H

#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>

namespace neverd {

/// Read each direct tail target once, using \p ReadOmitted for an entry
/// outside the selected bodies. Bit I denotes the I-th core
/// argument register in the ARM target description. This is an observation
/// proof only. It gives neither the call's arity nor a preservation mask.
std::map<va_t, GPRFamilyMask>
armUnreadTailArguments(llvm::ArrayRef<LowFunc> Functions,
                       llvm::function_ref<LowFunc(va_t)> ReadOmitted);

} // namespace neverd

#endif // NEVERD_IR_LOW_ARMCALLREGISTERS_H
