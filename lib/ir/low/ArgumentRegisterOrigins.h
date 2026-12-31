//===- ArgumentRegisterOrigins.h - What calls are entered with -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where what a routine's argument registers hold at its calls comes from.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_ARGUMENTREGISTERORIGINS_H
#define NEVERD_LIB_IR_LOW_ARGUMENTREGISTERORIGINS_H

#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <vector>

namespace neverd {

/// What a register may hold on the ways to a point of a routine: the value the
/// routine was entered with, one it set, or what a call it made left there.
enum ArgumentOrigin : uint8_t {
  EntryValue = 1,
  SetValue = 2,
  CallLeftover = 4,
};

/// The origins of each register, in the order it was asked for.
using ArgumentOrigins = llvm::SmallVector<uint8_t, 8>;

/// Independent entries and exceptional transfers can bypass ordinary edges.
inline bool canTraceRegisterSetups(const LocalRegisterEffect &Effect) {
  return !Effect.Incomplete && !Effect.BodyUnknown && !Effect.UnknownObservers;
}

/// For each direct call, report the families redefined in full since the
/// preceding call on every path. Count only writes in the calling block
/// when the runtime could enter it independently.
void visitWholeRegisterSetups(
    const LocalRegisterEffect &Effect,
    llvm::function_ref<void(const RegisterStep &, GPRFamilyMask)> Visit);

/// Tells \p Visit each step of \p Blocks some way from their entry reaches,
/// with the origins of the registers \p Families before it.  \p Changes gives
/// the families a call may change.
void visitArgumentOrigins(
    const std::vector<RegisterBlock> &Blocks, llvm::ArrayRef<unsigned> Families,
    llvm::function_ref<GPRFamilyMask(const RegisterStep &)> Changes,
    llvm::function_ref<void(const RegisterStep &, const ArgumentOrigins &)>
        Visit);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_ARGUMENTREGISTERORIGINS_H
