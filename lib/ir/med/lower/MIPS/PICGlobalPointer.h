//===- PICGlobalPointer.h - MIPS PIC entry GP projection --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_LOWER_MIPS_PICGLOBALPOINTER_H
#define NEVERD_IR_MED_LOWER_MIPS_PICGLOBALPOINTER_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MIPS/MIPSReturnTargets.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>

namespace neverd {

struct BinaryImage;
struct FloatingCallArguments;

/// Bind the completed entry-relative GP calculation in a linked PIC function.
/// Report the slot of a captured call target only after all paths agree.
/// OriginalSignature excludes overrides and local definitions.
std::optional<LowFunc> projectMIPSPICGlobalPointer(
    const LowFunc &Function, const BinaryImage &Image,
    llvm::function_ref<bool(va_t)> StaticSlot,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature,
    llvm::function_ref<void(int, size_t, va_t)> RecordCall);

/// Classify a pointer result at its original slot or stub. Local definitions
/// and explicit overrides do not inherit the imported routine's promise.
std::optional<MIPSImportedPointer::Kind>
mipsImportedPointerOrigin(const BinaryImage &Image, va_t Entry, va_t Target,
                          const FloatingCallArguments &Signature,
                          const std::map<va_t, va_t> *Sources,
                          const std::set<va_t> *Overrides);

/// GPR prefixes read by captured n32 or n64 PIC calls with fixed integer
/// arguments. OriginalSignature excludes local definitions and overrides.
llvm::DenseMap<const LowOp *, unsigned> mipsImportedGPRCounts(
    const LowFunc &Low, const BinaryImage &Image,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature);

/// A temporary buffer argument of a call with its original GNU signature.
std::optional<MIPSImportedBuffer>
mipsImportedBuffer(const BinaryImage &Image, va_t Entry, va_t Target,
                   uint32_t CallSiteId, const FloatingCallArguments &Signature,
                   const std::map<va_t, va_t> *Sources,
                   const std::set<va_t> *Overrides);

} // namespace neverd

#endif // NEVERD_IR_MED_LOWER_MIPS_PICGLOBALPOINTER_H
