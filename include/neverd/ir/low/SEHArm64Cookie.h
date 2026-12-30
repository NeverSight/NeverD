//===- SEHArm64Cookie.h - ARM64 stack cookie projection ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Restore caller-owned cookie storage for source analysis.

#ifndef NEVERD_IR_LOW_SEHARM64COOKIE_H
#define NEVERD_IR_LOW_SEHARM64COOKIE_H

#include "neverd/ir/low/LowIR.h"

#include <optional>

namespace neverd {

struct BinaryImage;

namespace seh_local_unwind {

/// True only for an intact Windows ARM64 failure routine which sets W0
/// to FAST_FAIL_STACK_COOKIE_CHECK_FAILURE immediately before the BRK.
bool isArm64CookieFailure(const BinaryImage &Image, va_t Entry);

/// For an FH3 parent whose stack check and X19 local base are both proved,
/// the positive distance from incoming SP to X19 used by its destructors.
std::optional<uint32_t> arm64CxxGuardFrame(const BinaryImage &Image,
                                           const LowFunc &Function);

/// Return a source-only copy when a complete helper pair and all normal
/// returns agree with the unwind record. Keep the original for unwind proofs.
std::optional<LowFunc> projectArm64StackCookie(const BinaryImage &Image,
                                               const LowFunc &Function);

} // namespace seh_local_unwind
} // namespace neverd

#endif
