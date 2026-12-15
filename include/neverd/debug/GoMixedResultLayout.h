//===- GoMixedResultLayout.h - Go register and stack results --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Go ABIInternal signatures: results in registers alone, and scalar register
/// values with a stack result.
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

/// The results a Go ABIInternal function returns, each in registers: the
/// byte width of each in Go's integer bank (RAX, RBX, RCX, ...) and in its
/// floating bank (X0, X1, ...), in order.
struct GoRegisterResults {
  std::vector<uint16_t> Integer;
  std::vector<uint16_t> Floating;
};

} // namespace neverd

#endif // NEVERD_DEBUG_GOMIXEDRESULTLAYOUT_H
