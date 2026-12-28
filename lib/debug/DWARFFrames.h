//===- DWARFFrames.h - Frames as DWARF describes them ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Whether a DWARF location expression puts a variable into the frame of its
/// function, and where, and what .debug_frame says of that frame.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_DWARFFRAMES_H
#define NEVERD_LIB_DEBUG_DWARFFRAMES_H

#include "neverd/loader/FrameRegisters.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/DebugInfo/DWARF/LowLevel/DWARFExpression.h"

#include <cstdint>

namespace llvm::dwarf {
class FDE;
} // namespace llvm::dwarf

namespace neverd::dwarf_loader_detail {

struct FrameLocation {
  enum class Kind : uint8_t {
    /// In memory no one can tell the place of.
    Unknown,
    /// No object of the frame: in a register or in pieces, a value, at an
    /// address of its own, behind a pointer in memory, or nowhere.
    Outside,
    /// Offset bytes from what From names.
    Placed,
  };
  enum class Base : uint8_t {
    /// The function's DW_AT_frame_base.
    FrameBase,
    /// The canonical frame address.
    FrameAddress,
    /// What Register holds, which can be a pointer out of the frame.
    Register,
  };
  Kind Where = Kind::Unknown;
  Base From = Base::FrameBase;
  int64_t Offset = 0;
  uint64_t Register = 0;
};

/// Reads the whole of \p Expression.  \p IsFrameBase tells that it states a
/// function's frame base, for which naming a register means what it holds.
FrameLocation readFrameLocation(const llvm::DWARFExpression &Expression,
                                bool IsFrameBase = false);

/// The rules of \p FDE for the frame address, in the order of the code.  Empty
/// where one cannot be followed.
llvm::SmallVector<FrameAddressRule, 8>
frameAddressRules(const llvm::dwarf::FDE &FDE);

} // namespace neverd::dwarf_loader_detail

#endif // NEVERD_LIB_DEBUG_DWARFFRAMES_H
