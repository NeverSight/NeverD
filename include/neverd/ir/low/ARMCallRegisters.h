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
#include <set>

namespace neverd {

/// Read each direct tail target once, using \p ReadOmitted for an entry
/// outside the selected bodies. Bit I denotes the I-th core
/// argument register in the ARM target description. This is an observation
/// proof only. It gives neither the call's arity nor a preservation mask.
std::map<va_t, GPRFamilyMask>
armUnreadTailArguments(llvm::ArrayRef<LowFunc> Functions,
                       llvm::function_ref<LowFunc(va_t)> ReadOmitted);

/// The second ARM32 argument word shares R1 with the high result word.
inline constexpr GPRFamilyMask kARMHighWordArgument = GPRFamilyMask{1} << 1;

/// Extend the direct-callee facts with entries that overwrite R1 before
/// any read or return, including through a further direct call. A restricted
/// run can supply the bodies of omitted direct targets, one level deep.
void addARMHighWordOverwrites(
    llvm::ArrayRef<LowFunc> Functions, std::map<va_t, GPRFamilyMask> &Unread,
    llvm::function_ref<LowFunc(va_t)> ReadOmitted = nullptr);

/// Direct calls whose continuations overwrite their R1 result on all paths.
/// Overwrites checks an implicit use at the next direct call.
std::set<va_t>
armUnreadHighResultSites(const LowFunc &F,
                         llvm::function_ref<bool(const LowOp &)> Overwrites);

} // namespace neverd

#endif // NEVERD_IR_LOW_ARMCALLREGISTERS_H
