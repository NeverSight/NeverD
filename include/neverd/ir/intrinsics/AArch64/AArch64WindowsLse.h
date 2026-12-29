//===- AArch64WindowsLse.h - Windows ARM64 LSE probe -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The exception-protected feature query inside the Windows ARM64 interlocked
/// dispatcher. Only the query belongs to the support routine. Loads, stores
/// and the back edge to the state check remain visible in the translated IR.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64WINDOWSLSE_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64WINDOWSLSE_H

namespace neverd {

inline constexpr char kAArch64WindowsLseAttribute[] =
    "neverd.windows.arm64.lse";
inline constexpr char kMalformedAArch64WindowsLse[] =
    "Windows ARM64 LSE query requires no operands and a single 32-bit result";

inline constexpr bool aarch64WindowsLseShapeIsValid(unsigned Operands,
                                                    unsigned ResultBytes,
                                                    unsigned ExtraResults) {
  return Operands == 0 && ResultBytes == 4 && ExtraResults == 0;
}

} // namespace neverd

#endif
