//===- ReadOnlyBytes.cpp - Immutable image storage queries ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate mapping, permissions and fixups for typed image reads.
//===----------------------------------------------------------------------===//

#include "neverd/loader/ReadOnlyBytes.h"

#include "ELF/ELFMIPSStaticGOT.h"
#include "Raw/GameBoyAdvance.h"
#include "ReadOnlyBytesIndex.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/PEProcessEntry.h"
#include "neverd/loader/ELF/ELFIndexedData.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/object/ELFLayout.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <iterator>
#include <mutex>
#include <set>

namespace neverd {

namespace read_only_detail {
// Only the normalized instruction operands carry a field pointer.
// These vector records represent base relocations and forbidden storage.
struct VectorFixup {
  explicit VectorFixup(const PE32CodeFixup &Record)
      : Address(Record.Address), Type(Record.Type), Width(Record.Width),
        BaseType(Record.BaseType) {
    assert(!Record.Field && Type != PE32CodeFixup::Kind::Operand);
  }

  va_t Address;
  PE32CodeFixup::Kind Type;
  uint8_t Width;
  uint8_t BaseType;

  PE32CodeFixup expand() const { return {Type, Address, Width, BaseType}; }
};

struct VectorFixupRecords {
  VectorFixupRecords(const BinaryImage &Image, size_t Count)
      : Image(Image), Count(Count) {}

  llvm::ArrayRef<VectorFixup> sorted() const;

  const BinaryImage &Image;
  const size_t Count;
  mutable std::once_flag Init;
  mutable std::vector<VectorFixup> Fixups;
};

struct VectorFixupIndex {
  VectorFixupIndex(const BinaryImage &Image, size_t Count)
      : Owned(std::in_place, Image, Count), Records(*Owned) {}
  explicit VectorFixupIndex(const VectorFixupRecords &Records)
      : Records(Records) {}

  llvm::ArrayRef<VectorFixup> sorted() const {
    if (!View)
      View = Records.sorted();
    return *View;
  }

  std::optional<VectorFixupRecords> Owned;
  const VectorFixupRecords &Records;
  mutable std::optional<llvm::ArrayRef<VectorFixup>> View;
  // The PE32 instruction index remains local to this thread and scope.
  mutable std::shared_ptr<const PE32CodeFixupIndex> CodeFixups;
};
} // namespace read_only_detail

namespace {
thread_local const read_only_detail::VectorFixupIndex *ActiveVectorFixups =
    nullptr;

template <typename Visitor>
bool visitStaticVectorFixups(const BinaryImage &Image, Visitor Visit) {
  using Fixup = read_only_detail::PE32CodeFixup;
  using Kind = Fixup::Kind;
  for (const auto &R : Image.BaseRelocations)
    if (!Visit(Fixup{
            Kind::Base, R.Address,
            uint8_t(R.Type == llvm::COFF::IMAGE_REL_BASED_HIGHLOW ? 4 : 8),
            R.Type}))
      return false;
  for (const auto &R : Image.Relocations)
    if (!Visit(Fixup{Kind::Forbidden, R.Address, 8}))
      return false;
  return true;
}

template <typename Visitor>
bool visitRuntimeFixups(const BinaryImage &Image, Visitor Visit) {
  using Fixup = read_only_detail::PE32CodeFixup;
  for (const auto &Slot : Image.RuntimeCallablePointerSlots)
    if (!Visit(Fixup{Fixup::Kind::Forbidden, Slot.SlotVA,
                     uint8_t(Image.getPointerSize())}))
      return false;
  return true;
}

template <typename Visitor>
bool visitVectorFixups(
    const BinaryImage &Image, Visitor Visit,
    const std::optional<ExceptionAddressRange> &Range = std::nullopt) {
  if (Range && ActiveVectorFixups &&
      &ActiveVectorFixups->Records.Image == &Image) {
    // Vector records occupy at most eight bytes. Keep partial overlaps and
    // duplicate records; the reader still decides whether either is allowed.
    const va_t First = Range->Begin >= 7 ? Range->Begin - 7 : 0;
    const auto Fixups = ActiveVectorFixups->sorted();
    auto It = Fixups.begin();
    if (It != Fixups.end() && It->Address < First) {
      if (Fixups.back().Address < First)
        return true;
      It = std::lower_bound(
          It + 1, Fixups.end(), First,
          [](const auto &F, va_t Address) { return F.Address < Address; });
    }
    for (; It != Fixups.end() && It->Address < Range->End; ++It)
      if (!Visit(It->expand()))
        return false;
    return true;
  }
  return visitStaticVectorFixups(Image, Visit) &&
         visitRuntimeFixups(Image, Visit);
}

std::optional<size_t> vectorFixupCount(const BinaryImage &Image,
                                       size_t Ceiling) {
  if (Image.IsRelocatable)
    return std::nullopt;
  size_t Count = 0;
  for (size_t Size : {Image.BaseRelocations.size(), Image.Relocations.size(),
                      Image.RuntimeCallablePointerSlots.size()}) {
    if (Size > Ceiling - Count)
      return std::nullopt;
    Count += Size;
  }
  return Count;
}
} // namespace

llvm::ArrayRef<read_only_detail::VectorFixup>
read_only_detail::VectorFixupRecords::sorted() const {
  std::call_once(Init, [&] {
    std::vector<VectorFixup> Ordered;
    Ordered.reserve(Count);
    const auto Append = [&](const PE32CodeFixup &Fixup) {
      Ordered.emplace_back(Fixup);
      return true;
    };
    visitStaticVectorFixups(Image, Append);
    visitRuntimeFixups(Image, Append);
    // Keep the verified address order of the initial run, often the
    // image's base relocations. Other inventories can interleave with it,
    // so merge before the first read. Equal records still count separately.
    const auto Earlier = [](const VectorFixup &A, const VectorFixup &B) {
      return A.Address < B.Address;
    };
    const auto Begin = Ordered.begin(), End = Ordered.end();
    const auto Rest = std::is_sorted_until(Begin, End, Earlier);
    if (Rest != End) {
      if (std::is_sorted(Ordered.rbegin(), Ordered.rend(), Earlier)) {
        std::reverse(Begin, End);
      } else {
        std::sort(Rest, End, Earlier);
        std::inplace_merge(Begin, Rest, End, Earlier);
      }
    }
    Fixups = std::move(Ordered);
  });
  return Fixups;
}

ReadOnlyBytesIndex::ReadOnlyBytesIndex(const BinaryImage &Image) {
  if (const auto Count = vectorFixupCount(
          Image, limits::loader::kMaxSharedReadOnlyVectorFixups))
    Records =
        std::make_unique<read_only_detail::VectorFixupRecords>(Image, *Count);
}

ReadOnlyBytesIndex::~ReadOnlyBytesIndex() = default;

ReadOnlyBytesScope::ReadOnlyBytesScope(const BinaryImage &Image, bool AnyFormat)
    : Previous(ActiveVectorFixups) {
  if ((Previous && &Previous->Records.Image == &Image) ||
      (!AnyFormat &&
       (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
        Image.Format != BinaryFormat::COFF)))
    return;
  if (const auto Count =
          vectorFixupCount(Image, limits::loader::kMaxReadOnlyVectorFixups)) {
    Index = std::make_unique<read_only_detail::VectorFixupIndex>(Image, *Count);
    ActiveVectorFixups = Index.get();
  }
}

ReadOnlyBytesScope::ReadOnlyBytesScope(const ReadOnlyBytesIndex &Prepared)
    : Previous(ActiveVectorFixups) {
  if (!Prepared.Records ||
      (Previous && &Previous->Records.Image == &Prepared.Records->Image))
    return;
  Index =
      std::make_unique<read_only_detail::VectorFixupIndex>(*Prepared.Records);
  ActiveVectorFixups = Index.get();
}

ReadOnlyBytesScope::~ReadOnlyBytesScope() { ActiveVectorFixups = Previous; }

llvm::StringRef BinaryImage::deviceRegisterName(va_t Addr,
                                                uint64_t Width) const {
  if (!ARMGameBoyAdvance)
    return {};
  if (Addr >= gba::kIOBase && Addr - gba::kIOBase < gba::kIOBytes) {
    switch (Addr - gba::kIOBase) {
#define NEVERD_GBA_REGISTER(Offset, Bytes, Name)                               \
  case Offset:                                                                 \
    return Width == Bytes ? llvm::StringRef("REG_" #Name) : llvm::StringRef();
#include "neverd/loader/Raw/RawFingerprints.def"
    default:
      return {};
    }
  }
  if (Addr >= gba::kBase && Addr < gba::kSRAMBase &&
      Width == sizeof(uint16_t)) {
    // The same three GPIO registers can overlay each cartridge window.
    constexpr llvm::StringLiteral Ports[] = {
        "REG_GPIO_DATA", "REG_GPIO_DIRECTION", "REG_GPIO_CONTROL"};
    static_assert(std::size(Ports) * sizeof(uint16_t) == gba::kGPIOBytes);
    const auto InROM = (Addr - gba::kBase) % gba::kROMBytes;
    if (InROM >= gba::kGPIOOffset) {
      const auto Offset = InROM - gba::kGPIOOffset;
      if (Offset < gba::kGPIOBytes && Offset % sizeof(uint16_t) == 0)
        return Ports[Offset / sizeof(uint16_t)];
    }
  }
  return {};
}

bool BinaryImage::mayAccessDeviceMemory(va_t Addr, uint64_t Width) const {
  if (!ARMGameBoyAdvance || !Width)
    return false;
  // Test the first copy that could overlap without forming Addr + Width.
  // The BIOS uses the same interrupt words via the high IWRAM mirror.
  const auto Touches = [&](va_t Start, uint64_t Size) {
    return Addr < Start + Size && (Addr >= Start || Width > Start - Addr);
  };
  const auto Mirrored = [&](va_t First, va_t End, va_t Stride, uint64_t Size) {
    if (Addr >= End)
      return false;
    if (Addr >= First) {
      First += ((Addr - First) / Stride) * Stride;
      if (Addr >= First + Size)
        First += Stride;
    }
    return First < End && Touches(First, Size);
  };
  return Touches(gba::kIOBase, gba::kIOBytes) ||
         Touches(gba::kSRAMBase, gba::kSRAMBytes) ||
         Mirrored(gba::kIRQFlags, gba::kIOBase, gba::kIWRAMBytes,
                  sizeof(uint16_t)) ||
         Mirrored(gba::kIRQHandler, gba::kIOBase, gba::kIWRAMBytes,
                  sizeof(uint32_t)) ||
         Mirrored(gba::kMemoryControl, gba::kIOEnd, gba::kMemoryControlStride,
                  sizeof(uint32_t)) ||
         Mirrored(gba::kBase + gba::kGPIOOffset, gba::kSRAMBase, gba::kROMBytes,
                  gba::kGPIOBytes);
}

bool BinaryImage::readOnlyAfterRelocations(va_t Addr, uint64_t Width) const {
  const Segment *Seg = getSegmentFor(Addr);
  if (!Seg || !Width || Seg->Size > InvalidVA - Seg->VA ||
      Width > Seg->Size - (Addr - Seg->VA))
    return false;
  if (mayAccessDeviceMemory(Addr, Width))
    return false;
  // arm64 EFI .text includes data that the kernel writes during boot.
  // Its on-disk value cannot substitute for a load after initialization.
  if (AArch64LinuxKernel) {
    const auto Touches = [&](std::pair<va_t, va_t> Range) {
      return Addr < Range.second && Addr + Width > Range.first;
    };
    if (Touches(AArch64LinuxKernel->ReadOnlyAfterInit) ||
        Touches(AArch64LinuxKernel->UnnamedHypROData))
      return false;
    // Boot relocations and nVHE's translation word can live outside
    // the main __ro_after_init interval. Keep adjacent constants foldable.
    const auto TouchesWord = [&](std::optional<va_t> Slot) {
      return Slot && Addr + Width > *Slot && (Addr < *Slot || Addr - *Slot < 8);
    };
    if (TouchesWord(AArch64LinuxKernel->KallsymsRelativeBase) ||
        TouchesWord(AArch64LinuxKernel->HypPhysvirtOffset))
      return false;
    // The raw loader has no separate write permissions for embedded kernel
    // data, including BSS already covered by a padded file.
    // ELF and EFI can also contain boot-time synchronization words
    // inside executable sections. Only the doubly proved data islands
    // are mutable there, not every data-in-code marker.
    if (const auto Span = AArch64LinuxKernel->embeddedDataAt(Addr);
        Span &&
        (Format == BinaryFormat::Raw || DataInCode.contains(Span->first)))
      return false;
  }
  // The linked x86 kernel can pack boot-writable state (__ro_after_init)
  // into an RX load. The file initializer is not its runtime value. Check
  // the whole query, including storage requested for an entire segment.
  if (Format == BinaryFormat::ELF && (Arch == Arch::X86 || Arch == Arch::X64) &&
      !Seg->isWritable() && !Seg->ReadOnlyAfterRelocations &&
      isLinuxKernelTypeImage(*this))
    for (const auto &Sec : Sections)
      if (Sec.isReadable() && Sec.isWritable() && Sec.Size &&
          Sec.VA < Addr + Width && (Sec.VA >= Addr || Addr - Sec.VA < Sec.Size))
        return false;
  // PE sections supply the mapping permissions. A contradictory normalized
  // segment cannot erase their write permission without a loader guarantee.
  if (Format == BinaryFormat::COFF && !Seg->ReadOnlyAfterRelocations)
    if (const Section *Sec = getSectionFor(Addr); Sec && Sec->isWritable())
      return false;
  if (!Seg->isWritable() || Seg->ReadOnlyAfterRelocations)
    return true;
  // Names describe linker conventions, not runtime protection. In particular,
  // -z norelro leaves .data.rel.ro writable and a Mach-O __DATA_CONST mapping
  // without the loader's SG_READ_ONLY guarantee need not become immutable.
  if (Format != BinaryFormat::ELF || IsRelocatable || !ELFMetadata)
    return false;
  // GNU_RELRO is a dynamic-loader action, not a kernel PT_LOAD permission.
  // An executable without an interpreter may never protect it; a DSO has no
  // independent process entry. Explicit loader guarantees above remain valid.
  const bool DynamicImage =
      (ELFMetadata->Type == llvm::ELF::ET_DYN && !Entry) ||
      ((ELFMetadata->Type == llvm::ELF::ET_DYN ||
        ELFMetadata->Type == llvm::ELF::ET_EXEC) &&
       !ELFMetadata->Interpreter.empty());
  const uint64_t Page = maximumELFProtectionPageSize(Arch);
  if (!DynamicImage || !Page)
    return false;
  const bool Bionic =
      runsUnderLinux(*this) &&
      elfInterpreterLibC(ELFMetadata->Interpreter) == LinuxLibC::Bionic;
  for (const ELFProgramHeader &Header : ELFMetadata->ProgramHeaders) {
    if (Header.Type != llvm::ELF::PT_GNU_RELRO ||
        Header.MemorySize > InvalidVA - Header.VirtualAddress)
      continue;
    // Bionic's _phdr_table_set_gnu_relro_prot rounds the end up. Credit
    // only bytes the header names. Other loaders may leave a partial final
    // page writable, so use the target's largest possible granule there.
    const va_t DeclaredEnd = Header.VirtualAddress + Header.MemorySize;
    const va_t End = Bionic ? DeclaredEnd : DeclaredEnd & ~(Page - 1);
    if (Addr >= Header.VirtualAddress && Addr < End && Width <= End - Addr)
      return true;
  }
  return false;
}

namespace {
// Keep the cost model beside the storage readers it bounds. No index is
// cached across image changes, and an exhausted query grants no partial read.
bool chargeStorageQuery(const BinaryImage &Image, uint32_t Size,
                        bool CodePointer, size_t &Work, size_t Limit,
                        std::optional<va_t> IndexedAddress = std::nullopt) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || Image.IsRelocatable)
    return false;
  const auto Charge = [&](size_t Amount) {
    if (Amount > Limit - std::min(Work, Limit)) {
      Work = Limit;
      return false;
    }
    Work += Amount;
    return true;
  };
  const auto Lookup = [&](size_t Count, uint64_t Window) {
    // A balanced-tree search visits at most twice the binary height. Unique
    // integer keys bound the following overlap walk independently of size.
    return Charge(2 * std::bit_width(Count) + 1) &&
           Charge(size_t(std::min<uint64_t>(Count, Window)));
  };
  const auto Mapping = [&] {
    // Include the nested getSectionFor/getSegmentFor calls, mapping end,
    // permission checks, sectionless/execute-only fallbacks, overlap scans
    // and the final readVA lookup.
    for (unsigned I = 0; I != 12; ++I)
      if (!Charge(Image.Sections.size()) || !Charge(Image.Segments.size()))
        return false;
    return true;
  };
  const auto Fixups = [&](uint32_t Extent) {
    const uint64_t Window = uint64_t(Extent) + Image.getPointerSize() - 1;
    for (size_t Count :
         {Image.CodePtrRelocSlots.size(), Image.DataPtrRelocSlots.size(),
          Image.DataPtrRelocTargetOwners.size(), Image.RelCodeRelocSlots.size(),
          Image.RelDataPtrRelocSlots.size(),
          Image.MachOResolvedChainedPointerSlots.size(),
          Image.ConflictingImportStorageSlots.size(),
          Image.ImportPtrSlots.size(), Image.ImportStorageSlots.size(),
          Image.DyldBindSlots.size(), Image.IndirectFunctionSlots.size(),
          Image.ObjCSourceReferences.size(),
          Image.DataAddressRelocOperands.size(),
          Image.CodeAddressRelocOperands.size()})
      if (!Lookup(Count, Window))
        return false;
    if (IndexedAddress && *IndexedAddress <= InvalidVA - Extent) {
      // Use the same range visitor as the read. It keeps overlapping tails
      // and duplicate fixups, and falls back to the complete vector scan
      // when this thread has no index for the image.
      for (size_t Count :
           {Image.Relocations.size(), Image.BaseRelocations.size(),
            Image.RuntimeCallablePointerSlots.size()})
        if (!Charge(2 * std::bit_width(Count) + 1))
          return false;
      return visitVectorFixups(
          Image, [&](const auto &) { return Charge(2); },
          ExceptionAddressRange{*IndexedAddress, *IndexedAddress + Extent});
    }
    for (size_t Count : {Image.Relocations.size(), Image.BaseRelocations.size(),
                         Image.RuntimeCallablePointerSlots.size()})
      if (!Charge(Count) || !Charge(1))
        return false;
    return true;
  };
  if (!Charge(Size))
    return false;
  if (!CodePointer)
    return Mapping() && Fixups(Size ? Size : 1);
  // With an index, the source query includes the exact HIGHLOW count.
  // Charge the first byte of the target separately once its address is
  // known. Its fixups may be far from the slot's.
  if (IndexedAddress)
    return Lookup(Image.CodePtrRelocSlots.size(), 0) &&
           Lookup(Image.DataPtrRelocTargetOwners.size(), 0) && Mapping() &&
           Fixups(4) && Mapping();
  // PE32 code-pointer storage checks the exact HIGHLOW multiplicity, source
  // conflicts, raw executable target and immutable first target byte.
  return Lookup(Image.CodePtrRelocSlots.size(), 0) &&
         Lookup(Image.DataPtrRelocTargetOwners.size(), 0) &&
         Charge(Image.BaseRelocations.size()) && Charge(1) && Mapping() &&
         Fixups(4) && Mapping() && Mapping() && Fixups(1) && Charge(1);
}

bool supportedImage(const BinaryImage &Image) {
  return Image.Format == BinaryFormat::MachO && Image.Bits == Bitness::Bits64 &&
         supportsImmutableImageReads(Image);
}

bool supportedPEImage(const BinaryImage &Image) {
  return Image.Format == BinaryFormat::COFF &&
         supportsImmutableImageReads(Image);
}

bool supportedImmutableCodeImage(const BinaryImage &Image) {
  return supportedImage(Image) || supportedPEImage(Image) ||
         (Image.Format == BinaryFormat::ELF && !Image.IsRelocatable &&
          Image.Arch == Arch::ARM && Image.Bits == Bitness::Bits32) ||
         // Xtensa keeps its literals among its code, as ARM does.
         (Image.Format == BinaryFormat::ELF && !Image.IsRelocatable &&
          isXtensa(Image.Arch)) ||
         // Bytes with no relocation record over them are the same in any link,
         // so an i386 object answers as well as a linked image does.
         (Image.Format == BinaryFormat::ELF && Image.Arch == Arch::X86 &&
          Image.Bits == Bitness::Bits32);
}

bool overlaps(va_t Address, uint64_t Extent, va_t Base, uint64_t Width) {
  return Width && Extent &&
         (Base <= Address ? Address - Base < Width : Base - Address < Extent);
}

template <bool FileBacked = true>
const uint8_t *mappedBytes(const BinaryImage &Image, va_t Address,
                           uint64_t Extent, bool Immutable, bool Code = false) {
  // A raw instruction-storage extent needs execution permission. The byte
  // readers additionally require readable storage for their stronger proof.
  const bool RequireReadable = !Code || Immutable;
  if (!Address || Address > InvalidVA - Extent)
    return nullptr;
  if (Code) {
    if (!Image.isCodeRange(Address, Extent))
      return nullptr;
  } else {
    const auto End = Image.mappedObjectOwnerEnd(Address);
    if (!End || *End < Address || Extent > *End - Address)
      return nullptr;
  }
  const auto *Section = Image.getSectionFor(Address);
  // getSectionFor deliberately exposes only readable section metadata. A
  // raw execute-only instruction extent still needs its precise section.
  if (!Section && Code && !RequireReadable)
    for (const auto &Candidate : Image.Sections)
      if (Candidate.isExecutable() && Candidate.contains(Address)) {
        Section = &Candidate;
        break;
      }
  const auto *Segment = Image.getSegmentFor(Address);
  if (!Section && Code && Image.Format == BinaryFormat::ELF &&
      Image.Arch == Arch::ARM && Image.ARMReachabilityConstrained && Segment &&
      (!RequireReadable || Segment->isReadable()) && Segment->isExecutable() &&
      Image.instructionModeAt(Address) &&
      (!Immutable || Segment->ReadOnlyAfterRelocations ||
       !Segment->isWritable()) &&
      rangeInBounds(Address - Segment->VA, Extent, Segment->Size) &&
      rangeInBounds(Address - Segment->VA, Extent, Segment->FileSz)) {
    for (const auto &Other : Image.Segments)
      if (&Other != Segment && overlaps(Address, Extent, Other.VA, Other.Size))
        return nullptr;
    return Image.readVA(Address, Extent);
  }
  if (!Section || !Segment ||
      (RequireReadable && (!Section->isReadable() || !Segment->isReadable())) ||
      Image.isCodeAddress(Address) != Code ||
      (Code && (!Section->isExecutable() || !Segment->isExecutable())) ||
      (Immutable && !Image.readOnlyAfterRelocations(Address, Extent)) ||
      Section->Size > InvalidVA - Section->VA ||
      Segment->Size > InvalidVA - Segment->VA || Section->VA < Segment->VA ||
      !rangeInBounds(Address - Section->VA, Extent, Section->Size) ||
      (FileBacked &&
       !rangeInBounds(Address - Section->VA, Extent, Section->FileSz)) ||
      !rangeInBounds(Address - Segment->VA, Extent, Segment->Size) ||
      (FileBacked &&
       !rangeInBounds(Address - Segment->VA, Extent, Segment->FileSz)) ||
      Section->FileOff < Segment->FileOff ||
      Section->FileOff - Segment->FileOff != Section->VA - Segment->VA)
    return nullptr;
  if (Image.Format == BinaryFormat::MachO) {
    const auto Type = Section->Type & llvm::MachO::SECTION_TYPE;
    if (Type == llvm::MachO::S_ZEROFILL || Type == llvm::MachO::S_GB_ZEROFILL ||
        Type == llvm::MachO::S_THREAD_LOCAL_ZEROFILL)
      return nullptr;
  }
  // An unmapped section, such as an object's string table, has address zero
  // and occupies none.
  for (const auto &Other : Image.Sections)
    if (&Other != Section && Other.Flags != SegmentFlags::None &&
        overlaps(Address, Extent, Other.VA, Other.Size))
      return nullptr;
  for (const auto &Other : Image.Segments)
    if (&Other != Segment && overlaps(Address, Extent, Other.VA, Other.Size))
      return nullptr;
  return Image.readVA(Address, Extent);
}

struct PE32TableFixups {
  va_t Begin;
  const std::vector<uint8_t> &CodeFields;
  std::vector<uint8_t> BaseFixups;
  size_t Normalized = 0;

  bool isCodeField(va_t Slot) const {
    return Slot >= Begin && (Slot - Begin) % 4 == 0 &&
           (Slot - Begin) / 4 < CodeFields.size() &&
           CodeFields[(Slot - Begin) / 4];
  }
};

enum class RequiredBaseFixup { None, PE, MIPSGOT };

// Byte copies admit no fixup. Each pointer reader admits only its exact
// normalized slot kind, with independently checked resolution and target.
bool hasConflictingFixups(const BinaryImage &Image, va_t Address,
                          uint64_t Extent, bool Pointer, bool Import = false,
                          bool ObjCReference = false, bool CodePointer = false,
                          RequiredBaseFixup Required = RequiredBaseFixup::None,
                          PE32TableFixups *Table = nullptr,
                          bool DataLiteral = false) {
  const uint64_t PointerWidth = Image.getPointerSize();
  auto Touches = [&](const auto &Slots, auto Key, bool AllowExact = false,
                     bool CodeFields = false) {
    auto It = Slots.lower_bound(
        Address >= PointerWidth - 1 ? Address - (PointerWidth - 1) : 0);
    for (; It != Slots.end() &&
           (Key(*It) < Address || Key(*It) - Address < Extent);
         ++It)
      if (overlaps(Address, Extent, Key(*It), PointerWidth) &&
          !(AllowExact && Key(*It) == Address)) {
        if (!CodeFields || !Table || !Table->isCodeField(Key(*It)))
          return true;
        ++Table->Normalized;
      }
    return false;
  };
  auto Set = [](va_t Slot) { return Slot; };
  auto Map = [](const auto &Slot) { return Slot.first; };
  auto TouchesOperands = [&](const auto &Operands, bool AllowExact = false) {
    // Operand widths are uint8_t, not necessarily the target's pointer width.
    // In particular, malformed wide metadata cannot hide an overlapping tail
    // before the lower_bound. Preserve the existing pointer-width exclusion
    // for narrow/incomplete records while covering every wider field.
    constexpr uint64_t MaximumWidth = UINT8_MAX;
    auto It = Operands.lower_bound(
        Address >= MaximumWidth - 1 ? Address - (MaximumWidth - 1) : 0);
    for (; It != Operands.end() &&
           (It->first < Address || It->first - Address < Extent);
         ++It)
      if (!(AllowExact && It->first == Address && It->second.Width == Extent) &&
          overlaps(Address, Extent, It->first,
                   std::max<uint64_t>(PointerWidth, It->second.Width)))
        return true;
    return false;
  };
  if (Touches(Image.CodePtrRelocSlots, Set, CodePointer, Table != nullptr) ||
      Touches(Image.MachOAuthenticatedPointers, Map) ||
      Touches(Image.DataPtrRelocSlots, Set, Pointer) ||
      Touches(Image.DataPtrRelocTargetOwners, Map, Pointer) ||
      Touches(Image.RelCodeRelocSlots, Set) ||
      Touches(Image.RelDataPtrRelocSlots, Set) ||
      Touches(Image.MachOResolvedChainedPointerSlots, Set,
              Pointer || Import || CodePointer) ||
      Touches(Image.ConflictingImportStorageSlots, Set) ||
      Touches(Image.ImportPtrSlots, Map, Import) ||
      Touches(Image.ImportStorageSlots, Map, Import) ||
      Touches(Image.DyldBindSlots, Map, Import) ||
      // The dynamic linker fills these with what a GNU indirect function's
      // resolver returns, whatever the file holds.
      Touches(Image.IndirectFunctionSlots, Set) ||
      Touches(Image.ObjCSourceReferences, Map, ObjCReference) ||
      TouchesOperands(Image.DataAddressRelocOperands, DataLiteral) ||
      TouchesOperands(Image.CodeAddressRelocOperands))
    return true;
  bool SawExact = false;
  const bool Compatible = visitVectorFixups(
      Image,
      [&](const read_only_detail::PE32CodeFixup &Fixup) {
        if (Table && Table->isCodeField(Fixup.Address)) {
          if (Fixup.Type != read_only_detail::PE32CodeFixup::Kind::Base ||
              Fixup.Width != 4 ||
              Fixup.BaseType != llvm::COFF::IMAGE_REL_BASED_HIGHLOW)
            return false;
          auto &Seen = Table->BaseFixups[(Fixup.Address - Table->Begin) / 4];
          if (Seen)
            return false;
          Seen = 1;
          return true;
        }
        // parseGOTEntries records one type-zero base relocation per
        // nonzero cell. Its width is that of the ELF address, including
        // for ELF32 on a 64-bit MIPS processor.
        if (Required == RequiredBaseFixup::MIPSGOT &&
            Fixup.Type == read_only_detail::PE32CodeFixup::Kind::Base &&
            Fixup.BaseType == 0) {
          if (!overlaps(Address, Extent, Fixup.Address, PointerWidth))
            return true;
          if (SawExact || Fixup.Address != Address || Extent != PointerWidth)
            return false;
          SawExact = true;
          return true;
        }
        if (!overlaps(Address, Extent, Fixup.Address, Fixup.Width))
          return true;
        if (Required != RequiredBaseFixup::PE || SawExact ||
            Fixup.Type != read_only_detail::PE32CodeFixup::Kind::Base ||
            Fixup.Address != Address || Fixup.Width != PointerWidth ||
            (Fixup.BaseType != llvm::COFF::IMAGE_REL_BASED_HIGHLOW &&
             Fixup.BaseType != llvm::COFF::IMAGE_REL_BASED_DIR64))
          return false;
        SawExact = true;
        return true;
      },
      ExceptionAddressRange{Address, Address + Extent});
  return !Compatible || (Required != RequiredBaseFixup::None && !SawExact);
}

/// A sectionless ARM executable can keep a literal pool among the
/// instructions without mapping symbols. Discovery marks only reachable
/// instructions. Following a loaded address does not make the word an
/// instruction, a named object or a constant valid in a relinked image.
std::optional<uint64_t> readARMBranchWord(const BinaryImage &Image,
                                          va_t Address, uint32_t Size) {
  if (Image.Arch != Arch::ARM || !Image.isELF() ||
      !Image.numbersAreAddresses() || !Image.Sections.empty() ||
      !Image.ARMReachabilityConstrained || Size != sizeof(uint32_t) ||
      !Address || Address % Size || Address > UINT32_MAX - (Size - 1) ||
      Image.instructionModeAt(Address))
    return std::nullopt;
  const auto *Segment = Image.getSegmentFor(Address);
  if (!Segment || !rangeInBounds(Address - Segment->VA, Size, Segment->Size) ||
      !rangeInBounds(Address - Segment->VA, Size, Segment->FileSz) ||
      Image.bytesBeforeELFHeaders(*Segment, Address, Size) != Size ||
      Image.hasBytePatchIn(Address, Size))
    return std::nullopt;
  for (const auto &Other : Image.Segments)
    if (&Other != Segment && overlaps(Address, Size, Other.VA, Other.Size))
      return std::nullopt;
  if (hasConflictingFixups(Image, Address, Size, false))
    return std::nullopt;
  return Image.readImmutableARMLiteral(Address, Size);
}

std::optional<va_t> linkedELFReadOnlyDataOwner(const BinaryImage &Image,
                                               va_t Address, uint64_t Size) {
  if (!Image.isELF() || Image.IsRelocatable || !Size)
    return std::nullopt;
  if (!Image.Sections.empty()) {
    if (mappedBytes(Image, Address, Size, true))
      return Image.getSectionFor(Address)->VA;
    return std::nullopt;
  }

  // With no sections, the load segment owns its file bytes beyond the ELF
  // and program headers. Neither header can be part of the indexed data.
  const Segment *S = Image.getSegmentFor(Address);
  if (!S || !Image.ELFMetadata || !S->isReadable() || S->isExecutable() ||
      !Image.readOnlyAfterRelocations(Address, Size) ||
      !rangeInBounds(Address - S->VA, Size, S->FileSz) ||
      !rangeInBounds(Address - S->VA, Size, S->Data.size()))
    return std::nullopt;
  if (Image.bytesBeforeELFHeaders(*S, Address, Size) != Size)
    return std::nullopt;
  for (const Segment &Other : Image.Segments)
    if (&Other != S && overlaps(Address, Size, Other.VA, Other.Size))
      return std::nullopt;
  return S->VA;
}
} // namespace

std::optional<va_t> ELFIndexedData::readOnlyOwner(va_t Address,
                                                  uint64_t Size) const {
  const auto Owner = linkedELFReadOnlyDataOwner(Image, Address, Size);
  if (!Owner || crossesObjectBoundary(Address, Size))
    return std::nullopt;
  return Owner;
}

bool ELFIndexedData::hasTablePrefix(va_t Begin, va_t Table,
                                    uint64_t Size) const {
  if (!Image.isELF() || Image.IsRelocatable || Begin >= Table || !Size ||
      Size > InvalidVA - Table)
    return false;
  // A non-executable data section may share a load segment with code.
  // Check the mapping as a whole and object boundaries on either side
  // of the known split. Do not treat the prefix as a pointer slot.
  const auto Prefix = Table - Begin;
  return mappedBytes(Image, Begin, Prefix + Size, /*Immutable=*/false) &&
         !Image.hasBytePatchIn(Begin, Prefix) &&
         !hasConflictingFixups(Image, Begin, Prefix, /*Pointer=*/false) &&
         !crossesObjectBoundary(Begin, Prefix) &&
         !crossesObjectBoundary(Table, Size);
}

std::optional<va_t> ELFIndexedData::sectionAnchorOwner(va_t Anchor,
                                                       va_t Address,
                                                       uint64_t Size,
                                                       va_t OwnerVA) const {
  if (!Image.isELF() ||
      (Image.IsRelocatable ? OwnerVA == InvalidVA : !Anchor) ||
      Address < Anchor || !Size || Size > InvalidVA - Address)
    return std::nullopt;
  const Section *Sec = Image.getSectionFor(Anchor);
  const Segment *Seg = Image.getSegmentFor(Anchor);
  if (!Sec || !Seg || (OwnerVA != InvalidVA && Sec->VA != OwnerVA) ||
      !Sec->isReadable() || !Seg->isReadable() || Sec->isExecutable() ||
      Seg->isExecutable() || Sec->isDebugInfo() || Sec->IsImageHeader ||
      Sec->Size > InvalidVA - Sec->VA || Seg->Size > InvalidVA - Seg->VA ||
      !rangeInBounds(Address - Sec->VA, Size, Sec->Size) ||
      !rangeInBounds(Address - Seg->VA, Size, Seg->Size) ||
      (Sec->Type != llvm::ELF::SHT_NOBITS &&
       !rangeInBounds(Address - Seg->VA, Size, Seg->Data.size())) ||
      Image.isELFHeaderByte(*Seg, Anchor) ||
      Image.isELFHeaderByte(*Seg, Address))
    return std::nullopt;
  const auto Extent = Address - Anchor + Size;
  for (const Section &Other : Image.Sections)
    if (&Other != Sec && Other.Flags != SegmentFlags::None &&
        overlaps(Anchor, Extent, Other.VA, Other.Size))
      return std::nullopt;
  for (const Segment &Other : Image.Segments)
    if (&Other != Seg && overlaps(Anchor, Extent, Other.VA, Other.Size))
      return std::nullopt;
  if (crossesObjectBoundary(Address, Size))
    return std::nullopt;
  return Sec->VA;
}

std::optional<ELFIndexedData::DataTarget>
ELFIndexedData::initialDataTarget(va_t Slot, uint64_t Size,
                                  va_t OwnerVA) const {
  const unsigned Width = Image.getPointerSize();
  if (!Image.numbersAreAddresses() || (Width != 4 && Width != 8) ||
      !sectionAnchorOwner(Slot, Slot, Width, OwnerVA) ||
      Image.getSectionFor(Slot)->Type != llvm::ELF::SHT_PROGBITS ||
      Image.hasBytePatchIn(Slot, Width) ||
      hasConflictingFixups(Image, Slot, Width, /*Pointer=*/false))
    return std::nullopt;
  const auto *Bytes = mappedBytes(Image, Slot, Width, /*Immutable=*/false);
  if (!Bytes)
    return std::nullopt;
  const va_t Target = readPtr(Bytes, Width == 8, archLittleEndian(Image.Arch));
  const auto Owner = sectionAnchorOwner(Target, Target, Size, InvalidVA);
  if (!Owner || Image.hasBytePatchIn(Target, Size))
    return std::nullopt;
  const auto Type = Image.getSectionFor(Target)->Type;
  if (Type != llvm::ELF::SHT_PROGBITS && Type != llvm::ELF::SHT_NOBITS)
    return std::nullopt;
  return DataTarget{Target, *Owner};
}

std::optional<ELFIndexedData::Array>
ELFIndexedData::relativeArray(va_t Table, uint64_t Count, va_t OwnerVA) const {
  constexpr auto Word = sizeof(int32_t);
  if (Count < 2 || Count > limits::kMaxRelativeTableSpanBytes / Word)
    return std::nullopt;
  const auto Storage = readOnlyOwner(Table, Count * Word);
  if (!Storage || (OwnerVA != InvalidVA && *Storage != OwnerVA))
    return std::nullopt;
  const auto Bytes = readImmutableImageBytes(Image, Table, Count * Word);
  if (!Bytes)
    return std::nullopt;
  const auto Offset = [&](size_t I) -> int64_t {
    return std::bit_cast<int32_t>(
        llvm::support::endian::read32le(Bytes->data() + I * Word));
  };
  const int64_t First = Offset(0);
  const int64_t Stride = Offset(1) - First;
  if (Stride <= 0 ||
      uint64_t(Stride) > limits::kMaxRelativeTableSpanBytes / Count)
    return std::nullopt;
  for (size_t I = 2; I < Count; ++I)
    if (Offset(I) != First + int64_t(I) * Stride)
      return std::nullopt;

  // No storage between the two sections is needed. Rebuilding a pointer
  // from the original delta would instead depend on the linker's placement
  // of unrelated C objects.
  const va_t Base = Table + uint64_t(First);
  const uint64_t Size = Count * Stride;
  if ((First < 0) != (Base < Table))
    return std::nullopt;
  const auto Owner = sectionAnchorOwner(Base, Base, Size, InvalidVA);
  if (!Owner || *Owner == *Storage)
    return std::nullopt;
  const auto *Sec = Image.getSectionFor(Base);
  if (!Sec || (Sec->Type != llvm::ELF::SHT_PROGBITS &&
               Sec->Type != llvm::ELF::SHT_NOBITS))
    return std::nullopt;
  if (!(Sec->VA == Base && Sec->Size == Size) &&
      Image.dataObjectSizeAt(Base) != Size)
    return std::nullopt;
  return Array{Base, uint64_t(Stride), *Owner};
}

bool ELFIndexedData::crossesObjectBoundary(va_t Address, uint64_t Size) const {
  // Adjacent symbols in one section can become independent C
  // objects. Strip leaves the physical mapping as the remaining evidence.
  std::call_once(Init, [&] {
    auto Record = [&](va_t Base, uint64_t Bytes) {
      Boundaries.push_back(Base);
      if (Bytes && Bytes <= InvalidVA - Base)
        Boundaries.push_back(Base + Bytes);
    };
    for (const Symbol &Sym : Image.Symbols)
      if (!Sym.IsFunc)
        Record(Sym.Addr, Sym.Size);
    for (const ExactDataObjectExtent &Object : Image.ExactDataObjects)
      Record(Object.Base, Object.Size);
    llvm::sort(Boundaries);
  });
  const auto Next = llvm::upper_bound(Boundaries, Address);
  return Next != Boundaries.end() && *Next - Address < Size;
}

bool supportsImmutableImageReads(const BinaryImage &Image) {
  if (Image.IsRelocatable || (Image.Format != BinaryFormat::COFF &&
                              Image.Format != BinaryFormat::ELF &&
                              Image.Format != BinaryFormat::MachO))
    return false;
  if (Image.Format == BinaryFormat::MachO &&
      (Image.MachOChainedFixupsAmbiguous ||
       (Image.MachOHasChainedFixups && Image.Bits != Bitness::Bits64)))
    return false;
  // Little-endian machines only: the readers assemble their bytes so.
  return (Image.Bits == Bitness::Bits32 &&
          (Image.Arch == Arch::X86 || Image.Arch == Arch::ARM ||
           isXtensa(Image.Arch))) ||
         (Image.Bits == Bitness::Bits64 &&
          (Image.Arch == Arch::X64 || Image.Arch == Arch::AArch64));
}

std::optional<std::vector<uint8_t>>
readImmutableImageBytes(const BinaryImage &Image, va_t Address, uint32_t Size) {
  if (!supportsImmutableImageReads(Image) ||
      Size > ::neverd::limits::loader::kMaxImageReadBytes)
    return std::nullopt;
  // A zero-length borrow still requires a valid nonnull object address.
  const uint64_t Extent = Size ? Size : 1;
  const auto *Bytes = mappedBytes(Image, Address, Extent, true);
  if (!Bytes || hasConflictingFixups(Image, Address, Extent, false))
    return std::nullopt;
  return std::vector<uint8_t>(Bytes, Bytes + Size);
}

std::optional<std::vector<uint8_t>>
readImmutableImageBytes(const BinaryImage &Image, va_t Address, uint32_t Size,
                        size_t &Work, size_t Limit) {
  if (!chargeStorageQuery(Image, Size, false, Work, Limit))
    return std::nullopt;
  return readImmutableImageBytes(Image, Address, Size);
}

bool hasImmutablePE32TableWords(const BinaryImage &Image, va_t Address,
                                const std::vector<uint32_t> &Words,
                                const std::vector<uint8_t> &CodeFields,
                                size_t &Work, size_t Limit) {
  if (Words.empty() || Words.size() != CodeFields.size() ||
      Words.size() > limits::loader::kMaxImageReadBytes / 4 ||
      Address > UINT32_MAX ||
      Words.size() > (uint64_t(UINT32_MAX) + 1 - Address) / 4)
    return false;
  const auto Size = uint32_t(Words.size() * 4);
  if (!chargeStorageQuery(Image, Size, false, Work, Limit, Address))
    return false;
  // Operand records can be wider than a pointer. Include their full
  // predecessor window in addition to the ordinary data-slot scans.
  const size_t Extra =
      Words.size() * 3 +
      std::min<size_t>(Image.DataAddressRelocOperands.size(), UINT8_MAX) +
      std::min<size_t>(Image.CodeAddressRelocOperands.size(), UINT8_MAX) +
      2 * std::bit_width(Image.MachOAuthenticatedPointers.size()) + 1 +
      std::min<size_t>(Image.MachOAuthenticatedPointers.size(),
                       uint64_t(Size) + 3);
  if (Extra > Limit - std::min(Work, Limit)) {
    Work = Limit;
    return false;
  }
  Work += Extra;
  const auto *Bytes = mappedBytes(Image, Address, Size, true);
  if (!Bytes)
    return false;
  PE32TableFixups Table{Address, CodeFields,
                        std::vector<uint8_t>(Words.size())};
  if (hasConflictingFixups(Image, Address, Size, false, false, false, false,
                           RequiredBaseFixup::None, &Table) ||
      Table.BaseFixups != CodeFields)
    return false;
  size_t Pointers = 0;
  for (size_t I = 0; I < Words.size(); ++I) {
    if (llvm::support::endian::read32le(Bytes + I * 4) != Words[I])
      return false;
    Pointers += CodeFields[I];
  }
  return Pointers == Table.Normalized;
}

std::optional<std::vector<uint8_t>>
readInitialImageBytes(const BinaryImage &Image, va_t Address, uint32_t Size) {
  const bool LinkedI386 = Image.Arch == Arch::X86 &&
                          Image.Bits == Bitness::Bits32 &&
                          supportedPEImage(Image);
  if ((!supportedImage(Image) && !LinkedI386) || !Size ||
      Size > ::neverd::limits::loader::kMaxImageReadBytes)
    return std::nullopt;
  const auto *Bytes = mappedBytes(Image, Address, Size, false);
  if (!Bytes || hasConflictingFixups(Image, Address, Size, false))
    return std::nullopt;
  return std::vector<uint8_t>(Bytes, Bytes + Size);
}

std::optional<std::vector<uint8_t>>
coff_loader::PE32ProcessEntryData::read(va_t Address, uint32_t Size,
                                        size_t &Work, size_t Limit) const {
  if (!Size || Size > limits::loader::kMaxImageReadBytes ||
      Address < Image->Base || Address > uint64_t{UINT32_MAX} + 1 - Size)
    return std::nullopt;
  const uint64_t RVA = Address - Image->Base;
  const size_t Cost = std::bit_width(Writes.size()) + Image->Imports.size() + 1;
  if (Cost > Limit - std::min(Work, Limit)) {
    Work = Limit;
    return std::nullopt;
  }
  Work += Cost;
  const auto It = std::lower_bound(
      Writes.begin(), Writes.end(), RVA,
      [](const auto &Range, uint64_t Begin) { return Range.second <= Begin; });
  if ((It != Writes.end() && It->first < RVA + Size) ||
      !chargeStorageQuery(*Image, Size, false, Work, Limit, Address) ||
      llvm::any_of(Image->Imports,
                   [&](const Import &I) {
                     return overlaps(Address, Size, I.IATAddr, 4);
                   }) ||
      hasConflictingFixups(*Image, Address, Size, false))
    return std::nullopt;
  const auto *Bytes = mappedBytes<false>(*Image, Address, Size, false);
  const auto *Segment = Image->getSegmentFor(Address);
  if (!Bytes || !Segment || Segment == &Image->Segments.back() ||
      Segment->isExecutable())
    return std::nullopt;
  const uint64_t Offset = Address - Segment->VA;
  const size_t FileBytes =
      Offset < Segment->FileSz
          ? std::min<uint64_t>(Size, Segment->FileSz - Offset)
          : 0;
  if (!std::all_of(Bytes + FileBytes, Bytes + Size,
                   [](uint8_t Byte) { return Byte == 0; }))
    return std::nullopt;
  return std::vector<uint8_t>(Bytes, Bytes + Size);
}

std::optional<std::vector<uint8_t>>
readImmutableCodeBytes(const BinaryImage &Image, va_t Address, uint32_t Size) {
  if (!supportedImmutableCodeImage(Image) || !Size ||
      Size > ::neverd::limits::loader::kMaxImageReadBytes)
    return std::nullopt;
  const auto *Bytes = mappedBytes(Image, Address, Size, true, true);
  if (!Bytes || hasConflictingFixups(Image, Address, Size, false))
    return std::nullopt;
  return std::vector<uint8_t>(Bytes, Bytes + Size);
}

namespace {
bool chargeScalarRead(const BinaryImage &Image, uint32_t Size,
                      size_t *RemainingWork) {
  if (RemainingWork) {
    size_t Available = *RemainingWork;
    // Charge inventories even when a mapping/fixup check could return early.
    // This bounds cold queries independently of which record happens to match
    // and includes the ordered indices used by the pointer-candidate check.
    for (size_t Work :
         {size_t{1} + Size,
          Image.Sections.size(),
          Image.Segments.size(),
          Image.ELFMetadata ? Image.ELFMetadata->ProgramHeaders.size()
                            : size_t{0},
          Image.ARMCodeRegions.size(),
          Image.Arch == Arch::ARM ? Image.BytePatchRanges.size() : size_t{0},
          Image.Relocations.size(),
          Image.BaseRelocations.size(),
          Image.RuntimeCallablePointerSlots.size(),
          Image.CodePtrRelocSlots.size(),
          Image.MachOAuthenticatedPointers.size(),
          Image.DataPtrRelocSlots.size(),
          Image.DataPtrRelocTargetOwners.size(),
          Image.RelCodeRelocSlots.size(),
          Image.RelDataPtrRelocSlots.size(),
          Image.MachOResolvedChainedPointerSlots.size(),
          Image.ConflictingImportStorageSlots.size(),
          Image.ImportPtrSlots.size(),
          Image.ImportStorageSlots.size(),
          Image.DyldBindSlots.size(),
          Image.IndirectFunctionSlots.size(),
          Image.ObjCSourceReferences.size(),
          Image.DataAddressRelocOperands.size(),
          Image.CodeAddressRelocOperands.size(),
          Image.RelocDataAddrs.size(),
          Image.WritableRelocDataAddrs.size(),
          Image.RodataAnchorSeg.size(),
          Image.CodeRefTargets.size()}) {
      if (Work > Available)
        return false;
      Available -= Work;
    }
    // Pointer-candidate checks can query section/segment ownership for each
    // segment end. Reserve those nested inventories without overflowing.
    if (Size == Image.getPointerSize())
      for (size_t Inventory : {Image.Sections.size(), Image.Segments.size()}) {
        if (Inventory && Image.Segments.size() > Available / Inventory)
          return false;
        Available -= Inventory * Image.Segments.size();
      }
    *RemainingWork = Available;
  }
  return true;
}

/// The scalar readers' common body. KeepAddresses returns a pointer-width
/// value that may be an image address instead of refusing it.
std::optional<uint64_t> readImmutableScalar(const BinaryImage &Image,
                                            va_t Address, uint32_t Size,
                                            size_t *RemainingWork,
                                            bool KeepAddresses) {
  if (!Size || Size > sizeof(uint64_t) || !supportsImmutableImageReads(Image))
    return std::nullopt;
  if (!chargeScalarRead(Image, Size, RemainingWork))
    return std::nullopt;
  auto Bytes = readImmutableImageBytes(Image, Address, Size);
  // A real LOAD may read scalar constants placed among instructions. Keep
  // the code reader's exact permissions, mapping and no-fixup requirements.
  if (!Bytes)
    Bytes = readImmutableCodeBytes(Image, Address, Size);
  if (!Bytes)
    return KeepAddresses ? readARMBranchWord(Image, Address, Size)
                         : std::nullopt;
  uint64_t Bits = 0;
  for (unsigned I = 0; I < Size; ++I)
    Bits |= uint64_t{(*Bytes)[I]} << (I * 8);
  if (!KeepAddresses && Size == Image.getPointerSize() &&
      Image.isPotentiallyRelocatableAddress(Bits))
    return std::nullopt;
  return Bits;
}
} // namespace

std::optional<uint64_t> readImmutableImageScalar(const BinaryImage &Image,
                                                 va_t Address, uint32_t Size,
                                                 size_t *RemainingWork) {
  return readImmutableScalar(Image, Address, Size, RemainingWork,
                             /*KeepAddresses=*/false);
}

std::optional<uint64_t> readImmutableBranchScalar(const BinaryImage &Image,
                                                  va_t Address, uint32_t Size,
                                                  size_t *RemainingWork) {
  return readImmutableScalar(Image, Address, Size, RemainingWork,
                             Image.LoadsAtLinkAddress);
}

std::optional<MIPSGOTPageBinding> mipsGOTPageBinding(const BinaryImage &Image,
                                                     va_t Slot) {
  if (!mips::hasClassicProcedureMode(Image) || !Image.MIPS->PICGP ||
      !std::binary_search(Image.MIPS->UnmappedGOTPageSlots.begin(),
                          Image.MIPS->UnmappedGOTPageSlots.end(), Slot))
    return std::nullopt;
  const unsigned Width = Image.getPointerSize();
  if ((Width != 4 && Width != 8) || Slot % Width)
    return std::nullopt;
  const auto *GOT = Image.getSectionFor(Slot);
  if (!GOT || GOT->Name != section_names::elf::Got || !GOT->isWritable() ||
      GOT->isExecutable() || GOT->Type != llvm::ELF::SHT_PROGBITS ||
      Image.readOnlyAfterRelocations(Slot, Width) ||
      Image.hasBytePatchIn(GOT->VA, GOT->Size))
    return std::nullopt;
  const auto *Raw = mappedBytes(Image, Slot, Width, /*Immutable=*/false);
  if (!Raw)
    return std::nullopt;
  const va_t Page = readPtr(Raw, Width == 8, archLittleEndian(Image.Arch));
  constexpr uint64_t HalfPage = uint64_t{1} << 15;
  if (!Page || (Page & (2 * HalfPage - 1)) || Image.getSegmentFor(Page))
    return std::nullopt;

  // A signed low half can name several objects. Reject competing
  // mappings and leave the GOT itself outside the data that a computed
  // address may reach. A nonzero aligned page leaves room at both ends.
  const va_t Begin = Page - HalfPage;
  const auto *Storage = Image.getSegmentFor(Slot);
  if (!Storage || Storage->isExecutable() || !Storage->isWritable() ||
      !Storage->isReadable() || Storage->Data.size() != Storage->Size ||
      Storage->VA < Begin ||
      !rangeInBounds(Storage->VA - Begin, Storage->Size, 2 * HalfPage))
    return std::nullopt;
  for (const auto &Other : Image.Segments)
    if (&Other != Storage &&
        overlaps(Begin, 2 * HalfPage, Other.VA, Other.Size))
      return std::nullopt;
  const auto *Data = Image.getSectionFor(Storage->VA);
  if (!Data || Data->VA != Storage->VA || !Data->isWritable() ||
      Data->isExecutable() || Data->Size > GOT->VA - Storage->VA ||
      Image.hasBytePatchIn(Data->VA, Data->Size) ||
      Image.readOnlyAfterRelocations(Data->VA, Data->Size) ||
      (Data->Type != llvm::ELF::SHT_PROGBITS &&
       Data->Type != llvm::ELF::SHT_NOBITS) ||
      hasConflictingFixups(Image, Slot, Width, false, false, false, false,
                           RequiredBaseFixup::MIPSGOT))
    return std::nullopt;
  return MIPSGOTPageBinding{Data->VA, Data->Size,
                            static_cast<int64_t>(Page - Data->VA)};
}

std::optional<va_t> readImmutableMIPSGOTPage(const BinaryImage &Image,
                                             va_t Slot, size_t *RemainingWork) {
  if (!Image.isELF() || !Image.numbersAreAddresses() ||
      !mips::hasClassicProcedureMode(Image) || !Image.MIPS->PICGP)
    return std::nullopt;
  const unsigned Width = Image.getPointerSize();
  if ((Width != sizeof(uint32_t) && Width != sizeof(uint64_t)) || Slot % Width)
    return std::nullopt;
  const auto &Unmapped = Image.MIPS->UnmappedGOTPageSlots;
  if (RemainingWork) {
    size_t Available = *RemainingWork;
    for (size_t Work : {Image.BytePatchRanges.size(), Unmapped.size()}) {
      if (Work > Available)
        return std::nullopt;
      Available -= Work;
    }
    if (!chargeScalarRead(Image, Width, &Available))
      return std::nullopt;
    *RemainingWork = Available;
  }
  const auto [Table, Bytes] = elf_loader::detail::staticMIPSGOT(Image);
  if (!Table || !Table->contains(Slot) || Slot - Table->VA < 2 * Width ||
      (Slot - Table->VA) % Width ||
      Image.hasBytePatchIn(Table->VA, Table->Size))
    return std::nullopt;
  const auto *Raw = mappedBytes(Image, Slot, Width, /*Immutable=*/true);
  if (!Raw || Raw != Bytes + (Slot - Table->VA))
    return std::nullopt;
  const va_t Page = readPtr(Raw, Width == 8, archLittleEndian(Image.Arch));
  if (!Page || (Page & 0xffff))
    return std::nullopt;
  // Only the loader's own exact data slot may occupy this word. The
  // unallocated page case has no pointer fixup and needs a signed offset.
  const bool Mapped = Image.getSegmentFor(Page) != nullptr;
  if (Mapped) {
    const auto Owner = Image.DataPtrRelocTargetOwners.find(Slot);
    if (!Image.DataPtrRelocSlots.count(Slot) ||
        Owner == Image.DataPtrRelocTargetOwners.end() ||
        !Image.relocatedTargetBelongsToOwner(Page, Owner->second))
      return std::nullopt;
  } else if (!std::binary_search(Unmapped.begin(), Unmapped.end(), Slot))
    return std::nullopt;
  if (hasConflictingFixups(Image, Slot, Width, /*Pointer=*/Mapped, false, false,
                           false, RequiredBaseFixup::MIPSGOT))
    return std::nullopt;
  return Page;
}

std::optional<uint32_t> readMIPS16LiteralWord(const BinaryImage &Image,
                                              va_t Address) {
  if (Image.Format != BinaryFormat::ELF || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits32 || !isMIPSO32(Image.Arch) || !Image.MIPS ||
      !Image.MIPS->HasMIPS16 || (Address & 3))
    return std::nullopt;
  const auto *Bytes =
      mappedBytes(Image, Address, 4, true, Image.isCodeAddress(Address));
  if (!Bytes || hasConflictingFixups(Image, Address, 4, false))
    return std::nullopt;
  const auto Value = archLittleEndian(Image.Arch)
                         ? llvm::support::endian::read32le(Bytes)
                         : llvm::support::endian::read32be(Bytes);
  if (Image.isPotentiallyRelocatableAddress(Value) ||
      ((Value & 1) && Image.isPotentiallyRelocatableAddress(Value & ~1u)))
    return std::nullopt;
  return Value;
}

bool isFileBackedCodeImageRange(const BinaryImage &Image, va_t Address,
                                uint32_t Size) {
  return supportsImmutableImageReads(Image) && Size &&
         Size <= ::neverd::limits::loader::kMaxImageReadBytes &&
         mappedBytes(Image, Address, Size, false, true);
}

namespace {
using PE32CodeFixup = read_only_detail::PE32CodeFixup;

template <typename Visitor>
bool visitPE32CodeFixups(
    const BinaryImage &Image, Visitor Visit,
    const std::optional<ExceptionAddressRange> &Range = std::nullopt) {
  using Kind = PE32CodeFixup::Kind;
  const auto Ordered = [&](const auto &Items, uint64_t Width, auto Key,
                           auto Make) {
    const va_t First =
        Range && Range->Begin >= Width - 1 ? Range->Begin - (Width - 1) : 0;
    auto It = Range ? Items.lower_bound(First) : Items.begin();
    for (; It != Items.end() && (!Range || Key(*It) < Range->End); ++It)
      if (!Visit(Make(*It)))
        return false;
    return true;
  };
  const auto NonPadding = [&](const PE32CodeFixup &Fixup) {
    return (Fixup.Type == Kind::Base && !Fixup.BaseType) || Visit(Fixup);
  };
  // Full indexes retain their original collection order before sorting, so
  // equal-address conflicts retain the same per-record query charges.
  if (Range ? !visitVectorFixups(Image, NonPadding, Range)
            : !visitStaticVectorFixups(Image, NonPadding))
    return false;
  for (const auto *Fields :
       {&Image.CodeAddressRelocOperands, &Image.DataAddressRelocOperands})
    if (!Ordered(
            *Fields, UINT8_MAX, [](const auto &Item) { return Item.first; },
            [](const auto &Item) {
              return PE32CodeFixup{Kind::Operand, Item.first, Item.second.Width,
                                   0, &Item.second};
            }))
      return false;
  for (const auto *Slots :
       {&Image.CodePtrRelocSlots, &Image.DataPtrRelocSlots,
        &Image.RelCodeRelocSlots, &Image.RelDataPtrRelocSlots})
    if (!Ordered(
            *Slots, 4, [](va_t Slot) { return Slot; },
            [](va_t Slot) { return PE32CodeFixup{Kind::Forbidden, Slot, 4}; }))
      return false;
  return Range || visitRuntimeFixups(Image, Visit);
}

template <typename FixupQuery>
std::optional<std::vector<uint8_t>>
readPE32CodeBytes(const BinaryImage &Image, va_t Address, uint32_t Size,
                  const std::vector<va_t> &AbsoluteOperands, FixupQuery Query,
                  bool RequireRelocations = false,
                  const uint8_t *Mapped = nullptr) {
  if (Image.Format != BinaryFormat::COFF || Image.IsRelocatable ||
      Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 || !Size ||
      Size > ::neverd::limits::loader::kMaxImageReadBytes ||
      Address > UINT32_MAX || Size > uint64_t(UINT32_MAX) + 1 - Address)
    return std::nullopt;
  const auto *Bytes =
      Mapped ? Mapped : mappedBytes(Image, Address, Size, true, true);
  if (!Bytes)
    return std::nullopt;
  std::set<va_t> Operands;
  for (va_t Operand : AbsoluteOperands)
    if (Operand < Address || Operand - Address > Size ||
        Size - (Operand - Address) < 4 || !Operands.insert(Operand).second)
      return std::nullopt;
  for (auto It = Operands.begin(); It != Operands.end(); ++It)
    if (It != Operands.begin() && *It - *std::prev(It) < 4)
      return std::nullopt;
  std::set<va_t> Relocated;
  std::set<va_t> FieldSlots;
  if (!Query([&](const PE32CodeFixup &Fixup) {
        if (!overlaps(Address, Size, Fixup.Address, Fixup.Width))
          return true;
        using Kind = PE32CodeFixup::Kind;
        if (Fixup.Type == Kind::Base)
          return Fixup.BaseType == llvm::COFF::IMAGE_REL_BASED_HIGHLOW &&
                 Operands.count(Fixup.Address) &&
                 Relocated.insert(Fixup.Address).second;
        if (Fixup.Type == Kind::Forbidden)
          return false;
        const auto &Field = *Fixup.Field;
        if (!Operands.count(Fixup.Address) || Field.Width != 4 ||
            Field.PCRelativeFromInstructionEnd ||
            Field.Kind != RelocatedAddressFieldKind::Generic ||
            Field.TargetVA != llvm::support::endian::read32le(
                                  Bytes + (Fixup.Address - Address)))
          return false;
        FieldSlots.insert(Fixup.Address);
        return true;
      }))
    return std::nullopt;
  // Sorted indexes may visit a normalized operand before its HIGHLOW entry.
  // Both inventories still have to name exactly the same current field.
  for (va_t Slot : FieldSlots)
    if (!Relocated.count(Slot))
      return std::nullopt;
  if (RequireRelocations && Relocated != Operands)
    return std::nullopt;
  return std::vector<uint8_t>(Bytes, Bytes + Size);
}
} // namespace

std::optional<std::vector<uint8_t>>
readImmutablePE32CodeBytes(const BinaryImage &Image, va_t Address,
                           uint32_t Size,
                           const std::vector<va_t> &AbsoluteOperands) {
  return readPE32CodeBytes(
      Image, Address, Size, AbsoluteOperands, [&](auto Visit) {
        // The validator has checked this extent. Ordered inventories only
        // need the overlapping window, including a wide malformed field
        // beginning before it, just as in the budgeted reader below.
        return visitPE32CodeFixups(
            Image, Visit, ExceptionAddressRange{Address, Address + Size});
      });
}

namespace {
std::optional<std::vector<uint8_t>>
readBudgetedPE32CodeBytes(const BinaryImage &Image, va_t Address, uint32_t Size,
                          const std::vector<va_t> &AbsoluteOperands,
                          size_t &Work, size_t Limit, bool RequireRelocations,
                          bool UseScopedFixups = false) {
  // The scalar storage charge already bounds mapping scans, all vector
  // inventories and the four-byte ordered slot windows used by code queries.
  const bool Indexed = UseScopedFixups && ActiveVectorFixups &&
                       &ActiveVectorFixups->Records.Image == &Image;
  if (!chargeStorageQuery(Image, Size, false, Work, Limit,
                          Indexed ? std::optional<va_t>(Address)
                                  : std::nullopt))
    return std::nullopt;
  const auto Charge = [&](size_t Amount) {
    if (Amount > Limit - std::min(Work, Limit)) {
      Work = Limit;
      return false;
    }
    Work += Amount;
    return true;
  };
  // Normalized instruction fields have an explicit uint8_t width, unlike
  // data-pointer slots. Include malformed wide fields preceding this range.
  for (size_t Count : {Image.CodeAddressRelocOperands.size(),
                       Image.DataAddressRelocOperands.size()})
    if (!Charge(
            size_t(std::min<uint64_t>(Count, uint64_t(Size) + UINT8_MAX - 1))))
      return std::nullopt;
  // Operand validation and the relocated/normalized field sets use balanced
  // trees. Successful insertions are bounded by the supplied operand count;
  // one additional conflicting entry can terminate the query.
  const size_t SetWork =
      6 * (2 * std::bit_width(AbsoluteOperands.size()) + 1) + 6;
  if (AbsoluteOperands.size() > (Limit - std::min(Work, Limit)) / SetWork) {
    Work = Limit;
    return std::nullopt;
  }
  if (!Charge(AbsoluteOperands.size() * SetWork) || !Charge(SetWork))
    return std::nullopt;
  return readPE32CodeBytes(
      Image, Address, Size, AbsoluteOperands,
      [&](auto Visit) {
        return visitPE32CodeFixups(
            Image, Visit, ExceptionAddressRange{Address, Address + Size});
      },
      RequireRelocations);
}
} // namespace

std::optional<std::vector<uint8_t>> readRelocatedPE32CodeBytes(
    const BinaryImage &Image, va_t Address, uint32_t Size,
    const std::vector<va_t> &AbsoluteOperands, size_t &Work, size_t Limit) {
  return readBudgetedPE32CodeBytes(Image, Address, Size, AbsoluteOperands, Work,
                                   Limit, true);
}

std::optional<std::vector<uint8_t>> readIndexedRelocatedPE32CodeBytes(
    const BinaryImage &Image, va_t Address, uint32_t Size,
    const std::vector<va_t> &AbsoluteOperands, size_t &Work, size_t Limit) {
  return readBudgetedPE32CodeBytes(Image, Address, Size, AbsoluteOperands, Work,
                                   Limit, true, true);
}

std::optional<std::vector<uint8_t>> readImmutablePE32CodeBytes(
    const BinaryImage &Image, va_t Address, uint32_t Size,
    const std::vector<va_t> &AbsoluteOperands, size_t &Work, size_t Limit) {
  return readBudgetedPE32CodeBytes(Image, Address, Size, AbsoluteOperands, Work,
                                   Limit, false);
}

bool IndexedPE32CodeBytes::charge(size_t Amount) {
  if (Amount > Limit - std::min(Work, Limit)) {
    Work = Limit;
    Valid = false;
    return false;
  }
  Work += Amount;
  return true;
}

IndexedPE32CodeBytes::IndexedPE32CodeBytes(const BinaryImage &Image,
                                           size_t &Work, size_t Limit)
    : Image(Image), Work(Work), Limit(Limit) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || Image.IsRelocatable)
    return;
  const size_t Count =
      Image.BaseRelocations.size() + Image.Relocations.size() +
      Image.CodeAddressRelocOperands.size() +
      Image.DataAddressRelocOperands.size() + Image.CodePtrRelocSlots.size() +
      Image.DataPtrRelocSlots.size() + Image.RelCodeRelocSlots.size() +
      Image.RelDataPtrRelocSlots.size() +
      Image.RuntimeCallablePointerSlots.size();
  size_t SortWork = 2;
  for (size_t N = Count; N > 1; N = N / 2 + N % 2)
    ++SortWork;
  if (Count > (Limit - std::min(Work, Limit)) / SortWork) {
    Work = Limit;
    return;
  }
  if (!charge(Count * SortWork))
    return;
  const bool Retain = ActiveVectorFixups &&
                      &ActiveVectorFixups->Records.Image == &Image &&
                      Count <= limits::loader::kMaxReadOnlyVectorFixups;
  if (Retain && ActiveVectorFixups->CodeFixups) {
    Index = ActiveVectorFixups->CodeFixups;
    Valid = true;
    return;
  }
  auto Built = std::make_shared<read_only_detail::PE32CodeFixupIndex>();
  Built->Entries.reserve(Count);
  visitPE32CodeFixups(Image, [&](const PE32CodeFixup &Fixup) {
    Built->MaximumWidth = std::max(Built->MaximumWidth, Fixup.Width);
    Built->Entries.push_back(Fixup);
    return true;
  });
  std::sort(Built->Entries.begin(), Built->Entries.end(),
            [](const auto &A, const auto &B) { return A.Address < B.Address; });
  Index = std::move(Built);
  if (Retain)
    ActiveVectorFixups->CodeFixups = Index;
  Valid = true;
}

std::optional<std::vector<uint8_t>>
IndexedPE32CodeBytes::read(va_t Address, uint32_t Size,
                           const std::vector<va_t> &AbsoluteOperands,
                           bool RequireRelocations) {
  if (!Valid || !Size || Address > UINT32_MAX ||
      Size > uint64_t(UINT32_MAX) + 1 - Address ||
      !charge(1 + Size + AbsoluteOperands.size()))
    return std::nullopt;
  const uint8_t *Mapped = nullptr;
  if (MappedData && Address >= MappedBegin && Address + Size <= MappedEnd)
    Mapped = MappedData + (Address - MappedBegin);
  else {
    if (!charge(3 * (Image.Segments.size() + Image.Sections.size()) + 1))
      return std::nullopt;
    const auto *Section = Image.getSectionFor(Address);
    if (Section) {
      const uint64_t Extent = std::min(Section->Size, Section->FileSz);
      if (Extent && Extent <= UINT32_MAX && Section->VA <= UINT32_MAX &&
          Extent <= uint64_t(UINT32_MAX) + 1 - Section->VA &&
          Address >= Section->VA && Address + Size <= Section->VA + Extent) {
        // Validate the complete mapped interval once. Ambiguous or partial
        // mappings fall back to the same per-instruction ownership checks.
        if (const auto *Data =
                mappedBytes(Image, Section->VA, uint32_t(Extent), true, true)) {
          MappedData = Data;
          MappedBegin = Section->VA;
          MappedEnd = MappedBegin + Extent;
          Mapped = Data + (Address - MappedBegin);
        }
      }
    }
    if (!Mapped &&
        !charge(2 * (Image.Segments.size() + Image.Sections.size()) + 1))
      return std::nullopt;
  }
  return readPE32CodeBytes(
      Image, Address, Size, AbsoluteOperands,
      [&](auto Visit) {
        const auto &Fixups = Index->Entries;
        const uint8_t MaximumWidth = Index->MaximumWidth;
        const va_t First =
            Address >= MaximumWidth - 1 ? Address - (MaximumWidth - 1) : 0;
        // Sequential and nearby instructions usually share a fixup-free
        // interval. Verify both bounds of the cached lower_bound.
        if (FixupCursor < Fixups.size() && Fixups[FixupCursor].Address < First)
          ++FixupCursor;
        if ((FixupCursor && Fixups[FixupCursor - 1].Address >= First) ||
            (FixupCursor < Fixups.size() &&
             Fixups[FixupCursor].Address < First)) {
          if (!charge(std::bit_width(Fixups.size()) + 1))
            return false;
          FixupCursor =
              size_t(std::lower_bound(
                         Fixups.begin(), Fixups.end(), First,
                         [](const auto &F, va_t A) { return F.Address < A; }) -
                     Fixups.begin());
        }
        if (!charge(3))
          return false;
        auto It = Fixups.begin() + FixupCursor;
        for (; It != Fixups.end() && It->Address < Address + Size; ++It)
          if (!charge(1) || !Visit(*It))
            return false;
        return true;
      },
      RequireRelocations, Mapped);
}

std::optional<uint64_t> readImmutableChainedImageValue(const BinaryImage &Image,
                                                       va_t Address) {
  if (!supportedImage(Image) || !Image.MachOHasChainedFixups ||
      !Image.MachOResolvedChainedPointerSlots.count(Address))
    return std::nullopt;
  const auto *Bytes = mappedBytes(Image, Address, 8, true);
  if (!Bytes || hasConflictingFixups(Image, Address, 8, true))
    return std::nullopt;
  return llvm::support::endian::read64le(Bytes);
}

bool isImagePointerBitPattern(const BinaryImage &Image, uint64_t Bits,
                              uint16_t Width) {
  return Bits && Width == (Image.is64Bit() ? 8 : 4) &&
         Image.getSectionFor(Bits);
}

namespace {
template <bool FileBacked>
bool writableDataRange(const BinaryImage &Image, va_t Address, uint32_t Size) {
  if (!Size || Size > ::neverd::limits::loader::kMaxImageReadBytes ||
      !mappedBytes<FileBacked>(Image, Address, Size, false))
    return false;
  const auto *Section = Image.getSectionFor(Address);
  const auto *Segment = Image.getSegmentFor(Address);
  return Section->isWritable() && !Section->isExecutable() &&
         Segment->isWritable() && !Segment->isExecutable() &&
         !Segment->ReadOnlyAfterRelocations;
}
} // namespace

bool isFileBackedWritableImageRange(const BinaryImage &Image, va_t Address,
                                    uint32_t Size) {
  return (supportedImage(Image) || supportedPEImage(Image)) &&
         writableDataRange<true>(Image, Address, Size);
}

bool isMappedWritablePE32DataRange(const BinaryImage &Image, va_t Address,
                                   uint32_t Size) {
  return supportedPEImage(Image) && Image.Arch == Arch::X86 &&
         Image.Bits == Bitness::Bits32 && !Image.IsRelocatable &&
         writableDataRange<false>(Image, Address, Size);
}

namespace {
bool immutableLocalCodeTarget(const BinaryImage &Image, va_t Target) {
  return Image.Arch != Arch::ARM &&
         (Image.Arch != Arch::AArch64 || Target % 4 == 0) &&
         Image.hasAuthenticatedFunctionEntryAt(Target) &&
         !Image.findImportStubAt(Target) &&
         readImmutableCodeBytes(Image, Target,
                                Image.Arch == Arch::AArch64 ? 4 : 1)
             .has_value();
}

std::optional<va_t> readResolvedPointer(const BinaryImage &Image, va_t Address,
                                        bool Immutable,
                                        bool SelectorReference = false) {
  if (!supportedImage(Image) || !Image.DataPtrRelocSlots.count(Address) ||
      (Image.MachOHasChainedFixups &&
       !Image.MachOResolvedChainedPointerSlots.count(Address)))
    return std::nullopt;
  const auto Owner = Image.DataPtrRelocTargetOwners.find(Address);
  const auto *Bytes = mappedBytes(Image, Address, 8, Immutable);
  if (!Bytes || Owner == Image.DataPtrRelocTargetOwners.end() ||
      hasConflictingFixups(Image, Address, 8, true, false, SelectorReference))
    return std::nullopt;
  const auto Target = llvm::support::endian::read64le(Bytes);
  if (!mappedBytes(Image, Target, 1, false) ||
      Image.getSectionFor(Target)->VA != Owner->second)
    return std::nullopt;
  return Target;
}
std::optional<va_t> readImmutablePEPointerStorage(const BinaryImage &Image,
                                                  va_t Address, bool Code,
                                                  bool ExecutableSlot = false) {
  if (supportedPEImage(Image)) {
    const unsigned Width = Image.getPointerSize();
    const auto &Slots =
        Code ? Image.CodePtrRelocSlots : Image.DataPtrRelocSlots;
    if ((Width != 4 && Width != 8) || !Slots.count(Address))
      return std::nullopt;
    const auto *Bytes =
        mappedBytes(Image, Address, Width, true, ExecutableSlot);
    const auto Owner = Image.DataPtrRelocTargetOwners.find(Address);
    if (!Bytes || (!Code && Owner == Image.DataPtrRelocTargetOwners.end()) ||
        hasConflictingFixups(Image, Address, Width, !Code, false, false, Code,
                             RequiredBaseFixup::PE))
      return std::nullopt;
    const uint64_t Target = Width == 8 ? llvm::support::endian::read64le(Bytes)
                                       : llvm::support::endian::read32le(Bytes);
    if (!mappedBytes(Image, Target, 1, false, Code) ||
        (!Code && Image.getSectionFor(Target)->VA != Owner->second))
      return std::nullopt;
    return Target;
  }
  return std::nullopt;
}

std::optional<va_t> readPEJumpTableStorage(const BinaryImage &Image,
                                           va_t Address, size_t *Work,
                                           size_t Limit) {
  const auto Target = readImmutablePEPointerStorage(
      Image, Address, true, Image.isCodeAddress(Address));
  const unsigned InstructionBytes = Image.Arch == Arch::AArch64 ? 4 : 1;
  if (!Target || *Target % InstructionBytes ||
      (Work && !chargeStorageQuery(Image, InstructionBytes, false, *Work, Limit,
                                   *Target)) ||
      !readImmutableCodeBytes(Image, *Target, InstructionBytes))
    return std::nullopt;
  return Target;
}
} // namespace

std::optional<va_t>
readImmutablePE32CodePointerStorage(const BinaryImage &Image, va_t Address) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || Image.Base > UINT32_MAX ||
      Address > UINT32_MAX - 3)
    return std::nullopt;
  const auto Target = readImmutablePEPointerStorage(Image, Address, true);
  if (!Target || !readImmutableCodeBytes(Image, *Target, 1))
    return std::nullopt;
  return Target;
}

std::optional<va_t>
readImmutablePE32CodePointerStorage(const BinaryImage &Image, va_t Address,
                                    size_t &Work, size_t Limit) {
  if (!chargeStorageQuery(Image, 4, true, Work, Limit))
    return std::nullopt;
  return readImmutablePE32CodePointerStorage(Image, Address);
}

std::optional<va_t> readImmutablePE32JumpTableTarget(const BinaryImage &Image,
                                                     va_t Address, size_t &Work,
                                                     size_t Limit) {
  const bool Indexed =
      ActiveVectorFixups && &ActiveVectorFixups->Records.Image == &Image;
  if (Image.Base > UINT32_MAX || Address > UINT32_MAX - 3 ||
      !chargeStorageQuery(Image, 4, true, Work, Limit,
                          Indexed ? std::optional<va_t>(Address)
                                  : std::nullopt))
    return std::nullopt;
  for (unsigned I = 0; I != 2; ++I)
    for (size_t Count : {Image.Sections.size(), Image.Segments.size()}) {
      if (Count > Limit - std::min(Work, Limit)) {
        Work = Limit;
        return std::nullopt;
      }
      Work += Count;
    }
  // Select the storage role without relaxing either reader's mapping/fixup
  // policy; the additional owner lookup is prepaid above.
  return readPEJumpTableStorage(Image, Address, Indexed ? &Work : nullptr,
                                Limit);
}

std::optional<uint32_t> readImmutablePEDataRVA(const BinaryImage &Image,
                                               va_t Address) {
  if (Image.Bits != Bitness::Bits64 || !supportedPEImage(Image) ||
      !Image.PEHeaderBytes || Image.imageBaseOffset(Address))
    return std::nullopt;
  const auto Bytes = readImmutableImageBytes(Image, Address, sizeof(uint32_t));
  if (!Bytes)
    return std::nullopt;
  const uint32_t RVA = llvm::support::endian::read32le(Bytes->data());
  if (RVA < Image.PEHeaderBytes || RVA >= InvalidVA - Image.Base)
    return std::nullopt;
  // Only the distance needs file-backed immutable bytes. The destination
  // may be writable and can lie in the zero-filled tail of a section.
  const va_t Target = Image.Base + RVA;
  if (!mappedBytes<false>(Image, Target, 1, false) ||
      Image.getSectionFor(Target)->isExecutable() ||
      Image.getSegmentFor(Target)->isExecutable())
    return std::nullopt;
  return RVA;
}

std::optional<va_t> readImmutablePE64JumpTableTarget(const BinaryImage &Image,
                                                     va_t Address) {
  if (Image.Bits != Bitness::Bits64 || !supportedPEImage(Image))
    return std::nullopt;
  return readPEJumpTableStorage(Image, Address, nullptr, 0);
}

std::optional<va_t> readImmutableImagePointer(const BinaryImage &Image,
                                              va_t Address) {
  if (supportedPEImage(Image)) {
    // PE records HIGHLOW words in an ARM literal pool as relocated
    // instruction fields, since their slots lie in executable storage.
    // Require an exact absolute field, its unchanged bytes, and the same
    // unique fixup and data owner as for a pointer stored in .rdata.
    if (Image.Arch == Arch::ARM && Image.isCodeAddress(Address)) {
      const auto It = Image.DataAddressRelocOperands.find(Address);
      if (It == Image.DataAddressRelocOperands.end())
        return std::nullopt;
      const auto &Field = It->second;
      constexpr unsigned Word = sizeof(uint32_t);
      const auto *Bytes = mappedBytes(Image, Address, Word, true, true);
      if (!Bytes || Field.Width != Word || Field.PCRelativeFromInstructionEnd ||
          Field.Kind != RelocatedAddressFieldKind::Generic ||
          Field.EncodedValue != Field.TargetVA ||
          Field.EncodedValue != llvm::support::endian::read32le(Bytes) ||
          !mappedBytes(Image, Field.TargetVA, 1, false) ||
          Image.getSectionFor(Field.TargetVA)->VA != Field.TargetOwnerVA ||
          hasConflictingFixups(Image, Address, Word, false, false, false, false,
                               RequiredBaseFixup::PE, nullptr, true))
        return std::nullopt;
      return Field.TargetVA;
    }
    return readImmutablePEPointerStorage(Image, Address, false);
  }
  return readResolvedPointer(Image, Address, true);
}

std::optional<va_t> readImmutableImageCodePointer(const BinaryImage &Image,
                                                  va_t Address) {
  if (supportedPEImage(Image)) {
    const auto Target = readImmutablePEPointerStorage(Image, Address, true);
    if (!Target || !immutableLocalCodeTarget(Image, *Target))
      return std::nullopt;
    return Target;
  }
  if (!supportedImage(Image) || Address % 8 || !Image.MachOHasChainedFixups ||
      !Image.CodePtrRelocSlots.count(Address) ||
      !Image.MachOResolvedChainedPointerSlots.count(Address))
    return std::nullopt;
  const auto *Bytes = mappedBytes(Image, Address, 8, true);
  if (!Bytes ||
      hasConflictingFixups(Image, Address, 8, false, false, false, true))
    return std::nullopt;
  const auto Target = llvm::support::endian::read64le(Bytes);
  if (!immutableLocalCodeTarget(Image, Target))
    return std::nullopt;
  return Target;
}

namespace {
bool imageImportSlot(const BinaryImage &Image, va_t Address, bool Immutable,
                     bool ClassReference) {
  if (!supportedImage(Image) || !mappedBytes(Image, Address, 8, Immutable) ||
      hasConflictingFixups(Image, Address, 8, false, true, ClassReference))
    return false;
  const auto Bind = Image.DyldBindSlots.find(Address);
  if (Bind == Image.DyldBindSlots.end() || Bind->second.Name.empty() ||
      Bind->second.Module.empty() || Bind->second.WeakImport ||
      Bind->second.Addend ||
      !Image.isValidImportStorageSlot(Address, Bind->second.Name))
    return false;
  const auto Storage = Image.collectImportStorageSlot(Address);
  const auto Slot = Storage.Slots.find(Address);
  return !Storage.Conflicts.count(Address) && Slot != Storage.Slots.end() &&
         Slot->second.Name == Bind->second.Name && !Slot->second.Addend;
}
} // namespace

bool isImmutableImageImportSlot(const BinaryImage &Image, va_t Address) {
  return imageImportSlot(Image, Address, true, false);
}

bool isInitialImageImportSlot(const BinaryImage &Image, va_t Address) {
  return imageImportSlot(Image, Address, false, false);
}

bool isFileBackedPEImportSlot(const BinaryImage &Image, va_t Address) {
  const auto Width = Image.getPointerSize();
  if (!supportedPEImage(Image) || !Width || Address % Width ||
      (Width == 4 && Address > uint64_t(UINT32_MAX) - (Width - 1)) ||
      !mappedBytes(Image, Address, Width, false) ||
      hasConflictingFixups(Image, Address, Width, false, true))
    return false;
  const auto *Imported = Image.findImportAt(Address);
  if (!Imported || Imported->IATAddr != Address || Imported->IsDelayImport ||
      Imported->Name.empty() || Imported->Module.empty() ||
      !Image.isValidImportStorageSlot(Address, Imported->Name))
    return false;
  for (const auto &Other : Image.Imports)
    if (Other.IATAddr == Address &&
        (Other.Name != Imported->Name || Other.IsDelayImport ||
         !llvm::StringRef(Other.Module).equals_insensitive(Imported->Module)))
      return false;
  const auto Storage = Image.collectImportStorageSlot(Address);
  const auto Slot = Storage.Slots.find(Address);
  return !Storage.Conflicts.count(Address) && Slot != Storage.Slots.end() &&
         Slot->second.Name == Imported->Name && !Slot->second.Addend &&
         Slot->second.Evidence == ImportStorageEvidence::ImportDirectory;
}

std::optional<uint64_t> readImmutableImageIvarOffset(const BinaryImage &Image,
                                                     va_t Address) {
  const auto Ref = Image.ObjCSourceReferences.find(Address);
  const auto *Section = Image.getSectionFor(Address);
  if (!supportedImage(Image) || Address % 8 || !Section ||
      (Section->Type & llvm::MachO::SECTION_TYPE) != llvm::MachO::S_REGULAR ||
      Ref == Image.ObjCSourceReferences.end() ||
      Ref->second.TheKind != ObjCSourceReference::Kind::IvarOffset ||
      Ref->second.Address != Address || Ref->second.Size != 8 ||
      Ref->second.Name.empty() || Ref->second.ClassName.empty())
    return std::nullopt;
  const auto *Bytes = mappedBytes(Image, Address, 8, true);
  if (!Bytes || hasConflictingFixups(Image, Address, 8, false, false, true))
    return std::nullopt;
  return llvm::support::endian::read64le(Bytes);
}

bool isImmutableImageClassImportSlot(const BinaryImage &Image, va_t Address) {
  const auto Ref = Image.ObjCSourceReferences.find(Address);
  const auto Bind = Image.DyldBindSlots.find(Address);
  if (Address % 8 || Ref == Image.ObjCSourceReferences.end() ||
      Bind == Image.DyldBindSlots.end() || Ref->second.Address != Address ||
      Ref->second.Size != 8 || Ref->second.Name.empty() ||
      Ref->second.TheKind != ObjCSourceReference::Kind::Class ||
      Bind->second.Name != "_OBJC_CLASS_$_" + Ref->second.Name)
    return false;
  return imageImportSlot(Image, Address, true, true);
}

std::optional<va_t> readInitialImagePointer(const BinaryImage &Image,
                                            va_t Address) {
  return readResolvedPointer(Image, Address, false);
}
std::optional<va_t> readInitialImageSelectorPointer(const BinaryImage &Image,
                                                    va_t Address) {
  const auto R = Image.ObjCSourceReferences.find(Address);
  if (Image.Format != BinaryFormat::MachO || Address % 8 ||
      R == Image.ObjCSourceReferences.end() || R->second.Address != Address ||
      R->second.Size != 8 || R->second.Name.empty() ||
      R->second.TheKind != ObjCSourceReference::Kind::Selector)
    return std::nullopt;
  return readResolvedPointer(Image, Address, false, true);
}
} // namespace neverd
