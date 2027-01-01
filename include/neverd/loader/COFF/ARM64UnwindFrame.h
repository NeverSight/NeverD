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

namespace neverd {
struct BinaryImage;
namespace coff_loader {

/// Positive distances below the incoming SP. A fixed allocation need not
/// have a frame pointer, but an ARM64 C++ funclet needs its parent's X29.
struct ARM64UnwindFrame {
  uint64_t StackBytes = 0;
  std::optional<uint64_t> FramePointerBytes;
};

/// The frame after the prologue, if the unwind program fixes its size.
std::optional<ARM64UnwindFrame>
decodeARM64UnwindFrame(const ExceptionFunction &EH);

/// A single ARM64 epilogue that restores LR and a nonvolatile register pair
/// before a branch through a register. Both distances are below incoming SP.
struct ARM64LinkEpilog {
  va_t SavePair, RestoreLink, Branch;
  uint64_t StackBytes, LinkBytes;
};

/// Require matching, current pdata, xdata and instructions. This describes
/// the saves and restores only. The caller must check all intervening uses
/// of the stack and the actual word reaching the restore.
std::optional<ARM64LinkEpilog> arm64LinkEpilog(const BinaryImage &Image,
                                               const ExceptionFunction &F);

} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_ARM64UNWINDFRAME_H
