//===- FrameObjects.h - Objects of a hand-written frame --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tests that write a frame allocation themselves state its objects as the
/// pass that lays a frame out by object records them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_CORE_FRAMEOBJECTS_H
#define NEVERD_UNITTESTS_LIFT_CORE_FRAMEOBJECTS_H

#include "neverd/analysis/LLVMPrivateFrameRegions.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/IR/Instructions.h"

namespace neverd {

/// States that \p Frame, which holds the whole original frame with the entry
/// stack pointer \p EntryOffset bytes above its first, holds \p Objects and
/// idle bytes.
inline void stateFrameObjects(llvm::Value *Frame, uint64_t EntryOffset,
                              llvm::ArrayRef<FrameRegion> Objects) {
  FrameAllocationPieces Placed;
  Placed.EntryOffset = EntryOffset;
  for (const FrameRegion &Object : Objects)
    Placed.Pieces.push_back(
        {Object, /*Alignment=*/1,
         EntryOffset + static_cast<uint64_t>(Object.Begin)});
  setFrameAllocationPieces(*llvm::cast<llvm::AllocaInst>(Frame), Placed);
}

} // namespace neverd

#endif // NEVERD_UNITTESTS_LIFT_CORE_FRAMEOBJECTS_H
