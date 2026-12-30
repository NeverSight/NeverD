//===- MIPSEntryRegisters.h - Native MIPS argument reads -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Register inputs of MIPS callees without a complete source signature.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MIPS_MIPSENTRYREGISTERS_H
#define NEVERD_IR_MED_MIPS_MIPSENTRYREGISTERS_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {

struct BinaryImage;
struct CalleeEntryRegisters;
struct FloatingCallArguments;
struct LowFunc;

/// Follow the original n32 or n64 argument registers until a full write,
/// preserving the distinction between an unobserved and an unknown input.
/// OriginalSignature supplies unmodified, non-local import declarations.
CalleeEntryRegisters mipsCalleeEntryRegisters(
    const BinaryImage &Image, const LowFunc &Low,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature =
        nullptr);

} // namespace neverd

#endif // NEVERD_IR_MED_MIPS_MIPSENTRYREGISTERS_H
