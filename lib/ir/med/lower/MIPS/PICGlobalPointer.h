//===- PICGlobalPointer.h - MIPS PIC entry GP projection --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_LOWER_MIPS_PICGLOBALPOINTER_H
#define NEVERD_IR_MED_LOWER_MIPS_PICGLOBALPOINTER_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>
#include <optional>
#include <set>

namespace neverd {

struct BinaryImage;

/// Bind the completed entry-relative GP calculation in a linked PIC function.
/// Report the slot of a captured call target only after all paths agree.
std::optional<LowFunc> projectMIPSPICGlobalPointer(
    const LowFunc &Function, const BinaryImage &Image,
    llvm::function_ref<bool(va_t)> StaticSlot,
    llvm::function_ref<void(int, size_t, va_t)> RecordCall);

/// Whether the original slot or stub named by the call at \p Target
/// binds a routine returning its first argument. Local definitions and
/// explicit overrides do not inherit the imported routine's promise.
bool returnsMIPSImportedDestination(const BinaryImage &Image, va_t Entry,
                                    va_t Target,
                                    const std::map<va_t, va_t> *Sources,
                                    const std::set<va_t> *Overrides);

} // namespace neverd

#endif // NEVERD_IR_MED_LOWER_MIPS_PICGLOBALPOINTER_H
