//===- FastImageBytes.cpp - Bytes an image never changes ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the bytes of an image that no relocation touches and no code can
/// write, and lists where the loader relocates.
///
//===----------------------------------------------------------------------===//

#include "FastImageBytes.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/ARM/LiteralPool.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/ObjC/ObjCFormattedCalls.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <utility>

using namespace neverd;

namespace {

/// The number in the \p Bytes bytes at \p First, in the order the machine
/// of \p Image keeps them.
uint64_t numberAt(const BinaryImage &Image, const uint8_t *First,
                  unsigned Bytes) {
  uint64_t Value = 0;
  for (unsigned I = 0; I < Bytes; ++I)
    Value |= uint64_t(First[I])
             << (8 * (archLittleEndian(Image.Arch) ? I : Bytes - 1 - I));
  return Value;
}

} // namespace

std::vector<va_t> neverd::fast::relocatedAddresses(const BinaryImage &Image) {
  std::vector<va_t> At;
  At.reserve(Image.Relocations.size() + Image.BaseRelocations.size());
  for (const RelocationEntry &Entry : Image.Relocations)
    At.push_back(Entry.Address);
  for (const BaseRelocation &Entry : Image.BaseRelocations)
    At.push_back(Entry.Address);
  std::sort(At.begin(), At.end());
  return At;
}

llvm::StringRef neverd::fast::stringAt(const BinaryImage &Image, va_t At,
                                       bool AmongCode) {
  // Read-only data may share a segment with code, as it does where the linker
  // keeps .rodata beside .text: its section says it holds no code.
  const Segment *Seg = Image.getSegmentFor(At);
  if (!Seg || (!AmongCode && Image.isCodeAddress(At)) ||
      At - Seg->VA >= Seg->Data.size() ||
      !Image.readOnlyAfterRelocations(At, 1))
    return {};
  const llvm::StringRef Bytes =
      llvm::toStringRef(Seg->Data).drop_front(At - Seg->VA);
  const size_t Length =
      Bytes.take_front(limits::kMaxStringRead).find_if([](char C) {
        return !llvm::isPrint(C) && C != '\n' && C != '\t' && C != '\r';
      });
  if (Image.mayAccessDeviceMemory(At, Length == llvm::StringRef::npos
                                          ? limits::kMaxStringRead
                                          : Length + 1))
    return {};
  if (Length == llvm::StringRef::npos)
    return Bytes.size() > limits::kMaxStringRead
               ? Bytes.take_front(limits::kMaxStringRead)
               : llvm::StringRef();
  return Bytes[Length] == '\0' && Length >= limits::kMinQuotedString
             ? Bytes.take_front(Length)
             : llvm::StringRef();
}

std::optional<uint64_t>
neverd::fast::unrelocatedBytes(const BinaryImage &Image,
                               llvm::ArrayRef<va_t> RelocatedAt, va_t At,
                               unsigned Bytes, bool AmongCode, bool Writable) {
  if (Image.IsRelocatable || Bytes == 0 || Bytes > sizeof(uint64_t))
    return std::nullopt;
  const Segment *Seg = Image.getSegmentFor(At);
  if (!Seg || (Seg->isWritable() && !Writable) ||
      Image.mayAccessDeviceMemory(At, Bytes) ||
      (AmongCode && !Seg->isExecutable()) || At - Seg->VA > Seg->Data.size() ||
      Bytes > Seg->Data.size() - (At - Seg->VA))
    return std::nullopt;
  // Dyld binds and chained rebases are separate from ordinary relocations.
  if (Image.Format == BinaryFormat::MachO) {
    if (!Image.MachOChainedFixupsError.empty())
      return std::nullopt;
    return readImmutableImageScalar(Image, At, Bytes);
  }
  // A relocation writes no more than a register holds.
  constexpr va_t Widest = sizeof(uint64_t);
  const auto *Near = std::lower_bound(RelocatedAt.begin(), RelocatedAt.end(),
                                      At >= Widest - 1 ? At - (Widest - 1) : 0);
  if (Near != RelocatedAt.end() && *Near < At + Bytes)
    return std::nullopt;
  return numberAt(Image, Seg->Data.data() + (At - Seg->VA), Bytes);
}

std::optional<uint64_t> neverd::fast::objectNumber(const BinaryImage &Image,
                                                   va_t At, unsigned Bytes) {
  if (!Image.IsRelocatable || Bytes == 0 || Bytes > sizeof(uint64_t) ||
      !Image.readOnlyAfterRelocations(At, Bytes))
    return std::nullopt;
  const bool ToCode =
      Bytes == sizeof(uint32_t) && Image.RelCodeRelocSlots.count(At);
  const uint8_t *First = ToCode || Image.isUnrelocatedObjectField(At, Bytes)
                             ? Image.readVA(At, Bytes)
                             : nullptr;
  return First ? std::optional<uint64_t>(numberAt(Image, First, Bytes))
               : std::nullopt;
}

std::optional<va_t> neverd::fast::objectCodePointer(const BinaryImage &Image,
                                                    va_t At) {
  const unsigned Bytes = Image.getPointerSize();
  if (!Image.IsRelocatable || !Image.CodePtrRelocSlots.count(At) ||
      !Image.readOnlyAfterRelocations(At, Bytes))
    return std::nullopt;
  const uint8_t *First = Image.readVA(At, Bytes);
  return First ? std::optional<va_t>(numberAt(Image, First, Bytes))
               : std::nullopt;
}

std::optional<neverd::fast::CodeLiteral>
neverd::fast::relocatedLiteral(const BinaryImage &Image, va_t At,
                               unsigned Bytes) {
  const Segment *Seg = Image.getSegmentFor(At);
  if (!Seg || !Seg->isExecutable())
    return std::nullopt;
  if (const std::optional<uint64_t> Number = objectNumber(Image, At, Bytes))
    return CodeLiteral{*Number, /*IsAddress=*/false};
  if (Bytes <= sizeof(uint64_t))
    if (const std::optional<uint64_t> Number =
            Image.readImmutableARMLiteral(At, static_cast<uint16_t>(Bytes)))
      return CodeLiteral{*Number, /*IsAddress=*/false};
  if (Bytes == sizeof(ARMAddressLiteral::Word))
    if (const std::optional<ARMAddressLiteral> Address =
            readARMAddressLiteral(Image, At))
      return CodeLiteral{Address->Word, /*IsAddress=*/true};
  return std::nullopt;
}

std::optional<uint64_t> neverd::fast::initialBytes(const BinaryImage &Image,
                                                   va_t At, unsigned Bytes) {
  if (Image.IsRelocatable || Bytes == 0 || Bytes > sizeof(uint64_t))
    return std::nullopt;
  const uint8_t *First = Image.readVA(At, Bytes);
  return First ? std::optional<uint64_t>(numberAt(Image, First, Bytes))
               : std::nullopt;
}

std::optional<neverd::fast::FormatArguments>
neverd::fast::formatArguments(const BinaryImage &Image, va_t At) {
  const std::optional<std::vector<TypeRef>> Types =
      cFormatArgumentTypes(Image, At);
  // The strict reading names at most as many as a mask has bits.
  if (!Types || Types->size() > 64)
    return std::nullopt;
  FormatArguments Named;
  Named.Count = static_cast<uint8_t>(Types->size());
  for (size_t I = 0; I < Types->size(); ++I) {
    const TypeRef &Type = (*Types)[I];
    if (!Type)
      continue;
    const uint64_t Bit = uint64_t(1) << I;
    if (Type->Kind == NdTypeKind::Float)
      Named.Floating |= Bit;
    else if (Type->Kind != NdTypeKind::Ptr || !Type->Pointee)
      continue;
    else if (Type->Pointee->Kind == NdTypeKind::Void)
      Named.Pointers |= Bit;
    else if (Type->Pointee->Kind == NdTypeKind::Int && Type->Pointee->Size == 1)
      Named.Strings |= Bit;
  }
  return Named;
}

std::vector<va_t> neverd::fast::relativeAddresses(const BinaryImage &Image) {
  std::vector<va_t> At;
  if (Image.abiFormat() != BinaryFormat::ELF || Image.IsRelocatable)
    return At;
  // Sorted by address, a slot that two relocations name shows as a run.
  std::vector<std::pair<va_t, bool>> Named;
  Named.reserve(Image.Relocations.size());
  // The records of an ELF file are among the ones below. A module that a
  // loader of its own places has only these, one for each address in it.
  if (Image.Format != BinaryFormat::ELF)
    for (const BaseRelocation &Entry : Image.BaseRelocations)
      Named.emplace_back(Entry.Address, true);
  // A relative relocation names no symbol; one that does is not one the
  // loader's table speaks of.
  for (const RelocationEntry &Entry : Image.Relocations)
    Named.emplace_back(Entry.Address,
                       elf_loader::isImageRelativePointer(Image, Entry));
  llvm::sort(Named);
  for (size_t I = 0; I < Named.size(); ++I)
    if (Named[I].second && (I == 0 || Named[I - 1].first != Named[I].first) &&
        (I + 1 == Named.size() || Named[I + 1].first != Named[I].first))
      At.push_back(Named[I].first);
  return At;
}

namespace {

/// Whether the linker declares the \p Bytes at \p At memory the program only
/// reads once it is loaded. How much of the last page a loader protects then
/// depends on the system's pages; what the program does there does not.
bool declaredReadOnly(const BinaryImage &Image, va_t At, unsigned Bytes) {
  return Image.ELFMetadata &&
         llvm::any_of(Image.ELFMetadata->ProgramHeaders,
                      [&](const ELFProgramHeader &Header) {
                        const va_t Into = At - Header.VirtualAddress;
                        return Header.Type == llvm::ELF::PT_GNU_RELRO &&
                               At >= Header.VirtualAddress &&
                               Into < Header.MemorySize &&
                               Bytes <= Header.MemorySize - Into;
                      });
}

} // namespace

std::optional<uint64_t> neverd::fast::settledAddress(
    const BinaryImage &Image, llvm::ArrayRef<va_t> RelocatedAt,
    llvm::ArrayRef<va_t> RelativeAt, va_t At, unsigned Bytes) {
  if (!Bytes || Bytes > sizeof(uint64_t) || At > UINT64_MAX - Bytes ||
      (!Image.readOnlyAfterRelocations(At, Bytes) &&
       !declaredReadOnly(Image, At, Bytes)))
    return std::nullopt;
  return initialAddress(Image, RelocatedAt, RelativeAt, At, Bytes);
}

std::optional<uint64_t> neverd::fast::initialAddress(
    const BinaryImage &Image, llvm::ArrayRef<va_t> RelocatedAt,
    llvm::ArrayRef<va_t> RelativeAt, va_t At, unsigned Bytes) {
  if (Image.abiFormat() != BinaryFormat::ELF || Image.IsRelocatable || !Bytes ||
      Bytes > sizeof(uint64_t) || At > UINT64_MAX - Bytes)
    return std::nullopt;
  // What the loader writes in or over the slot: nothing, or one relative
  // relocation of the whole slot. A relative relocation writes an address
  // of the image's width, so one at the slot before stops short of this
  // one; any other may write as much as a register holds.
  constexpr va_t Widest = sizeof(uint64_t);
  const unsigned Width = Image.getPointerSize();
  for (const auto *Near =
           std::lower_bound(RelocatedAt.begin(), RelocatedAt.end(),
                            At >= Widest - 1 ? At - (Widest - 1) : 0);
       Near != RelocatedAt.end() && *Near < At + Bytes; ++Near) {
    const bool Relative =
        std::binary_search(RelativeAt.begin(), RelativeAt.end(), *Near);
    if (*Near == At ? !Relative || Bytes != Width
                    : *Near > At || !Relative || *Near + Width > At)
      return std::nullopt;
  }
  return initialBytes(Image, At, Bytes);
}
