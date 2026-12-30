//===- ThumbCxxFrame.h - Microsoft Thumb catch continuations ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The Thumb source ABI returns a tagged continuation in R0. Keep the
/// original transfer through LR or the saved PC in the machine view.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_THUMBCXXFRAME_H
#define NEVERD_IR_LOW_THUMBCXXFRAME_H

#include "neverd/ir/low/LowIR.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace neverd {
struct BinaryImage;

/// Return the instruction address only when a single uninterrupted R0
/// definition agrees with the relocation and the return instruction.
std::optional<va_t> thumbCatchTarget(const BinaryImage &Image, const LowFunc &F,
                                     const LowBlock &Exit, size_t &Remaining);

/// A parent owns all three kinds of entry. The dispatcher passes its
/// incoming SP to a catch and the value of R7 to a cleanup, both in R1.
struct ThumbCxxFrame {
  enum class Role { Parent, Catch, Cleanup };
  Role Kind;
  uint32_t StackBytes;
  bool Guarded;
};

/// Only a complete source group can publish a callback base. In particular,
/// every returning path needs its exact inverse entry in a lifted owner.
std::map<va_t, ThumbCxxFrame>
thumbCxxFrames(const BinaryImage &Image, const std::vector<LowFunc> &Functions);

/// Apply to a private source copy, after any cookie operation was expanded.
void projectThumbCxxFrame(LowFunc &F, const ThumbCxxFrame &Frame);

} // namespace neverd

#endif // NEVERD_IR_LOW_THUMBCXXFRAME_H
