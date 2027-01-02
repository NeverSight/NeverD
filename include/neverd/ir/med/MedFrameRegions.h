//===- MedFrameRegions.h - Frame bytes that hold objects --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A machine frame holds more than the function's objects: the arguments a
/// call passes on the stack and the home slots it leaves its callee, the
/// registers the function saves, and the return address.  C allocates its own
/// of each, so storage that spans the original's as well doubles them.  Both C
/// views lay their frame storage out by the regions found here.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDFRAMEREGIONS_H
#define NEVERD_IR_MED_MEDFRAMEREGIONS_H

#include "neverd/Common.h"
#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/med/MedProbingLoads.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd {

struct BinaryImage;
enum class FrameBorrow : uint8_t;
struct LowBlock;
struct MedFunc;

/// Leaves out the stores that put an argument on the stack for a call that
/// passes it, where nothing else reads the word (MedOp::PrologueSave), and
/// finds the regions of \p Func's frame. \p Original is its code as lifted, if
/// known: an optimized body no longer shows all its prologue does.
/// \p CallbackReads tells what the image's filters and handlers read of their
/// parents' (callbackFrameReads). \p Borrows tells what other bodies can
/// observe through pointers into this frame (collectFrameBorrows). A target
/// in \p UserPrototypes does not inherit an import's byte-count contract.
FrameRegions
settleFrameRegions(MedFunc &Func, llvm::ArrayRef<LowBlock> Original,
                   const BinaryImage &Image,
                   const std::map<va_t, FrameByteRuns> &CallbackReads,
                   llvm::ArrayRef<FrameBorrow> Borrows = {},
                   const std::set<va_t> &UserPrototypes = {});

/// A presentation fact about a single settled region. Its first scalar
/// has only direct accesses. The address handed out at Offset and every
/// derived access stay independent of the preceding bytes. Keep the
/// entire suffix, not just as many bytes as one callee writes.
struct SourceFrameSuffix {
  int64_t Bytes;
  int64_t ScalarBytes;
  int64_t Offset;
  /// Minimum proved for the projected array, in bytes. Zero keeps the
  /// original record's alignment even when its scalar can be separated.
  unsigned Alignment = 0;
};

/// Read-only evidence for keeping a whole object in place. The minimum
/// covers every fixed access, not the number of bytes copied. ElementBytes
/// is nonzero only for uniform word accesses to an address-only byte run.
/// This never authorizes a split.
struct SourceFrameAlignment {
  int64_t Bytes;
  unsigned Alignment;
  unsigned ElementBytes;
};

/// One proven start in a single settled record, in ascending byte order.
/// A wide view is an interior address of the preceding wide storage, not
/// permission to shorten the latter at this offset.
struct SourceFrameObject {
  enum class Kind {
    Handle,
    UnicodeString,
    WideBuffer,
    WideView,
    PointerOutput,
    ByteOutput,
    LinuxX64Stat,
    Word
  };
  Kind Type;
  int64_t Offset;
  /// When the partition ends at an independently proved saved stack guard,
  /// its signed entry-SP offset. Not part of the record's byte count.
  std::optional<int64_t> FollowingGuard = std::nullopt;
};

/// The same walk can separately prove independent address-taken words.
/// When requested, emit starts only if every use and every transport fits.
/// Neither an alignment nor a single observed width permits a partition.
std::optional<SourceFrameAlignment>
sourceFrameAlignment(const MedFunc &Func, const BinaryImage &Image,
                     llvm::function_ref<const MedFunc *(va_t)> Lookup,
                     std::vector<SourceFrameObject> *Words = nullptr);

/// A partition for the reading view only. Empty means no separation proof.
std::vector<SourceFrameObject>
sourceFrameObjects(const MedFunc &Func, const BinaryImage &Image,
                   const std::set<va_t> &UserPrototypes = {});

/// Ranges (record offset -> byte count) written by consecutive, ordinary
/// scalar zero stores before LLVM optimization. Not proof of a rendered
/// fill: the reading view also needs an exact intrinsic source span.
std::map<uint64_t, uint64_t> sourceFrameZeroRuns(const MedFunc &Func,
                                                 const BinaryImage &Image,
                                                 uint64_t RecordBytes);

/// Whether a leaf's ordinary indexed accesses must be emitted as byte copies
/// so that its C does not impose an extra alignment on a borrowed buffer.
bool sourceBufferByteCopies(const MedFunc &Func, const BinaryImage &Image);

/// Read-only. Lookup supplies complete, current direct callee bodies, never
/// declarations. Absence of proof leaves the common backing storage intact.
std::optional<SourceFrameSuffix>
sourceFrameSuffix(const MedFunc &Func, const BinaryImage &Image,
                  llvm::function_ref<const MedFunc *(va_t)> Lookup);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDFRAMEREGIONS_H
