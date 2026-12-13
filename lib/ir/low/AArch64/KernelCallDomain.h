//===- KernelCallDomain.h - Private AArch64 call inputs ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file Collect direct invocations of a local, non-escaping kernel routine.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_AARCH64_KERNELCALLDOMAIN_H
#define NEVERD_LIB_IR_LOW_AARCH64_KERNELCALLDOMAIN_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {
struct BinaryImage;

namespace aarch64 {

using CallerLift = llvm::function_ref<LowFunc(va_t)>;

/// Visit every proved call site once, grouped by caller. A conditional
/// transfer at another private entry may forward an unchanged argument;
/// in that case include all its callers as a conservative superset.
/// Results of Visit are usable only if the whole query succeeds.
bool visitKernelCalls(
    const BinaryImage &Img, va_t Entry, CallerLift Lift,
    llvm::function_ref<bool(const LowFunc &, const LowBlock &, unsigned)>
        Visit);

} // namespace aarch64
} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_AARCH64_KERNELCALLDOMAIN_H
