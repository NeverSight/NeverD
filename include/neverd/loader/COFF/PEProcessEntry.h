//===- PEProcessEntry.h - Initial PE32 data bytes -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read ordinary data at the initial entry of a Windows executable.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_PEPROCESSENTRY_H
#define NEVERD_LOADER_COFF_PEPROCESSENTRY_H

#include "neverd/Common.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
struct BinaryImage;

namespace coff_loader {
/// Scoped to one unchanged loaded image. The PE loader and its supported
/// initialization writes have completed. A caller propagating these bytes to
/// a later instruction must account for the intervening program execution.
class PE32ProcessEntryData {
  const BinaryImage *Image;
  /// Sorted, disjoint RVA ranges touched by the loader.
  std::vector<std::pair<va_t, va_t>> Writes;
  explicit PE32ProcessEntryData(const BinaryImage &Image) : Image(&Image) {}

public:
  static std::optional<PE32ProcessEntryData> open(const BinaryImage &Image,
                                                  size_t &Work, size_t Limit);
  std::optional<std::vector<uint8_t>> read(va_t Address, uint32_t Size,
                                           size_t &Work, size_t Limit) const;
};
} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_PEPROCESSENTRY_H
