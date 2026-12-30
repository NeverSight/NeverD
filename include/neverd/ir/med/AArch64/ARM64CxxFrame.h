//===- ARM64CxxFrame.h - Frame at a Windows catch return -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Certify the fixed coordinates of a parent epilogue reached both by
/// ordinary control flow and directly by a Windows ARM64 C++ catch.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_AARCH64_ARM64CXXFRAME_H
#define NEVERD_IR_MED_AARCH64_ARM64CXXFRAME_H

#include "neverd/loader/COFF/ARM64UnwindFrame.h"

#include <optional>

namespace neverd {

struct BinaryImage;
struct LowFunc;

/// The only live registers at the shared result load are SP and X29.
/// Both are fixed distances below this invocation's incoming SP.
std::optional<coff_loader::ARM64UnwindFrame>
sharedARM64CxxFrame(const LowFunc &Low, const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_IR_MED_AARCH64_ARM64CXXFRAME_H
