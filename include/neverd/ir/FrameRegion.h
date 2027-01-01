//===- FrameRegion.h - Frame bytes that hold objects ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The runs of a function's frame that hold objects of the program, which both
/// C views lay their storage out by.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_FRAMEREGION_H
#define NEVERD_IR_FRAMEREGION_H

#include "neverd/ir/NdOps.h"

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

/// A run of frame bytes that hold objects of the program, as displacements
/// from the stack pointer the function was entered with.  No object lies in
/// two of them, and every address the function forms lies in one or is the
/// first past it, but for one it only compares or mixes into a number.  On the
/// border of two it is an address of the second: none of the first goes on.
struct FrameRegion {
  int64_t Begin = 0;
  int64_t End = 0;
  /// When a callee can observe an address, keep its displacement modulo
  /// the entry ABI's guaranteed stack alignment, even for a single byte.
  /// Zero means that no borrow imposes this constraint.
  uint64_t BorrowAlignment = 0;

  bool operator==(const FrameRegion &) const = default;
};

/// What a function's frame holds.
struct FrameObjects {
  /// In address order.
  std::vector<FrameRegion> Regions;
  /// Whether a call can return again, as setjmp does. What the function then
  /// finds in its frame is what it stored since the first return, which only
  /// memory keeps.
  bool ReturnsAgain = false;
  /// Whether a run-time value moves an address of the frame, which may start
  /// outside the object it leads to. One region holds all it can reach.
  bool Indexed = false;
  /// Whether a number the function makes of a frame address may become an
  /// address again, here or where the function hands it on. Where a region
  /// holds the byte, the number is its address there.
  bool ByNumber = false;
};

/// Nothing where the frame has no fixed layout, or a run-time structure
/// describes it: the storage then keeps every byte where the original had it.
using FrameRegions = std::optional<FrameObjects>;

/// A region that a function's frame storage holds, and its place there.
struct FramePiece {
  FrameRegion Region;
  /// Which multiple the region keeps its distance from.
  uint64_t Alignment = 1;
  uint64_t Offset = 0;

  uint64_t size() const {
    return static_cast<uint64_t>(Region.End - Region.Begin);
  }
};

/// The alignment \p Region needs where it moves, when the entry stack pointer
/// lay \p EntryOffset bytes past an aligned address.  An object is no more
/// aligned than it is large, so unless the bits themselves are observable
/// an alignment matters only where an object that has it fits. \p AsStack
/// says whether the function relies on the stack's alignment there, or hands
/// on an address that has it.
uint64_t frameRegionAlignment(const FrameRegion &Region, uint64_t EntryOffset,
                              bool AsStack);

/// The alignment that keeps the lowest bits of a frame address where it moves,
/// for a mask that reads \p Bits of them or clears those, or a tag that fills
/// them.  The stack's alignment tells no others.
uint64_t frameBitsAlignment(uint64_t Bits);

/// The storage of a function's frame that leaves out the bytes that hold no
/// object.
struct FrameStorage {
  /// In the order they lie there.
  std::vector<FramePiece> Pieces;
  uint64_t Size = 0;
  uint64_t Alignment = 1;
  /// The place of the entry stack pointer, which may lie outside the storage,
  /// for an address that is only a number.
  int64_t EntryPlace = 0;

  /// The place of the byte at \p Displacement, or of the first past a region
  /// that ends there; none where no piece holds either.
  std::optional<uint64_t> offsetOf(int64_t Displacement) const;
};

/// Puts \p Pieces one behind another, each as aligned as the original had it
/// where the entry stack pointer lay \p EntryOffset bytes past an aligned
/// address, in the order that leaves the fewest bytes between them.  Where the
/// function forms an address that is only a number, \p NamesEntry, the storage
/// also tells one activation from another, and keeps the number's low bits.
FrameStorage layOutFrameStorage(std::vector<FramePiece> Pieces,
                                uint64_t EntryOffset, bool NamesEntry);

/// The name both C views give the frame bytes at \p Displacement where the
/// program's own is not known.
std::string frameSlotName(int64_t Displacement);

/// Whether \p Name has the form frameSlotName() gives the names of places.
bool isFrameSlotName(llvm::StringRef Name);

/// Whether \p Op only compares its inputs, or mixes them into a number that
/// leads to no frame byte: the stack cookie's XOR, a hash, the flags of an
/// adjustment of the stack pointer.
inline bool readsFrameNumber(NdOp Op) {
  switch (Op) {
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_REM:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::POPCOUNT:
    return true;
  default:
    return false;
  }
}

} // namespace neverd

#endif // NEVERD_IR_FRAMEREGION_H
