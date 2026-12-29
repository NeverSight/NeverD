//===- AArch64WindowsLse.h - Windows interlocked retry ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Source control flow of Windows ARM64 interlocked helpers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_AARCH64WINDOWSLSE_H
#define NEVERD_IR_LOW_AARCH64WINDOWSLSE_H

#include "neverd/ir/low/LowIR.h"

#include <optional>

namespace neverd {

struct BinaryImage;

/// Return a copy with the dispatcher's return to the state load only when
/// its code, unwind information and language handler agree with the caller.
std::optional<LowFunc> projectWindowsArm64Lse(const BinaryImage &Image,
                                              const LowFunc &Function);

} // namespace neverd

#endif
