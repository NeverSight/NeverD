//===- GoMixedResultLayout.h - Go register and stack results --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A Go ABIInternal signature with scalar register values and a stack result.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_GOMIXEDRESULTLAYOUT_H
#define NEVERD_DEBUG_GOMIXEDRESULTLAYOUT_H

#include <cstdint>
#include <vector>

namespace neverd {

struct GoMixedResultLayout {
  /// Byte width by ordinal in Go's integer input and result register banks.
  std::vector<uint16_t> RegisterInputs;
  std::vector<uint16_t> RegisterResults;
  /// Whether each register input has a pointer type in the declaration.
  std::vector<bool> PointerInputs;
  /// The aggregate in the caller's argument frame, and the entire frame
  /// including the register inputs' spill slots.
  uint32_t StackResultOffset = 0;
  uint32_t StackResultBytes = 0;
  uint32_t ArgumentFrameBytes = 0;
};

} // namespace neverd

#endif // NEVERD_DEBUG_GOMIXEDRESULTLAYOUT_H
