//===- IndexedDispatch.h - Guarded A32 PC transfers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identify the cases selected by a contiguous A32 CMP and PC transfer.
/// The caller proves that control reaches the transfer through the compare.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARM_INDEXEDDISPATCH_H
#define NEVERD_LOADER_ARM_INDEXEDDISPATCH_H

#include "neverd/Common.h"

#include <cstddef>
#include <optional>
#include <vector>

struct cs_insn;

namespace neverd {

struct BinaryImage;

struct ARMIndexGuard {
  va_t Address;
  unsigned Register;
  unsigned Count;
};

/// Read the index and inclusive limit before the decoder reuses its buffer.
std::optional<ARMIndexGuard> armIndexGuard(const cs_insn &Compare);

/// All checked target addresses in selector order, or none. Branch slots
/// name instructions, address slots name the code they point to.
std::vector<va_t> armIndexedTargets(const BinaryImage &Img,
                                    const ARMIndexGuard &Guard,
                                    const cs_insn &Transfer);

} // namespace neverd

#endif // NEVERD_LOADER_ARM_INDEXEDDISPATCH_H
