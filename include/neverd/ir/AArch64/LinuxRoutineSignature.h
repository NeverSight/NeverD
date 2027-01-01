//===- LinuxRoutineSignature.h - arm64 kernel source ABI -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Fixed source signatures for independently identified arm64 Linux routines.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_AARCH64_LINUXROUTINESIGNATURE_H
#define NEVERD_IR_AARCH64_LINUXROUTINESIGNATURE_H

#include "neverd/Common.h"
#include "neverd/ir/SourceTypeHint.h"

#include <optional>

namespace neverd {
struct BinaryImage;
enum class AArch64LinuxRoutineABI;

/// A wrapper depends on its table and possibly a separate CFI slot.
bool linuxKernelSignatureIsCurrent(const BinaryImage &Image, va_t Entry,
                                   AArch64LinuxRoutineABI ABI);

/// Return an AAPCS64 declaration with checked argument and result carriers.
/// Version selection belongs to the loader. Variadic and body-dependent
/// routines have no fixed declaration here.
std::optional<SourceFunctionTypeHint>
linuxKernelRoutineSignature(AArch64LinuxRoutineABI ABI);

/// Materialize only declarations needed for the requested source bodies
/// and their direct callees. Table references cannot survive byte patches.
std::optional<SourceFunctionTypeHint>
linuxKernelScalarSignature(const BinaryImage &Image, va_t Entry);
} // namespace neverd

#endif // NEVERD_IR_AARCH64_LINUXROUTINESIGNATURE_H
