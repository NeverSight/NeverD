//===- UnsignedGuard.h - AArch64 guard proofs ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_AARCH64_UNSIGNEDGUARD_H
#define NEVERD_LIB_IR_LOW_AARCH64_UNSIGNEDGUARD_H

#include "KernelCallDomain.h"

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <optional>
#include <utility>

namespace neverd::aarch64 {

/// Return the only successor if the direct unsigned guard is constant on every
/// incoming path. Unknown register contents and independent roots are live.
std::optional<va_t> provenGuardSuccessor(const LowFunc &Func,
                                         const LowBlock &Block,
                                         llvm::function_ref<bool(va_t)> IsRoot,
                                         size_t &Work);

/// The conditional instruction and the only successor admitted by all
/// direct invocations of a private kernel entry.
std::optional<std::pair<va_t, va_t>>
provenKernelCallGuard(const BinaryImage &Img, const LowFunc &Func,
                      CallerLift Lift, llvm::function_ref<bool(va_t)> IsRoot,
                      size_t &Work);

} // namespace neverd::aarch64

#endif // NEVERD_LIB_IR_LOW_AARCH64_UNSIGNEDGUARD_H
