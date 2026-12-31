//===- CarryDispatch.h - AArch64 detached code slots -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_AARCH64_CARRYDISPATCH_H
#define NEVERD_LIB_IR_LOW_AARCH64_CARRYDISPATCH_H

#include "neverd/Common.h"

#include <optional>

namespace neverd {
struct BinaryImage;

namespace aarch64 {

/// A carry guard [Begin, Join) branches into [Detached, Anchor + 4).
/// The slots after BR are code, not an array of addresses. Only a path
/// through both the guard and the zero test proves the finite selector.
struct CarryDispatch {
  va_t Begin;
  va_t Join;
  va_t Detached;
  va_t Anchor;
  static constexpr unsigned Stride = 8;
};

std::optional<CarryDispatch> carryDispatch(const BinaryImage &Img, va_t Branch);

} // namespace aarch64
} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_AARCH64_CARRYDISPATCH_H
