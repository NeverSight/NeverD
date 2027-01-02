//===- ThumbTailFrame.h - Separate Thumb call frames ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_ARM_THUMBTAILFRAME_H
#define NEVERD_LIB_IR_LOW_ARM_THUMBTAILFRAME_H

#include "neverd/ir/low/LowIR.h"

#include <optional>

namespace neverd {
struct BinaryImage;

/// In a complete Thumb graph, find a direct jump from a fully restored
/// caller frame into a separate returning frame. Source analysis only.
std::optional<va_t> thumbRestoredTail(const BinaryImage &Img,
                                      const LowFunc &Func);
} // namespace neverd

#endif
