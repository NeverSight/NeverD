//===- PEHeaderInitialization.cpp - Header initialization boundary -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Verify supported loader writes cannot replace PE header storage.
//===----------------------------------------------------------------------===//

#include "PEHeaderInitialization.h"

#include "PELoaderWriteRanges.h"

#include "neverd/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/COFF/PEHeaderMapping.h"
#include "neverd/loader/COFF/PEProcessEntry.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/object/PELayout.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <map>
#include <optional>
#include <vector>

namespace neverd::coff_loader {
namespace {
using namespace llvm::COFF;
using namespace llvm::object;

class HeaderInitialization {
  llvm::ArrayRef<uint8_t> Bytes;
  const PEHeaderPtrs &PE;
  PEHeaderInitializationWork &Work;
  const BinaryImage *Mapped = nullptr;
  std::map<va_t, const Import *> ImportSlots;
  size_t Remaining = limits::kMaxPEHeaderInitializationWork;
  uint64_t HeaderPages;
  std::vector<LoaderRange> Writes, Relocations;
  std::vector<LoaderProtectedRead> Reads, RelocationReads;
  llvm::SmallVector<uint64_t, 3> WriterFields;
  bool HasRelocations = false;

  bool charge(size_t Bytes, size_t Records = 0) {
    if (Bytes > Remaining || Records > Remaining - Bytes) {
      if (Mapped)
        Work.Records += Remaining;
      Remaining = 0;
      return false;
    }
    Remaining -= Bytes + Records;
    Work.Bytes += Bytes;
    Work.Records += Records;
    return true;
  }

  void protect(LoaderRange Range,
               std::optional<uint64_t> InPlaceWriter = std::nullopt) {
    Reads.push_back({Range, InPlaceWriter});
    RelocationReads.push_back({Range, std::nullopt});
  }

  bool checkWrites() {
    for (auto *Ranges : {&Writes, &Relocations}) {
      // Charge the comparison bound before sorting; allocation and visits
      // were already charged while parsing each source record.
      const size_t Count = Ranges->size();
      if (!charge(0, Count * llvm::bit_width(Count)))
        return false;
      llvm::sort(*Ranges, [](LoaderRange A, LoaderRange B) {
        return A.Begin < B.Begin;
      });
      for (size_t I = 1; I < Count; ++I)
        if ((*Ranges)[I].Begin < (*Ranges)[I - 1].End)
          return false;
    }
    const auto Preserved = [&](const auto &Destinations, const auto &Metadata) {
      for (const auto &Read : Metadata)
        if (!charge(0, llvm::bit_width(Destinations.size()) + 1) ||
            !loaderWritesPreserveRead(Destinations, Read))
          return false;
      return true;
    };
    if (!Preserved(Writes, Reads) || !Preserved(Relocations, RelocationReads))
      return false;
    // An absolute destination must move with a rebased image. A partial or
    // missing relocation cannot bound the loader write to an ordinary section.
    if (HasRelocations) {
      for (uint64_t Field : WriterFields) {
        if (!charge(0, llvm::bit_width(Relocations.size()) + 1))
          return false;
        const auto It = std::lower_bound(
            Relocations.begin(), Relocations.end(), Field,
            [](LoaderRange R, uint64_t Begin) { return R.Begin < Begin; });
        if (It == Relocations.end() || It->Begin != Field ||
            It->End != Field + (PE.Is64 ? 8 : 4))
          return false;
      }
    }
    return true;
  }

  // An ordinary section's complete file-backed suffix. No header alias,
  // overlapping virtual owner, zero-fill, or wrapped RVA may supply metadata.
  std::optional<llvm::ArrayRef<uint8_t>> span(uint64_t RVA) {
    if (RVA < HeaderPages || !charge(0, 2 * size_t(PE.NumSections)))
      return std::nullopt;
    std::optional<llvm::ArrayRef<uint8_t>> Result;
    uint64_t End = 0;
    unsigned Owners = 0;
    forEachPESection(PE, [&](const PESectionFields &S, uint16_t Index) {
      const uint64_t Size =
          std::min(getPESectionContentSize(S.VirtualSize, S.SizeOfRawData),
                   S.SizeOfRawData);
      if (RVA < S.VirtualAddress || RVA - S.VirtualAddress >= Size)
        return;
      ++Owners;
      const uint64_t Offset = RVA - S.VirtualAddress;
      const uint64_t File = uint64_t(S.PointerToRawData) + Offset;
      if (Mapped) {
        const auto &Data = Mapped->Segments[Index].Data;
        if (Size > Data.size())
          return;
        Result = llvm::ArrayRef(Data).slice(Offset, Size - Offset);
        End = uint64_t(S.VirtualAddress) + Size;
      } else if (File <= Bytes.size() && Size - Offset <= Bytes.size() - File) {
        Result = Bytes.slice(File, Size - Offset);
        End = uint64_t(S.VirtualAddress) + Size;
      }
    });
    if (Owners != 1 || !Result)
      return std::nullopt;
    unsigned Intersections = 0;
    forEachPESection(PE, [&](const PESectionFields &S, uint16_t) {
      const uint64_t Size =
          getPESectionContentSize(S.VirtualSize, S.SizeOfRawData);
      if (Size && S.VirtualAddress < End &&
          RVA < uint64_t(S.VirtualAddress) + Size)
        ++Intersections;
    });
    return Intersections == 1 ? Result : std::nullopt;
  }

  std::optional<llvm::StringRef> importName(uint32_t RVA, unsigned Prefix) {
    const auto Bytes = span(RVA);
    if (!Bytes || Prefix >= Bytes->size() || !charge(Prefix))
      return std::nullopt;
    for (size_t I = Prefix; I < Bytes->size(); ++I) {
      if (!charge(1))
        return std::nullopt;
      if (!(*Bytes)[I]) {
        if (I == Prefix)
          return std::nullopt;
        protect({RVA, uint64_t(RVA) + I + 1});
        return llvm::StringRef(
            reinterpret_cast<const char *>(Bytes->data() + Prefix), I - Prefix);
      }
    }
    return std::nullopt;
  }

  bool imports(const data_directory &D) {
    auto Data = span(D.RelativeVirtualAddress);
    if (!Data || D.Size > Data->size())
      return false;
    const uint32_t Width = PE.Is64 ? 8 : 4;
    for (uint64_t Offset = 0; Offset + 20 <= D.Size; Offset += 20) {
      if (!charge(20, 1))
        return false;
      const uint64_t At = uint64_t(D.RelativeVirtualAddress) + Offset;
      protect({At, At + 20});
      const auto *Descriptor = Data->data() + Offset;
      if (std::all_of(Descriptor, Descriptor + 20,
                      [](uint8_t Byte) { return Byte == 0; }))
        return true;
      const uint32_t Lookup = readLE<uint32_t>(Descriptor);
      const uint32_t IAT = readLE<uint32_t>(Descriptor + 16);
      if (!detail::validImportLookupSource(
              Lookup, readLE<uint32_t>(Descriptor + 4), false) ||
          !readLE<uint32_t>(Descriptor + 12) || !IAT || IAT % Width ||
          (Lookup && Lookup % Width))
        return false;
      auto Source = span(Lookup ? Lookup : IAT);
      auto Destination = span(IAT);
      if (!Source || !Destination)
        return false;
      std::optional<llvm::StringRef> Module;
      if (Mapped) {
        Module = importName(readLE<uint32_t>(Descriptor + 12), 0);
        // A dependency's DLL initialization precedes the EXE entry. An
        // application DLL can already have written ordinary image storage.
        if (!Module || Module->equals_insensitive("ucrtbased.dll") ||
            !(Module->equals_insensitive("kernel32.dll") ||
              Module->equals_insensitive("vcruntime140.dll") ||
              isUCRTStdioProvider(*Module) || isUCRTRuntimeProvider(*Module) ||
              isUCRTMathProvider(*Module) || isUCRTLocaleProvider(*Module) ||
              isUCRTHeapProvider(*Module)))
          return false;
      }
      bool Terminated = false;
      for (uint64_t At = 0; At + Width <= Source->size(); At += Width) {
        if (!charge(Width, 1) || At + Width > Destination->size())
          return false;
        const uint64_t Value = PE.Is64 ? readLE<uint64_t>(Source->data() + At)
                                       : readLE<uint32_t>(Source->data() + At);
        const uint64_t SourceRVA = uint64_t(Lookup ? Lookup : IAT) + At;
        const uint64_t DestinationRVA = uint64_t(IAT) + At;
        protect({SourceRVA, SourceRVA + Width},
                !Lookup && Value ? std::optional<uint64_t>(DestinationRVA)
                                 : std::nullopt);
        if (!Value) {
          Terminated = true;
          break;
        }
        if (Mapped) {
          const auto It = ImportSlots.find(Mapped->Base + DestinationRVA);
          if (It == ImportSlots.end() ||
              !Module->equals_insensitive(It->second->Module) ||
              !detail::validImportNameBits(Value))
            return false;
          const auto Name = importName(uint32_t(Value), sizeof(uint16_t));
          if (!Name || *Name != It->second->Name)
            return false;
          ImportSlots.erase(It);
        }
        Writes.push_back({DestinationRVA, DestinationRVA + Width});
      }
      if (!Terminated)
        return false;
    }
    return false;
  }

  bool relocations(const data_directory &D) {
    HasRelocations = true;
    auto Data = span(D.RelativeVirtualAddress);
    if (!Data || D.Size > Data->size())
      return false;
    protect({D.RelativeVirtualAddress,
             uint64_t(D.RelativeVirtualAddress) + D.Size});
    uint64_t At = 0;
    while (At < D.Size) {
      if (!charge(8, 1) || D.Size - At < 8)
        return false;
      const uint64_t Page = readLE<uint32_t>(Data->data() + At);
      const uint64_t Size = readLE<uint32_t>(Data->data() + At + 4);
      if (Page % 4096 || Size < 8 || Size % 2 || Size > D.Size - At)
        return false;
      for (uint64_t I = 8; I < Size; I += 2) {
        if (!charge(2, 1))
          return false;
        const uint16_t Field = readLE<uint16_t>(Data->data() + At + I);
        const unsigned Type = Field >> 12;
        if (Type == IMAGE_REL_BASED_ABSOLUTE)
          continue;
        const unsigned Width = PE.Is64 ? 8 : 4;
        if (Type != (PE.Is64 ? IMAGE_REL_BASED_DIR64 : IMAGE_REL_BASED_HIGHLOW))
          return false;
        const uint64_t RVA = Page + (Field & 0xfff);
        if (RVA < HeaderPages || RVA > getPESizeOfImage(PE) ||
            Width > getPESizeOfImage(PE) - RVA)
          return false;
        Relocations.push_back({RVA, RVA + Width});
      }
      At += Size;
    }
    return true;
  }

  template <class Config> bool configuration(const data_directory &D) {
    auto Data = span(D.RelativeVirtualAddress);
    if (!Data || D.Size < 4 || D.Size > Data->size())
      return false;
    const uint32_t Size = readLE<uint32_t>(Data->data());
    constexpr size_t LegacySize = offsetof(Config, GuardCFCheckFunction);
    if (Size < 4 || Size > Data->size() || !charge(Size, 1))
      return false;
    if (Size > LegacySize || D.Size > LegacySize) {
      // MSVC x86 can retain the 64-byte directory size with a longer
      // self-sized configuration. Inspect every declared extension word.
      using PE32 = coff_load_configuration32;
      // The Windows SDK places GuardMemcpyFunctionPointer immediately after
      // CastGuardOsDeterminedFailureMode. LLVM r26 ends at the latter. The
      // extension walk below accepts a zero final pointer and protects its
      // bytes from loader writes and relocations.
      constexpr size_t GuardMemcpyEnd =
          offsetof(PE32, CastGuardOsDeterminedFailureMode) +
          2 * sizeof(uint32_t);
      if (PE.Is64 || PE.FileHeader->Machine != IMAGE_FILE_MACHINE_I386 ||
          D.Size > Size ||
          Size < offsetof(PE32, GuardFlags) + sizeof(uint32_t) ||
          Size > GuardMemcpyEnd || Size % sizeof(uint32_t))
        return false;
    }
    const unsigned Width = PE.Is64 ? 8 : 4;
    const auto Pointer = [&](size_t Offset) -> std::optional<uint64_t> {
      if (Size <= Offset)
        return 0;
      if (Size - Offset < Width)
        return std::nullopt;
      return PE.Is64 ? readLE<uint64_t>(Data->data() + Offset)
                     : readLE<uint32_t>(Data->data() + Offset);
    };
    const auto Lock = Pointer(offsetof(Config, LockPrefixTable));
    const auto Edit = Pointer(offsetof(Config, EditList));
    if (!Lock || *Lock || !Edit || *Edit)
      return false;
    const uint64_t RVA = D.RelativeVirtualAddress;
    const uint64_t End = RVA + std::max(uint32_t(D.Size), Size);
    Reads.push_back({{RVA, End}, std::nullopt});
    uint64_t Cursor = RVA;
    const auto RecordPointer = [&](size_t Offset, bool WritesThrough) {
      const auto Value = Pointer(Offset);
      if (!Value)
        return false;
      if (!*Value)
        return true;
      const uint64_t Base = getPEImageBase(PE);
      if (*Value < Base || *Value - Base < HeaderPages ||
          *Value - Base >= getPESizeOfImage(PE))
        return false;
      // Image-relative read tables and loader destinations retain their
      // identity when the complete pointer field is rebased.
      if (Cursor < RVA + Offset)
        RelocationReads.push_back({{Cursor, RVA + Offset}, std::nullopt});
      RelocationReads.push_back(
          {{RVA + Offset, RVA + Offset + Width}, RVA + Offset});
      Cursor = RVA + Offset + Width;
      if (WritesThrough) {
        if (*Value > InvalidVA - Width ||
            (!PE.Is64 && *Value + Width > (uint64_t{1} << 32)) ||
            Width > getPESizeOfImage(PE) - (*Value - Base))
          return false;
        WriterFields.push_back(RVA + Offset);
        Writes.push_back({*Value - Base, *Value - Base + Width});
      }
      return true;
    };
    if (!RecordPointer(offsetof(Config, SecurityCookie), true) ||
        !RecordPointer(offsetof(Config, SEHandlerTable), false))
      return false;
    for (size_t Offset = LegacySize; Offset < Size;
         Offset += sizeof(uint32_t)) {
      const uint32_t Value = readLE<uint32_t>(Data->data() + Offset);
      if (!Value)
        continue;
      switch (Offset) {
      case offsetof(coff_load_configuration32, GuardCFCheckFunction):
      case offsetof(coff_load_configuration32,
                    CastGuardOsDeterminedFailureMode):
        if (!RecordPointer(Offset, true))
          return false;
        break;
      case offsetof(coff_load_configuration32, VolatileMetadataPointer):
        // MSVC emits access-site metadata for x86 on ARM64. It describes
        // memory ordering and supplies no loader write destination.
        if (!RecordPointer(Offset, false))
          return false;
        break;
      case offsetof(coff_load_configuration32, GuardFlags):
        if (Value != uint32_t(GuardFlags::CF_INSTRUMENTED))
          return false;
        break;
      default:
        return false;
      }
    }
    if (Cursor < End)
      RelocationReads.push_back({{Cursor, End}, std::nullopt});
    return true;
  }

public:
  HeaderInitialization(llvm::ArrayRef<uint8_t> Bytes, const PEHeaderPtrs &PE,
                       PEHeaderInitializationWork &Work)
      : Bytes(Bytes), PE(PE), Work(Work),
        HeaderPages(llvm::alignTo(uint64_t(getPESizeOfHeaders(PE)), 4096)) {}

  bool processEntry(const BinaryImage &Image, size_t Available,
                    std::vector<std::pair<va_t, va_t>> &Out) {
    Mapped = &Image;
    Remaining = std::min(Remaining, Available);
    if (!charge(0, Image.Imports.size()))
      return false;
    for (const auto &Imported : Image.Imports)
      if (Imported.IsDelayImport ||
          !ImportSlots.emplace(Imported.IATAddr, &Imported).second)
        return false;
    bool Valid = true;
    forEachPESection(PE, [&](const PESectionFields &S, uint16_t I) {
      if (!Valid || !charge(0, 1)) {
        Valid = false;
        return;
      }
      const auto &Segment = Image.Segments[I];
      const auto &Section = Image.Sections[I];
      const uint64_t Content =
          getPESectionContentSize(S.VirtualSize, S.SizeOfRawData);
      const uint64_t FileBytes = std::min<uint64_t>(S.SizeOfRawData, Content);
      const auto Matches = [&](const auto &Region) {
        return Region.VA == Image.Base + S.VirtualAddress &&
               Region.Size == Content && Region.FileOff == S.PointerToRawData &&
               Region.FileSz == S.SizeOfRawData &&
               Region.Flags == coffFlagsToNd(S.Characteristics);
      };
      Valid = Matches(Segment) && Matches(Section) &&
              Section.Type == S.Characteristics && !Section.IsImageHeader &&
              !Segment.ReadOnlyAfterRelocations &&
              S.VirtualAddress <= getPESizeOfImage(PE) &&
              Content <= getPESizeOfImage(PE) - S.VirtualAddress &&
              (!Content || S.VirtualAddress >= HeaderPages) &&
              FileBytes <= Segment.Data.size();
      if (!Valid)
        return;
      const auto Source = llvm::ArrayRef(Segment.Data).take_front(FileBytes);
      if (!Image.Raw.empty()) {
        Valid = rangeInBounds(S.PointerToRawData, S.SizeOfRawData,
                              Image.Raw.size()) &&
                charge(FileBytes) &&
                Source == llvm::ArrayRef(Image.Raw).slice(S.PointerToRawData,
                                                          FileBytes);
      }
      if (Valid &&
          (!Section.Data.empty() || Image.LoadOnlyFunctionEntries.empty()))
        Valid = FileBytes <= Section.Data.size() && charge(FileBytes) &&
                Source == llvm::ArrayRef(Section.Data).take_front(FileBytes);
    });
    if (!Valid || !check() || !ImportSlots.empty() ||
        !charge(0, Writes.size() + Relocations.size()))
      return false;
    // Both inventories have already been sorted by checkWrites. A byte
    // touched by either one has no ordinary initial scalar value.
    auto A = Writes.begin(), B = Relocations.begin();
    while (A != Writes.end() || B != Relocations.end()) {
      const auto R =
          B == Relocations.end() || (A != Writes.end() && A->Begin <= B->Begin)
              ? *A++
              : *B++;
      if (!Out.empty() && R.Begin <= Out.back().second)
        Out.back().second = std::max(Out.back().second, R.End);
      else
        Out.emplace_back(R.Begin, R.End);
    }
    return true;
  }

  bool check() {
    if (!charge(getPESizeOfHeaders(PE), size_t(PE.NumSections) + 1))
      return false;
    const auto Count = getPENumberOfRvaAndSizes(PE);
    if (Count > NUM_DATA_DIRECTORIES + 1)
      return false;
    for (unsigned I = 0; I < Count; ++I) {
      const auto *D = getPEDataDirectory(PE, I);
      if (!D)
        return false;
      if (!D->RelativeVirtualAddress && !D->Size)
        continue;
      if (!D->RelativeVirtualAddress || !D->Size)
        return false;
      switch (I) {
      case IMPORT_TABLE:
        if (!imports(*D))
          return false;
        break;
      case BASE_RELOCATION_TABLE:
        if (!relocations(*D))
          return false;
        break;
      case LOAD_CONFIG_TABLE:
        if (!(PE.Is64 ? configuration<coff_load_configuration64>(*D)
                      : configuration<coff_load_configuration32>(*D)))
          return false;
        break;
      case EXPORT_TABLE:
      case RESOURCE_TABLE:
      case EXCEPTION_TABLE:
      case CERTIFICATE_TABLE:
      case DEBUG_DIRECTORY:
        // These declare readers, not loader write destinations.
        break;
      case IAT:
        if (D->RelativeVirtualAddress < HeaderPages ||
            D->RelativeVirtualAddress > getPESizeOfImage(PE) ||
            D->Size > getPESizeOfImage(PE) - D->RelativeVirtualAddress)
          return false;
        break;
      default:
        // TLS, delay/bound imports, managed images and newer initialization
        // protocols need their own complete write-footprint contract.
        return false;
      }
    }
    return checkWrites();
  }
};
} // namespace

bool hasBoundedPEHeaderInitialization(llvm::ArrayRef<uint8_t> Bytes,
                                      const PEHeaderPtrs &PE,
                                      PEHeaderInitializationWork &Work) {
  return HeaderInitialization(Bytes, PE, Work).check();
}

std::optional<PE32ProcessEntryData>
PE32ProcessEntryData::open(const BinaryImage &Image, size_t &Work,
                           size_t Limit) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || Image.IsRelocatable ||
      Image.Sections.empty() || Image.Segments.size() != Image.Sections.size())
    return std::nullopt;
  const auto Header = llvm::ArrayRef(Image.Segments.back().Data);
  const size_t Available = Limit - std::min(Work, Limit);
  if (Header.size() >= Available) {
    Work = Limit;
    return std::nullopt;
  }
  Work += Header.size() + 1;
  if (!hasCheckedPEHeaderMapping(Image, Image.Sections.size() - 1))
    return std::nullopt;
  auto PE =
      locatePEHeaders(const_cast<uint8_t *>(Header.data()), Header.size());
  if (!PE.valid() || PE.Is64 ||
      PE.FileHeader->Machine != IMAGE_FILE_MACHINE_I386 ||
      !(PE.FileHeader->Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) ||
      (PE.FileHeader->Characteristics & IMAGE_FILE_DLL) ||
      (getPE32OptionalHeader(PE)->Subsystem != IMAGE_SUBSYSTEM_WINDOWS_CUI &&
       getPE32OptionalHeader(PE)->Subsystem != IMAGE_SUBSYSTEM_WINDOWS_GUI) ||
      !getPEAddressOfEntryPoint(PE) ||
      Image.Entry != Image.Base + getPEAddressOfEntryPoint(PE) ||
      !Image.isCodeAddress(Image.Entry))
    return std::nullopt;
  PE32ProcessEntryData Result(Image);
  PEHeaderInitializationWork Cost;
  const bool Valid = HeaderInitialization(Header, PE, Cost)
                         .processEntry(Image, Limit - Work, Result.Writes);
  Work += Cost.Bytes + Cost.Records;
  return Valid ? std::optional(std::move(Result)) : std::nullopt;
}
} // namespace neverd::coff_loader
