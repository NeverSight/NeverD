//===- ReadOnlyImageScalar.h - Scalar C constants from image bytes -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Both C writers may replace a load with an integer only when the bytes
/// remain scalar after relocation. Each writer checks its own storage views.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_READONLYIMAGESCALAR_H
#define NEVERD_LIB_BACKEND_C_READONLYIMAGESCALAR_H

#include "neverd/ArchSupport.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"

#include <cstdint>
#include <optional>

namespace neverd {

inline std::optional<uint64_t>
foldReadOnlyImageScalar(const BinaryImage &Image, Arch Target, va_t Addr,
                        uint16_t Size,
                        const RelocationProvenanceIndex *Relocations) {
  if ((Size != 1 && Size != 2 && Size != 4 && Size != 8) ||
      Size > InvalidVA - Addr)
    return std::nullopt;
  const Segment *Seg = Image.getSegmentFor(Addr);
  if (!Seg || Seg->isWritable() ||
      !Image.readOnlyAfterRelocations(Addr, Size) ||
      overlapsRuntimeCallablePointerSlot(Image, Addr, Size, Relocations) ||
      Image.hasMachOAuthenticatedPointerIn(Addr, Size))
    return std::nullopt;
  // A partial read can overlap a relocation beginning before the read.
  const uint32_t PointerBytes = Image.getPointerSize();
  const va_t Reach = (PointerBytes ? PointerBytes : sizeof(va_t)) - 1;
  if (hasRelocationProvenanceIn(Image, Addr >= Reach ? Addr - Reach : 0,
                                Addr + Size, Relocations))
    return std::nullopt;
  const uint8_t *Bytes = Image.readVA(Addr, Size);
  if (!Bytes)
    return std::nullopt;
  const bool Little =
      archLittleEndian(Image.Arch == Arch::Unknown ? Target : Image.Arch);
  switch (Size) {
  case 1:
    return Bytes[0];
  case 2:
    return readTargetEndian<uint16_t>(Bytes, Little);
  case 4:
    return readTargetEndian<uint32_t>(Bytes, Little);
  case 8:
    return readTargetEndian<uint64_t>(Bytes, Little);
  default:
    return std::nullopt;
  }
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_READONLYIMAGESCALAR_H
