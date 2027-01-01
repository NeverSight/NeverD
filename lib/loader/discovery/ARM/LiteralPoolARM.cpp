//===- LiteralPoolARM.cpp - Constants among AArch32 code ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ARM/LiteralPool.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"

#include <memory>
#include <optional>

namespace neverd {

namespace {

/// The bytes a relocation writes in linked code at most: a word, or in a PE
/// image both moves of an address.
constexpr va_t kFieldBytes = 4;
constexpr va_t kPEFieldBytes = 8;

} // namespace

bool mayBeRelocatedARM(const BinaryImage &Img, va_t Addr, uint16_t Size) {
  const RelocationProvenanceIndex *Index = Img.ARMRelocations.get();
  const auto Behind = [Addr](va_t Bytes) {
    return Addr >= Bytes ? Addr - Bytes : 0;
  };
  if (hasRelocationProvenanceIn(Img, Behind(kFieldBytes - 1), Addr + Size,
                                Index))
    return true;
  if (!Img.isCOFF())
    return false;
  // A pool keeps numbers right behind the words that hold addresses. One of
  // these is no pair of moves.
  for (va_t At = Behind(kPEFieldBytes - 1); At != Behind(kFieldBytes - 1); ++At)
    if (hasRelocationProvenanceIn(Img, At, At + 1, Index) &&
        !readARMAddressLiteral(Img, At))
      return true;
  return false;
}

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
      !Seg || !Seg->isReadable() || !Seg->isExecutable() || Seg->isWritable() ||
      mayAccessDeviceMemory(Addr, Size))
    return std::nullopt;
  const uint8_t *Bytes = readVA(Addr, Size);
  if (!Bytes || Addr > InvalidVA - Size)
    return std::nullopt;
  if (isELF() && IsRelocatable && ObjectRelocationWriteBytes) {
    // An object's certified write footprint names every byte a relocation
    // writes, so a scalar outside it keeps its bytes even beside a fixup.
    if (!isUnrelocatedObjectField(Addr, Size))
      return std::nullopt;
  } else if (mayBeRelocatedARM(*this, Addr, Size)) {
    return std::nullopt;
  }
  uint64_t Value = 0;
  for (uint16_t I = 0; I < Size; ++I)
    Value |= static_cast<uint64_t>(Bytes[I]) << (8 * I);
  return Value;
}

std::optional<ARMAddressLiteral>
readARMAddressLiteral(const BinaryImage &Img, va_t Place,
                      const ExecutableCodeOwnerIndex *Owners) {
  if (Img.Arch != Arch::ARM)
    return std::nullopt;
  const Segment *Pool = Img.getSegmentFor(Place);
  if (!Pool || !Pool->isReadable() || Pool->isWritable() ||
      Img.mayAccessDeviceMemory(Place, sizeof(uint32_t)))
    return std::nullopt;
  // The loader takes a pool for code or for data, by what the file says of it.
  const auto Code = Img.CodeAddressRelocOperands.find(Place);
  const auto Data = Img.DataAddressRelocOperands.find(Place);
  const bool InCode = Code != Img.CodeAddressRelocOperands.end();
  const bool InData = Data != Img.DataAddressRelocOperands.end();
  ARMAddressLiteral Literal;
  Literal.IsCode = InCode || Img.CodePtrRelocSlots.count(Place);
  if (Literal.IsCode == (InData || Img.DataPtrRelocSlots.count(Place)))
    return std::nullopt;
  const uint8_t *Bytes = Img.readVA(Place, sizeof(uint32_t));
  if (!Bytes)
    return std::nullopt;
  Literal.Word = static_cast<uint32_t>(
      readPtr(Bytes, /*Is64=*/false, archLittleEndian(Img.Arch)));
  // Bit 0 is set in the address of a Thumb function and not in its owner's.
  const va_t Target =
      Literal.IsCode ? normalizeCodeAddress(Literal.Word, Img.Arch, Img.Mode)
                     : Literal.Word;
  if (InCode || InData) {
    const RelocatedAddressField &Field = InCode ? Code->second : Data->second;
    if (Field.TargetVA != Literal.Word || Field.Width != sizeof(uint32_t) ||
        Field.PCRelativeFromInstructionEnd)
      return std::nullopt;
    Literal.OwnerVA = Field.TargetOwnerVA;
  } else if (const auto Stated = Img.DataPtrRelocTargetOwners.find(Place);
             Stated != Img.DataPtrRelocTargetOwners.end()) {
    Literal.OwnerVA = Stated->second;
  } else {
    Literal.OwnerVA = Img.layoutAddressOwner(Target);
  }
  if (!Img.relocatedTargetBelongsToOwner(Target, Literal.OwnerVA, Owners))
    return std::nullopt;
  return Literal;
}

} // namespace neverd
