//===- LiteralPoolARM.cpp - Constants among AArch32 code ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ARM/LiteralPool.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"

#include <memory>
#include <optional>

namespace neverd {

namespace {

/// The bytes a relocation writes in linked code at most: a word, or in a PE
/// image both moves of an address.
constexpr va_t kFieldBytes = 4;
constexpr va_t kPEFieldBytes = 8;

} // namespace

void indexARMRelocations(BinaryImage &Img) {
  if (Img.Arch == Arch::ARM && !Img.IsRelocatable)
    Img.ARMRelocations = std::make_shared<const RelocationProvenanceIndex>(Img);
}

std::optional<uint64_t>
BinaryImage::readImmutableARMLiteral(va_t Addr, uint16_t Size) const {
  if (Arch != neverd::Arch::ARM ||
      (Size != 1 && Size != 2 && Size != 4 && Size != 8))
    return std::nullopt;
  const ARMCodeRegion *Region = armMappingRegionAt(Addr);
  const Segment *Seg = getSegmentFor(Addr);
  if ((Region ? Region->Kind != ARMCodeRegionKind::Data ||
                    Size > Region->End - Addr
              : IsRelocatable) ||
      !Seg || !Seg->isReadable() || !Seg->isExecutable() || Seg->isWritable())
    return std::nullopt;
  const uint8_t *Bytes = readVA(Addr, Size);
  if (!Bytes || Addr > InvalidVA - Size)
    return std::nullopt;
  if (isELF() && IsRelocatable && ObjectRelocationWriteBytes) {
    // An object's certified write footprint names every byte a relocation
    // writes, so a scalar outside it keeps its bytes even beside a fixup.
    if (!isUnrelocatedObjectField(Addr, Size))
      return std::nullopt;
  } else {
    // A field can begin before the scalar and end in it.
    const va_t Before = (isCOFF() ? kPEFieldBytes : kFieldBytes) - 1;
    if (hasRelocationProvenanceIn(*this, Addr > Before ? Addr - Before : 0,
                                  Addr + Size, ARMRelocations.get()))
      return std::nullopt;
  }
  uint64_t Value = 0;
  for (uint16_t I = 0; I < Size; ++I)
    Value |= static_cast<uint64_t>(Bytes[I]) << (8 * I);
  return Value;
}

} // namespace neverd
