//===- UnsignedGuard.h - AArch64 guard proofs ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_AARCH64_UNSIGNEDGUARD_H
#define NEVERD_LIB_IR_LOW_AARCH64_UNSIGNEDGUARD_H

#include "KernelCallDomain.h"

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd {
class ExecutableCodeOwnerIndex;

namespace aarch64 {

/// A stackless kernel routine can keep its link in a nonvolatile GPR
/// across calls. Return the PC of its proved RET Xn, not an ordinary BR.
std::optional<va_t> savedLinkReturn(const BinaryImage &Img, const LowFunc &Func,
                                    CallerLift Lift,
                                    const ExecutableCodeOwnerIndex *Owners,
                                    llvm::function_ref<bool(va_t)> IsRoot,
                                    size_t &Work);

/// Check physical alternatives in a register-masked dispatch, including
/// data replacements that do not contribute a separate CFG edge.
bool stableMaskedDispatch(
    const BinaryImage &Img, va_t Begin, va_t Load, va_t Branch, NdVar Index,
    std::pair<va_t, va_t> Coverage,
    llvm::function_ref<llvm::ArrayRef<LowOp>(va_t)> Previous,
    llvm::function_ref<llvm::ArrayRef<std::pair<va_t, va_t>>(va_t)> Incoming,
    size_t &Work);

/// Return the only successor if the direct unsigned guard is constant on every
/// incoming path. Unknown register contents and independent roots are live.
std::optional<va_t> provenGuardSuccessor(const BinaryImage &Img,
                                         const LowFunc &Func,
                                         const LowBlock &Block, CallerLift Lift,
                                         const ExecutableCodeOwnerIndex *Owners,
                                         llvm::function_ref<bool(va_t)> IsRoot,
                                         size_t &Work);

/// Return a contiguous unsigned argument domain only after closing every
/// direct invocation of a private dispatch. Never pad out a sparse mask.
std::optional<uint32_t> kernelTablePrefix(const BinaryImage &Img, va_t Entry,
                                          KernelTableUse Table, NdVar Argument,
                                          CallerLift Lift,
                                          llvm::function_ref<bool(va_t)> IsRoot,
                                          size_t &Work);

/// The conditional instruction and the only successor admitted by all
/// direct invocations of a private kernel entry.
std::optional<std::pair<va_t, va_t>>
provenKernelCallGuard(const BinaryImage &Img, const LowFunc &Func,
                      CallerLift Lift, llvm::function_ref<bool(va_t)> IsRoot,
                      size_t &Work);

} // namespace aarch64
} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_AARCH64_UNSIGNEDGUARD_H
