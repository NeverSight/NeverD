//===- FastRegisters.h - Register cells of the fast route -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast route divides a target's register file into cells, the
/// units whose values it follows, and which cells the calling convention
/// gives a role. The layout and the convention come from the target's
/// register information; each architecture states its cell ranges in its
/// own file.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTREGISTERS_H
#define NEVERD_LIB_FAST_FASTREGISTERS_H

#include "neverd/Common.h"

#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <vector>

namespace neverd {

struct BinaryImage;
struct TargetRegInfo;

namespace fast {

/// A run of the register file cut into cells of one width.
struct CellRange {
  uint64_t Begin = 0;
  uint64_t End = 0;
  uint32_t FirstCell = 0;
  uint8_t CellBytes = 0;
};

struct RegisterModel {
  const TargetRegInfo *Target = nullptr;
  BinaryFormat Convention = BinaryFormat::Unknown;
  /// The register file's cells, in ascending ranges.
  llvm::SmallVector<CellRange, 4> Ranges;
  uint32_t CellCount = 0;

  /// Bytes of an address: of the stack pointer and of what a jump goes to.
  unsigned AddressBytes = 8;
  uint32_t StackPointer = 0;
  /// The cell the convention keeps a frame address in, or UINT32_MAX.
  uint32_t FramePointer = UINT32_MAX;
  /// The cell a call leaves its return address in, or UINT32_MAX where a
  /// call puts it on the stack, at the stack pointer the callee starts
  /// with.
  uint32_t LinkRegister = UINT32_MAX;
  /// Cells that carry integer and floating arguments, in order.
  llvm::SmallVector<uint32_t, 8> IntegerArguments;
  llvm::SmallVector<uint32_t, 8> FloatArguments;
  /// Cells that carry a result: the integer one, its second half and the
  /// floating one. UINT32_MAX where the convention has none.
  uint32_t IntegerResult = UINT32_MAX;
  uint32_t IntegerResultHigh = UINT32_MAX;
  uint32_t FloatResult = UINT32_MAX;
  /// A run of the register file the route does not follow, with what it
  /// holds; empty when it follows all of it. On x86-64 the x87 register
  /// stack: the lifter numbers its registers in the order instructions are
  /// lifted, which is not the order they run in.
  uint64_t UnfollowedBegin = 0;
  uint64_t UnfollowedEnd = 0;
  const char *Unfollowed = "";
  /// The value the image's functions guard their frames with, when it has
  /// one: the memory address space and the address in it that hold the
  /// value, and the routine a function calls when the copy in its frame
  /// was overwritten.
  uint8_t ProtectorSpace = 0;
  uint64_t ProtectorAddress = 0;
  const char *ProtectorFailure = nullptr;
  /// By cell: whether a call leaves it as it was, and whether it holds a
  /// truth value, as a flag does.
  std::vector<uint8_t> CallPreserved;
  std::vector<uint8_t> TruthValued;

  /// The cell holding register-file byte \p Offset and the byte's place in
  /// the cell; false when the register file has no such byte.
  bool locate(uint64_t Offset, uint32_t &Cell, unsigned &Within) const {
    for (const CellRange &Range : Ranges)
      if (Offset < Range.End) {
        if (Offset < Range.Begin)
          return false;
        const uint64_t Distance = Offset - Range.Begin;
        Cell =
            Range.FirstCell + static_cast<uint32_t>(Distance / Range.CellBytes);
        Within = static_cast<unsigned>(Distance % Range.CellBytes);
        return true;
      }
    return false;
  }

  unsigned cellBytes(uint32_t Cell) const {
    for (const CellRange &Range : Ranges)
      if (Cell < Range.FirstCell + (Range.End - Range.Begin) / Range.CellBytes)
        return Range.CellBytes;
    return 0;
  }

  /// The register-file offset of the first byte of \p Cell.
  uint64_t cellOffset(uint32_t Cell) const {
    for (const CellRange &Range : Ranges)
      if (Cell < Range.FirstCell + (Range.End - Range.Begin) / Range.CellBytes)
        return Range.Begin + uint64_t(Cell - Range.FirstCell) * Range.CellBytes;
    return 0;
  }

  /// Fills the roles from Target and Convention once Ranges is set.
  void bindConvention();
};

/// The cells of an x86-64 image's register file.
RegisterModel x86RegisterModel(const BinaryImage &Image);

/// The register model of \p Image, for an architecture and format
/// fastDecompileRefusal() accepts.
RegisterModel registerModel(const BinaryImage &Image);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTREGISTERS_H
