//===- SourceFrameStorage.h - Private frame storage in C -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A fixed frame's local storage, distinct from the physical frame that
/// holds the caller's registers and accommodates calls made by this body.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_SOURCEFRAMESTORAGE_H
#define NEVERD_IR_SOURCEFRAMESTORAGE_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>

namespace neverd {
struct MedFunc;

/// Distances below entry SP. Keep one object beginning at SP - Depth.
/// A nonzero Saved bounds it above at SP - Saved; otherwise keep the
/// entire upper margin, including any incoming stack homes.
struct SourceFrameStorage {
  uint64_t Depth;
  uint64_t Saved;
};

/// Only a storage choice for the C projections. Neither the original frame
/// coordinates nor the liveness of any load, store or argument changes.
std::optional<SourceFrameStorage>
sourceFrameStorage(const MedFunc &Func, Arch Architecture, BinaryFormat Format);

} // namespace neverd

#endif // NEVERD_IR_SOURCEFRAMESTORAGE_H
