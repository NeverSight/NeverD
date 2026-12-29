//===- LLVMPrivateFrameRegions.h - Frame storage by object ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The bytes of a lifted function's private frame that hold objects of the
/// program, recorded on the frame's allocation, and the pass that keeps no
/// others.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_ANALYSIS_LLVMPRIVATEFRAMEREGIONS_H
#define NEVERD_ANALYSIS_LLVMPRIVATEFRAMEREGIONS_H

#include "neverd/ir/FrameRegion.h"

#include "llvm/IR/PassManager.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace llvm {
class AllocaInst;
}

namespace neverd {

/// Records on \p Frame, which holds the whole original frame, what
/// \p Objects says of it.
void setFrameRegions(llvm::AllocaInst &Frame, const FrameObjects &Objects);

/// The original's place of each run of bytes that an allocation holds in
/// place of the whole frame.
struct FrameAllocationPieces {
  /// How far above the original frame's first byte the entry stack pointer
  /// lay.
  uint64_t EntryOffset = 0;
  /// Whether an address past the end of a piece goes somewhere. The first byte
  /// of the next piece can have the same one here.
  bool NamesEnds = false;
  std::vector<FramePiece> Pieces;
};

/// Records on \p Frame what it holds of the original frame.
void setFrameAllocationPieces(llvm::AllocaInst &Frame,
                              const FrameAllocationPieces &Placed);

/// What \p Frame holds of the original frame, where the pass left bytes out.
std::optional<FrameAllocationPieces>
getFrameAllocationPieces(const llvm::AllocaInst &Frame);

/// The place in the original frame of the one object \p Local holds, where the
/// pass made it.
std::optional<int64_t> getFrameAllocationSlot(const llvm::AllocaInst &Local);

/// Gives each object of a region that a lifted function hands no address of
/// an allocation of its own, which scalar replacement can take apart, and puts
/// the other regions one behind another into the frame.  A frame some use
/// reads by its layout, or an access of which reaches past a region, stays as
/// it is.
class SplitPrivateFramePass
    : public llvm::PassInfoMixin<SplitPrivateFramePass> {
public:
  llvm::PreservedAnalyses run(llvm::Function &F,
                              llvm::FunctionAnalysisManager &FAM);
};

} // namespace neverd

#endif // NEVERD_ANALYSIS_LLVMPRIVATEFRAMEREGIONS_H
