//===- SEHArmCookieDetail.h - Windows ARM stack checks -----------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The operations shared by the Windows Thumb and ARM64 cookie conventions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_SEHARMCOOKIEDETAIL_H
#define NEVERD_LIB_IR_LOW_SEHARMCOOKIEDETAIL_H

#include "neverd/ir/low/LowIR.h"

#include <cstdint>

namespace neverd::seh_local_unwind {

struct CookiePair {
  /// The two BLs in the owner. Open is absent for a call to the verifier
  /// with an already decoded value in the first argument register.
  va_t Open, End;
  /// The part of the helper reached on a mismatch and its direct callee.
  va_t FailureBegin, FailureEnd, OnMismatch;
  va_t Cookie;
  uint64_t Fresh;
};

/// Note the end of the last occupied temporary, reserving space for two
/// pointer-sized addresses and the condition above it.
bool reserveCookieTemps(const LowOp &Op, uint64_t &Fresh);

/// Apply a complete proof only to a source-analysis copy.
void expandCookiePair(LowFunc &F, const CookiePair &Pair, Arch A);

} // namespace neverd::seh_local_unwind

#endif // NEVERD_LIB_IR_LOW_SEHARMCOOKIEDETAIL_H
