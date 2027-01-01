//===- AArch64EntryMasks.h - Grouped AArch64 entry scans ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_AARCH64_AARCH64ENTRYMASKS_H
#define NEVERD_IR_LOW_AARCH64_AARCH64ENTRYMASKS_H

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace neverd::func_detect_detail {

/// One bit per little-endian instruction, in address order. Forward
/// excludes negative displacements. The caller still checks for zero,
/// address overflow, executable ownership, and embedded data.
struct AArch64EntryMasks {
  static constexpr size_t Words = std::numeric_limits<uint64_t>::digits;
  static constexpr size_t Capacity = 32;
  uint64_t Calls[Capacity], Forward[Capacity], Markers[Capacity];
};

/// Return the number of complete groups classified. A short tail and
/// targets without vector support use the detector's scalar scan.
size_t scanAArch64EntryMasks(llvm::ArrayRef<uint8_t> Bytes,
                             AArch64EntryMasks &Out);

} // namespace neverd::func_detect_detail

#endif
