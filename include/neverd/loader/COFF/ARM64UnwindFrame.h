//===- ARM64UnwindFrame.h - Fixed Windows ARM64 frames ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_ARM64UNWINDFRAME_H
#define NEVERD_LOADER_COFF_ARM64UNWINDFRAME_H

#include "neverd/loader/ExceptionFunction.h"

#include <cstdint>
#include <optional>

namespace neverd::coff_loader {

/// Positive distances below the incoming SP. A fixed allocation need not
/// have a frame pointer, but an ARM64 C++ funclet needs its parent's X29.
struct ARM64UnwindFrame {
  uint64_t StackBytes = 0;
  std::optional<uint64_t> FramePointerBytes;
};

/// The frame after the prologue, if the unwind program fixes its size.
std::optional<ARM64UnwindFrame>
decodeARM64UnwindFrame(const ExceptionFunction &EH);

} // namespace neverd::coff_loader

#endif // NEVERD_LOADER_COFF_ARM64UNWINDFRAME_H
