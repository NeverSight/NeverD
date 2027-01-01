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

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <utility>

namespace neverd {
struct BinaryImage;

namespace aarch64 {

using CallerLift = llvm::function_ref<LowFunc(va_t)>;

/// Offset of B.cond in [BTI C;] CMP; B.cond. The entire prefix must be
/// protected against alternate entries, not just the compare instruction.
unsigned kernelGuardOffset(const BinaryImage &Img, va_t Entry);

/// An unguarded relative dispatch uses the address of its own ADR as a
/// numeric base. Its entire prefix, through BR, must have a single entry.
struct KernelTableUse {
  va_t Anchor;
  va_t Branch;
};

/// A caller CFG only sees transfers from its own entry. Record the slice
/// used by the argument proof so one reference pass can exclude other
/// entries, while retaining the exact local loop edges we followed.
struct KernelCallerInputs {
  const BinaryImage &Img;
  KernelTableUse Table;
  llvm::SmallDenseSet<va_t, 32> Sites{};
  llvm::SmallDenseSet<std::pair<va_t, va_t>, 8> LocalEdges{};

  bool closed() const;
};

/// Visit every proved call site once, grouped by caller. A conditional
/// transfer at another private entry may forward an unchanged argument;
/// in that case include all its callers as a conservative superset.
/// Results of Visit are usable only if the whole query succeeds.
bool visitKernelCalls(
    const BinaryImage &Img, va_t Entry, CallerLift Lift,
    llvm::function_ref<bool(const LowFunc &, const LowBlock &, unsigned)> Visit,
    const KernelTableUse *Table = nullptr);

} // namespace aarch64
} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_AARCH64_KERNELCALLDOMAIN_H
