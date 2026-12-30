//===- SEHArm32Cookie.h - Thumb stack cookie projection ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Restore caller-owned stack storage and the checks in Windows Thumb code.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_SEHARM32COOKIE_H
#define NEVERD_IR_LOW_SEHARM32COOKIE_H

#include "neverd/ir/low/LowIR.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct BinaryImage;

namespace seh_local_unwind {

/// True only for an intact Windows Thumb failure procedure which supplies
/// FAST_FAIL_STACK_COOKIE_CHECK_FAILURE in R0 before the terminal UDF.
bool isArm32CookieFailure(const BinaryImage &Image, va_t Entry);

/// The two helper calls that compute a cookie from SP, and the only path
/// that passes the decoded word to the verifier. A standalone verification
/// call provides no evidence about a slot in the caller.
struct Arm32CookieSites {
  va_t Save;
  va_t Check;
  va_t Global;
  va_t Mismatch;
  va_t Verifier;
  int32_t Offset;
};

std::optional<Arm32CookieSites> arm32CookieSites(const BinaryImage &Image,
                                                 const LowFunc &Function);

/// Project the proven cookie pair or a direct call to its verifier for
/// source analysis. Retain the original BLs for physical unwind proofs.
std::optional<LowFunc> projectArm32StackCookie(const BinaryImage &Image,
                                               const LowFunc &Function);

} // namespace seh_local_unwind
} // namespace neverd

#endif
