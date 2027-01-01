//===- ELFIndexedData.h - Bounds of linked ELF data reads ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_ELFINDEXEDDATA_H
#define NEVERD_LOADER_ELF_ELFINDEXEDDATA_H

#include "neverd/Common.h"

#include <mutex>
#include <optional>
#include <vector>

namespace neverd {
struct BinaryImage;

/// Layout facts for one analysis of an unchanged image. Parallel converters
/// share the symbol boundaries, built on the first qualifying access.
class ELFIndexedData {
public:
  explicit ELFIndexedData(const BinaryImage &Image) : Image(Image) {}

  /// Identify the storage of a runtime load whose whole extent fits one
  /// read-only mapping and crosses no known data object boundary.
  std::optional<va_t> readOnlyOwner(va_t Address, uint64_t Size) const;

  /// A linked table and its preceding bytes share one file-backed data
  /// section. Only the table may contain fixups. This establishes storage
  /// for a runtime read, not immutable contents or a larger symbol.
  bool hasTablePrefix(va_t Begin, va_t Table, uint64_t Size) const;

  /// An anchor can name a different object in the same data section.
  /// Validate the actual access, including possible zero-filled storage.
  /// An unlinked object must identify that section via the relocation.
  std::optional<va_t> sectionAnchorOwner(va_t Anchor, va_t Address,
                                         uint64_t Size, va_t OwnerVA) const;

  struct DataTarget {
    va_t Address;
    va_t Owner;
  };

  /// Initial bits of an unrelocated word used to access Size bytes.
  /// The word remains mutable. Use this target only on a runtime match.
  std::optional<DataTarget> initialDataTarget(va_t Slot, uint64_t Size,
                                              va_t OwnerVA) const;

  struct Array {
    va_t Base;
    uint64_t Stride;
    va_t Owner;
  };

  /// Prove that every reachable signed 32-bit offset from Table names
  /// the corresponding element of one complete data object.
  std::optional<Array> relativeArray(va_t Table, uint64_t Count,
                                     va_t OwnerVA) const;

private:
  bool crossesObjectBoundary(va_t Address, uint64_t Size) const;

  const BinaryImage &Image;
  mutable std::once_flag Init;
  mutable std::vector<va_t> Boundaries;
};
} // namespace neverd

#endif // NEVERD_LOADER_ELF_ELFINDEXEDDATA_H
