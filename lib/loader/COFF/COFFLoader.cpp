//===- COFFLoader.cpp - COFF/PE binary format loader --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements COFF/PE loading using LLVM's Object/COFF API: header
/// validation, section mapping, import/export table resolution, exception
/// directory processing, and heuristic function discovery (IAT thunks,
/// padding boundaries, data function pointers).
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/COFFLoader.h"

#include "COFFObjectExterns.h"
#include "COFFObjectView.h"
#include "PEHeaderMapping.h"
#include "PEHybrid.h"

#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/COFFDelphiEH.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Go/GoRuntimeEH.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/ObjC/ObjCEH.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/Rust/RustEH.h"
#include "neverd/object/PELayout.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/Limits.h"
#include "neverd/support/SHA256.h"
#include "neverd/support/WorkerThreadCount.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <future>
#include <optional>
#include <vector>

#define DEBUG_TYPE "neverd-coff-loader"

namespace neverd {

namespace {

using namespace llvm::COFF;
using namespace llvm::object;

// LLVM's per-export lookup scans the whole name ordinal table. Invert it
// once while retaining the first name-table row for a repeated ordinal.
class PEExportNameIndex {
  static constexpr uint32_t Unnamed = UINT32_MAX;
  std::vector<uint32_t> NameRows;
  llvm::ArrayRef<uint8_t> NamePointers;

public:
  static std::optional<PEExportNameIndex> create(const COFFObjectFile &Obj) {
    const auto *Table = Obj.getExportTable();
    if (!Table || Table->NumberOfNamePointers < 2)
      return std::nullopt;
    const llvm::StringRef File = Obj.getData();
    const auto Base = reinterpret_cast<uintptr_t>(File.data());
    auto TableBytes = [&](uint32_t RVA, uint64_t Size,
                          llvm::ArrayRef<uint8_t> &Bytes) {
      if (Size > UINT32_MAX)
        return false;
      if (auto Err = Obj.getRvaAndSizeAsBytes(RVA, uint32_t(Size), Bytes)) {
        llvm::consumeError(std::move(Err));
        return false;
      }
      const auto Ptr = reinterpret_cast<uintptr_t>(Bytes.data());
      return Ptr >= Base && Ptr - Base <= File.size() &&
             Size <= File.size() - (Ptr - Base);
    };
    PEExportNameIndex Index;
    llvm::ArrayRef<uint8_t> Ordinals;
    const uint64_t Count = Table->NumberOfNamePointers;
    if (!TableBytes(Table->OrdinalTableRVA, Count * sizeof(uint16_t),
                    Ordinals) ||
        !TableBytes(Table->NamePointerRVA, Count * sizeof(uint32_t),
                    Index.NamePointers))
      return std::nullopt;
    Index.NameRows.assign(std::min<uint32_t>(Table->AddressTableEntries,
                                             uint32_t(UINT16_MAX) + 1),
                          Unnamed);
    for (size_t I = 0; I < Count; ++I) {
      const auto Ordinal = readLE<uint16_t>(Ordinals.data() + I * 2);
      if (Ordinal < Index.NameRows.size() && Index.NameRows[Ordinal] == Unnamed)
        Index.NameRows[Ordinal] = uint32_t(I);
    }
    return Index;
  }

  std::optional<llvm::StringRef> name(const COFFObjectFile &Obj,
                                      uint32_t ExportIndex) const {
    if (ExportIndex >= NameRows.size() || NameRows[ExportIndex] == Unnamed)
      return llvm::StringRef();
    const auto RVA = readLE<uint32_t>(NamePointers.data() +
                                      size_t(NameRows[ExportIndex]) * 4);
    uintptr_t Ptr = 0;
    if (auto Err = Obj.getRvaPtr(RVA, Ptr, "export symbol name")) {
      llvm::consumeError(std::move(Err));
      return std::nullopt;
    }
    const llvm::StringRef File = Obj.getData();
    const auto Base = reinterpret_cast<uintptr_t>(File.data());
    if (Ptr < Base || Ptr - Base >= File.size())
      return std::nullopt;
    const auto Tail = File.drop_front(Ptr - Base);
    const auto End = Tail.find('\0');
    if (End == llvm::StringRef::npos)
      return std::nullopt;
    return Tail.take_front(End);
  }
};

/// How the load dialog names a COFF Machine value.
std::string machineName(uint16_t Machine) {
  switch (Machine) {
#define NEVERD_PE_MACHINE(Value, Name)                                         \
  case Value:                                                                  \
    return Name;
#include "neverd/loader/COFF/PENames.def"
  }
  return llvm::formatv("machine {0:x4}", Machine).str();
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// COFFLoader public interface
// ---------------------------------------------------------------------------

bool COFFLoader::hasExpectedPEMappingInventory(const BinaryImage &Image,
                                               std::size_t SectionCount) {
  if (!Image.isCOFF() || Image.IsRelocatable || Image.Raw.empty() ||
      !Image.LoadOnlyFunctionEntries.empty() ||
      Image.Segments.size() != Image.Sections.size() ||
      SectionCount > Image.Segments.size())
    return false;
  auto Headers = coff_loader::getPEHeaderMapping(Image.Raw);
  const bool HasHeaders = bool(Headers);
  if (!Headers)
    llvm::consumeError(Headers.takeError());
  if (Image.Segments.size() - SectionCount != size_t(HasHeaders))
    return false;
  for (size_t Index = 0; Index < SectionCount; ++Index)
    if (Image.Sections[Index].IsImageHeader)
      return false;
  return !HasHeaders || coff_loader::matchesPEHeaderMapping(
                            Image, SectionCount, *Headers, Image.Raw);
}

llvm::Expected<BinaryImage>
COFFLoader::load(const std::filesystem::path &Path) {
  auto BufOrErr = readFileBuffer(Path, BinaryFormat::COFF, Progress);
  if (!BufOrErr)
    return BufOrErr.takeError();
  return loadBuffer((*BufOrErr)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
COFFLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  // The x64 view of an ARM64X image is the file as an x64 process maps it,
  // its dynamic value relocations applied: a header that says AMD64, as an
  // ARM64EC image's does, and the x64 view's export table. The image keeps
  // the file's own bytes and digest.
  if (HybridView == "x64" && !ReadingHybridView)
    if (auto Probe = llvm::object::COFFObjectFile::create(Buffer); !Probe)
      llvm::consumeError(Probe.takeError());
    else if ((*Probe)->getMachine() == llvm::COFF::IMAGE_FILE_MACHINE_ARM64X) {
      const std::unique_ptr<llvm::MemoryBuffer> View =
          (*Probe)->getHybridObjectView();
      if (!View)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "coff: hybrid image: its x64 view cannot be read");
      ReadingHybridView = true;
      auto Img = loadBuffer(View->getMemBufferRef());
      ReadingHybridView = false;
      if (!Img)
        return Img.takeError();
      const auto Bytes = llvm::arrayRefFromStringRef(Buffer.getBuffer());
      if (!Img->Raw.empty())
        Img->Raw.assign(Bytes.begin(), Bytes.end());
      Img->InputFileSHA256 = sha256(Bytes);
      return Img;
    }
  BinaryImage Img;
  const auto Bytes = llvm::arrayRefFromStringRef(Buffer.getBuffer());
  const bool CopyRaw = RestrictFunctionEntries.empty();
  std::future<decltype(sha256(Bytes))> PendingDigest;
  if (!Progress.Stop &&
      Bytes.size() > limits::support::kLoadByteCheckpointBytes &&
      workerThreadCount() > 1 &&
      llvm::identify_magic(Buffer.getBuffer()) ==
          llvm::file_magic::pecoff_executable) {
    Img.Format = BinaryFormat::COFF;
    Progress.report("hash", 0, Bytes.size());
    // The parser and digest read the same immutable buffer. Keep progress on
    // the caller and join before the borrowed bytes can expire, including on
    // any parser error. Cancellable loads keep hash checkpoints.
    PendingDigest = std::async([Bytes] { return sha256(Bytes); });
    if (CopyRaw)
      copyImageBytes(Bytes, Img.Raw, Progress);
  } else {
    initializeImage(Buffer, Img, BinaryFormat::COFF, CopyRaw, Progress);
  }
  Img.ReadsStaticSymbols = ReadsStaticSymbols;

  Progress.report("parse", 0, 1, "PE/COFF tables");
  auto ObjOrErr = coff_loader::COFFObjectView::create(Buffer, &Img);
  if (!ObjOrErr)
    return ObjOrErr.takeError();
  const auto &Obj = ObjOrErr->object();

  Img.Arch = coff_loader::objectArchitecture(Obj);
  if (Img.Arch == Arch::Unknown)
    return llvm::make_error<llvm::StringError>(
        "coff: unsupported machine 0x" + llvm::utohexstr(Obj.getMachine()),
        llvm::inconvertibleErrorCode());
  if (llvm::Error Failure =
          coff_loader::readHybridMetadata(Obj, Img, Obj.getImageBase()))
    return std::move(Failure);
  // The x64 view of a hybrid image reads its x64 code; its ARM64 and
  // ARM64EC code is then the code of another processor.
  if (HybridView == "x64" && Img.HybridMachine)
    Img.Arch = Arch::X64;
  if (Img.Arch == Arch::ARM) {
    Img.Mode = InstructionMode::Thumb;
    Img.ARMRequiredMode = InstructionMode::Thumb;
  } else if (isRISCV(Img.Arch)) {
    // The RISC-V UEFI binding requires these extensions and uses the native
    // integer calling convention at its interfaces.
    Img.RISCV.Multiply = true;
    Img.RISCV.Atomic = true;
    Img.RISCV.Compressed = true;
    Img.RISCV.Zicsr = true;
  }

  uint64_t ImageBase = Obj.getImageBase();
  uint32_t EntryRVA = 0;
  bool IsRelocatable = false;
  if (const auto *PE32Plus = Obj.getPE32PlusHeader()) {
    EntryRVA = PE32Plus->AddressOfEntryPoint;
    Img.Bits = Bitness::Bits64;
    Img.DynInfo.PESubsystem = PE32Plus->Subsystem;
  } else if (const auto *PE32 = Obj.getPE32Header()) {
    EntryRVA = PE32->AddressOfEntryPoint;
    Img.Bits = Bitness::Bits32;
    Img.DynInfo.PESubsystem = PE32->Subsystem;
  } else {
    IsRelocatable = true;
    Img.Entry = 0;
    Img.Bits = (Img.Arch == Arch::X64 || Img.Arch == Arch::AArch64)
                   ? Bitness::Bits64
                   : Bitness::Bits32;
  }
  Img.IsRelocatable = IsRelocatable;
  Img.DynInfo.PECharacteristics = Obj.getCharacteristics();
  if (EntryRVA) {
    if (EntryRVA > InvalidVA - ImageBase ||
        (Img.Bits == Bitness::Bits32 && ImageBase + EntryRVA > UINT32_MAX))
      Img.addLoadDiagnostic(
          "pe.entry_out_of_range",
          "PE entry RVA 0x" + llvm::utohexstr(EntryRVA) +
              " exceeds the target address range; the entry is unknown.");
    else
      Img.Entry = ImageBase + EntryRVA;
  }
  // A linked image without base relocations runs at its preferred base: the
  // loader has nothing to rebase it with.
  if (!IsRelocatable) {
    const llvm::object::data_directory *Relocations =
        Obj.getDataDirectory(llvm::COFF::BASE_RELOCATION_TABLE);
    Img.LoadsAtLinkAddress =
        (Obj.getCharacteristics() & llvm::COFF::IMAGE_FILE_RELOCS_STRIPPED) ||
        !Relocations || Relocations->Size == 0;
  }
  if (!IsRelocatable) {
    Img.Entry = coff_loader::hybridEntry(
        Img, normalizeCodeAddress(Img.Entry, Img.Arch, Img.Mode));
    Img.COFFRichHeader =
        decodeRichHeader(llvm::arrayRefFromStringRef(Buffer.getBuffer()));
  }
  Img.Base = ImageBase;
  Img.LoadOnlyFunctionEntries = RestrictFunctionEntries;

  // COFF object-file section headers are required to keep VirtualAddress at
  // zero. Build a private mapped layout instead of mutating that format-native
  // invariant or allowing every section to alias VA zero. This same table is
  // the authority for section mapping, symbol values, and relocation S.
  std::vector<va_t> SectionVAs(Obj.getNumberOfSections() + 1, InvalidVA);
  std::vector<uint64_t> SectionSizes(Obj.getNumberOfSections() + 1, 0);
  va_t NextRelocatableVA = 0x1000;
  for (const SectionRef &SecRef : Obj.sections()) {
    Progress.check();
    const unsigned SectionID = Obj.getSectionID(SecRef);
    if (SectionID < SectionSizes.size())
      SectionSizes[SectionID] = Obj.getSectionSize(Obj.getCOFFSection(SecRef));
  }
  if (IsRelocatable)
    for (const SymbolRef &SymRef : Obj.symbols()) {
      Progress.check();
      COFFSymbolRef Sym = Obj.getCOFFSymbol(SymRef);
      if (Sym.getSectionNumber() <= 0)
        continue;
      const size_t SectionID = static_cast<size_t>(Sym.getSectionNumber());
      const coff_aux_section_definition *Definition =
          Sym.getSectionDefinition();
      if (Definition && SectionID < SectionSizes.size())
        SectionSizes[SectionID] =
            std::max<uint64_t>(SectionSizes[SectionID], Definition->Length);
    }

  Progress.check();
  // --- Sections ---
  Progress.report("parse", 0, 1, "PE/COFF sections");
  for (const SectionRef &SecRef : Obj.sections()) {
    Progress.check();
    const coff_section *CoffSec = Obj.getCOFFSection(SecRef);
    const unsigned SectionID = Obj.getSectionID(SecRef);
    if (SectionID >= SectionVAs.size())
      return llvm::make_error<llvm::StringError>(
          "coff: section index is out of range",
          llvm::inconvertibleErrorCode());
    const uint64_t SectionSize =
        IsRelocatable ? SectionSizes[SectionID]
                      : getPESectionContentSize(CoffSec->VirtualSize,
                                                CoffSec->SizeOfRawData);
    va_t SectionVA = 0;
    if (IsRelocatable) {
      // Empty sections still reserve a distinct synthetic address. Keep a
      // following code section on an instruction boundary even when the
      // object only requests byte alignment.
      const unsigned CodeAlignment =
          (CoffSec->Characteristics & IMAGE_SCN_MEM_EXECUTE)
              ? getBranchScanStride(Img.Arch, Img.Mode)
              : 1;
      const uint64_t Alignment =
          std::max<uint64_t>(CoffSec->getAlignment(), CodeAlignment);
      const uint64_t Remainder = NextRelocatableVA % Alignment;
      const uint64_t Padding = Remainder == 0 ? 0 : Alignment - Remainder;
      if (Padding > InvalidVA - NextRelocatableVA)
        return llvm::make_error<llvm::StringError>(
            "coff: synthetic section address overflows",
            llvm::inconvertibleErrorCode());
      SectionVA = NextRelocatableVA + Padding;
      const uint64_t MappedSpan = std::max<uint64_t>(SectionSize, uint64_t(1));
      if (MappedSpan > InvalidVA - SectionVA)
        return llvm::make_error<llvm::StringError>(
            "coff: synthetic section range overflows",
            llvm::inconvertibleErrorCode());
      NextRelocatableVA = SectionVA + MappedSpan;
    } else {
      if (CoffSec->VirtualAddress > InvalidVA - ImageBase)
        return llvm::make_error<llvm::StringError>(
            "coff: section address overflows", llvm::inconvertibleErrorCode());
      SectionVA = ImageBase + CoffSec->VirtualAddress;
    }
    if (SectionSize > InvalidVA - SectionVA)
      return llvm::make_error<llvm::StringError>(
          "coff: section range overflows", llvm::inconvertibleErrorCode());
    SectionVAs[SectionID] = SectionVA;

    Segment Seg;
    if (auto NameOrErr = Obj.getSectionName(CoffSec))
      Seg.Name = NameOrErr->str();
    else
      llvm::consumeError(NameOrErr.takeError());

    Seg.VA = SectionVA;
    Seg.Size = SectionSize;
    Seg.FileOff = CoffSec->PointerToRawData;
    Seg.FileSz = CoffSec->SizeOfRawData;
    Seg.Flags = coffFlagsToNd(CoffSec->Characteristics);

    llvm::ArrayRef<uint8_t> Contents;
    if (auto Err = Obj.getSectionContents(CoffSec, Contents)) {
      llvm::consumeError(std::move(Err));
    } else {
      Seg.Data.assign(Contents.begin(), Contents.end());
      // VirtualSize is untrusted; only zero-fill up to the cap (see
      // kMaxSegmentZeroFill) so a crafted size cannot force a huge allocation.
      if (CoffSec->VirtualSize > CoffSec->SizeOfRawData &&
          CoffSec->VirtualSize <= limits::kMaxSegmentZeroFill)
        Seg.Data.resize(CoffSec->VirtualSize, 0);
    }

    Img.Segments.push_back(std::move(Seg));

    Section Sec;
    Sec.Name = Img.Segments.back().Name;
    Sec.VA = SectionVA;
    Sec.Size = SectionSize;
    Sec.FileOff = CoffSec->PointerToRawData;
    Sec.FileSz = CoffSec->SizeOfRawData;
    Sec.Type = CoffSec->Characteristics;
    uint32_t AlignField =
        (CoffSec->Characteristics & llvm::COFF::IMAGE_SCN_ALIGN_MASK) >>
        kCOFFAlignShift;
    Sec.Alignment = AlignField > 0 ? (1u << (AlignField - 1)) : 1;
    Sec.Flags = coffFlagsToNd(CoffSec->Characteristics);
    // Segment.Data already holds the bytes.  A second copy of every section
    // doubled `--func` load of a large PE.
    if (Img.LoadOnlyFunctionEntries.empty() && !Contents.empty())
      Sec.Data.assign(Contents.begin(), Contents.end());
    Img.Sections.push_back(std::move(Sec));
  }

  if (!IsRelocatable) {
    // Where the headers are does not depend on whether they can be mapped:
    // base relocations and the emitters use the extent either way.
    Img.PEHeaderBytes = coff_loader::getPEHeaderBytes(Bytes);
    auto Headers = coff_loader::getPEHeaderMapping(Bytes);
    if (Headers)
      coff_loader::appendPEHeaderMapping(Img, *Headers, Bytes);
    else
      Img.addLoadDiagnostic("pe.headers_unmapped",
                            llvm::toString(Headers.takeError()));
  }

  // The undefined and common symbols of an object take addresses past every
  // section, beside the import pointers its `__imp_` symbols name.
  coff_loader::ObjectExterns Externs;
  if (IsRelocatable) {
    auto PlanOr =
        coff_loader::planObjectExterns(Obj, SectionVAs, NextRelocatableVA);
    if (!PlanOr)
      return PlanOr.takeError();
    Externs = std::move(*PlanOr);
    coff_loader::addObjectExterns(Externs, Img.Arch, Img);
    // An ARM64EC object calls its call checkers through externs of their
    // names; a linked image's CHPE metadata names their slots instead.
    if (Obj.getMachine() == llvm::COFF::IMAGE_FILE_MACHINE_ARM64EC) {
      for (const llvm::StringRef Name : coff_loader::HybridCallCheckerNames)
        if (const auto It = Externs.SymbolSlots.find(Name.str());
            It != Externs.SymbolSlots.end())
          Img.HybridCallCheckers.push_back(It->second);
      llvm::sort(Img.HybridCallCheckers);
    }
  }

  Progress.check();
  // --- COFF Relocations ---
  for (const SectionRef &SecRef : Obj.sections()) {
    Progress.check();
    const unsigned SectionID = Obj.getSectionID(SecRef);
    if (SectionID >= SectionVAs.size() || SectionVAs[SectionID] == InvalidVA)
      continue;
    for (const auto &Reloc : SecRef.relocations()) {
      Progress.check();
      RelocationEntry RE;
      if (Reloc.getOffset() > InvalidVA - SectionVAs[SectionID])
        continue;
      RE.Address = SectionVAs[SectionID] + Reloc.getOffset();
      RE.Type = Reloc.getType();
      auto SymOrErr = Reloc.getSymbol();
      if (SymOrErr != Obj.symbol_end()) {
        auto NameOrErr = SymOrErr->getName();
        if (NameOrErr)
          RE.SymbolName = NameOrErr->str();
        else
          llvm::consumeError(NameOrErr.takeError());
      }
      if (auto NameOrErr = SecRef.getName())
        RE.SectionName = NameOrErr->str();
      else
        llvm::consumeError(NameOrErr.takeError());
      Img.Relocations.push_back(std::move(RE));
    }
  }

  Progress.check();
  // --- Apply relocations for .obj files ---
  if (IsRelocatable) {
    // An undefined symbol resolves to its extern address: a common one to its
    // storage, an `__imp_` one to its cell, a branch to the import.
    auto resolveExtern =
        [&](const llvm::object::SymbolRef &Sym, COFFSymbolRef CoffSym,
            uint32_t RType, uint64_t RAddr,
            const Segment &ApplySeg) -> std::optional<std::pair<va_t, va_t>> {
      if (CoffSym.getSectionNumber() != llvm::COFF::IMAGE_SYM_UNDEFINED)
        return std::nullopt;
      auto NameOr = Sym.getName();
      if (!NameOr) {
        llvm::consumeError(NameOr.takeError());
        return std::nullopt;
      }
      const bool Branch =
          coff_loader::isBranchReference(Obj.getMachine(), RType, ApplySeg.Data,
                                         RAddr, ApplySeg.isExecutable());
      return coff_loader::resolveObjectExtern(Externs, *NameOr,
                                              CoffSym.getValue() != 0, Branch);
    };
    for (const SectionRef &SecRef : Obj.sections()) {
      Progress.check();
      const coff_section *ApplySec = Obj.getCOFFSection(SecRef);
      if (!ApplySec)
        continue;
      const unsigned ApplySectionID = Obj.getSectionID(SecRef);
      if (ApplySectionID >= SectionVAs.size() ||
          SectionVAs[ApplySectionID] == InvalidVA)
        continue;
      va_t ApplyVA = SectionVAs[ApplySectionID];
      Segment *ApplySeg = nullptr;
      for (auto &Seg : Img.Segments) {
        Progress.check();
        if (Seg.VA == ApplyVA && !Seg.Data.empty()) {
          ApplySeg = &Seg;
          break;
        }
      }
      if (!ApplySeg)
        continue;

      for (const auto &Reloc : SecRef.relocations()) {
        Progress.check();
        uint64_t RAddr = Reloc.getOffset();
        uint32_t RType = Reloc.getType();
        const bool ThumbBranch =
            Img.Arch == Arch::ARM &&
            (RType == IMAGE_REL_ARM_BRANCH20T ||
             RType == IMAGE_REL_ARM_BRANCH24T || RType == IMAGE_REL_ARM_BLX23T);
        if (ThumbBranch &&
            (!rangeInBounds(RAddr, 4, ApplySeg->Data.size()) ||
             ApplyVA > UINT32_MAX || RAddr > UINT32_MAX - ApplyVA))
          return llvm::createStringError(
              "coff: Thumb branch relocation field is out of bounds");
        auto SymIt = Reloc.getSymbol();
        if (SymIt == Obj.symbol_end()) {
          if (ThumbBranch)
            return llvm::createStringError(
                "coff: Thumb branch relocation has no symbol");
          continue;
        }

        uint64_t SymVal = 0;
        va_t SymOwnerVA = InvalidVA;
        COFFSymbolRef CoffSym = Obj.getCOFFSymbol(*SymIt);
        if (CoffSym.getSectionNumber() > 0) {
          const size_t SymbolSection =
              static_cast<size_t>(CoffSym.getSectionNumber());
          if (SymbolSection >= SectionVAs.size() ||
              SectionVAs[SymbolSection] == InvalidVA ||
              CoffSym.getValue() > InvalidVA - SectionVAs[SymbolSection])
            continue;
          SymOwnerVA = SectionVAs[SymbolSection];
          SymVal = SectionVAs[SymbolSection] + CoffSym.getValue();
        } else if (std::optional<std::pair<va_t, va_t>> Extern = resolveExtern(
                       *SymIt, CoffSym, RType, RAddr, *ApplySeg)) {
          SymVal = Extern->first;
          SymOwnerVA = Extern->second;
        } else {
          if (ThumbBranch && CoffSym.getSectionNumber() != IMAGE_SYM_ABSOLUTE)
            return llvm::createStringError(
                "coff: Thumb branch relocation has an unresolved symbol");
          auto SymAddrOrErr = SymIt->getAddress();
          if (SymAddrOrErr) {
            SymVal = *SymAddrOrErr;
          } else {
            llvm::consumeError(SymAddrOrErr.takeError());
            continue;
          }
        }

        va_t S = SymVal;
        va_t P = ApplyVA + RAddr;

        if (RAddr >= ApplySeg->Data.size())
          continue;

        // COFF absolute relocations apply the signed, field-width in-place
        // addend A to the symbol address S. Keep the linker's wrapping encoded
        // value separate from the full address used for provenance: a negative
        // addend is valid, but only publish provenance when S + A is a
        // representable VA.
        auto AddSignedAddend = [](uint64_t Base,
                                  int64_t Addend) -> std::optional<uint64_t> {
          if (Addend >= 0) {
            const uint64_t Magnitude = static_cast<uint64_t>(Addend);
            if (Magnitude > InvalidVA - Base)
              return std::nullopt;
            return Base + Magnitude;
          }

          const uint64_t Magnitude = static_cast<uint64_t>(-(Addend + 1)) + 1;
          if (Magnitude > Base)
            return std::nullopt;
          return Base - Magnitude;
        };

        auto EncodeSignedRel32 = [](uint64_t Target,
                                    uint64_t Base) -> std::optional<int32_t> {
          if (Target >= Base) {
            const uint64_t Delta = Target - Base;
            if (Delta > static_cast<uint64_t>(INT32_MAX))
              return std::nullopt;
            return static_cast<int32_t>(Delta);
          }

          const uint64_t Magnitude = Base - Target;
          if (Magnitude > static_cast<uint64_t>(INT32_MAX) + 1)
            return std::nullopt;
          if (Magnitude == static_cast<uint64_t>(INT32_MAX) + 1)
            return INT32_MIN;
          return -static_cast<int32_t>(Magnitude);
        };

        auto SignedDifference = [](uint64_t Left,
                                   uint64_t Right) -> std::optional<int64_t> {
          if (Left >= Right) {
            const uint64_t Delta = Left - Right;
            if (Delta > static_cast<uint64_t>(INT64_MAX))
              return std::nullopt;
            return static_cast<int64_t>(Delta);
          }
          const uint64_t Magnitude = Right - Left;
          if (Magnitude > static_cast<uint64_t>(INT64_MAX) + 1)
            return std::nullopt;
          if (Magnitude == static_cast<uint64_t>(INT64_MAX) + 1)
            return INT64_MIN;
          return -static_cast<int64_t>(Magnitude);
        };

        auto SignExtend = [](uint64_t Value, unsigned Bits) -> int64_t {
          const uint64_t Sign = uint64_t(1) << (Bits - 1);
          const uint64_t Mask = (uint64_t(1) << Bits) - 1;
          Value &= Mask;
          if ((Value & Sign) == 0)
            return static_cast<int64_t>(Value);
          return static_cast<int64_t>(Value) -
                 static_cast<int64_t>(uint64_t(1) << Bits);
        };

        // A complete absolute address stored in data is a pointer slot, while
        // the same field inside an instruction is occurrence provenance for
        // exactly that operand. On AMD64, ADDR32 is narrower than a pointer,
        // so it may only publish an exact executable-field occurrence; it is
        // never a pointer-table slot. Image-relative ADDR32NB fields do not
        // call this helper because their encoded RVA is not a complete VA.
        auto RecordAbsoluteField = [&](uint64_t EncodedValue, uint64_t TargetVA,
                                       uint64_t TargetOwnerVA,
                                       size_t FieldWidth) {
          if (TargetOwnerVA == InvalidVA)
            return;
          if (FieldWidth == Img.getPointerSize()) {
            recordAbsolutePointerRelocation(Img, P, TargetVA, TargetOwnerVA);
            return;
          }
          if (!Img.hasExecutableCodeOwnerAt(P))
            return;

          const Segment *TargetSeg = Img.getSegmentFor(TargetOwnerVA);
          if (!TargetSeg)
            return;
          const Section *TargetSec = Img.getSectionFor(TargetOwnerVA);
          const bool TargetReadable =
              TargetSec ? TargetSec->isReadable() : TargetSeg->isReadable();
          const bool TargetWritable =
              isRuntimeWritableAddress(Img, TargetOwnerVA);
          const bool TargetExecutable =
              Img.hasExecutableCodeOwnerAt(TargetOwnerVA);
          const va_t OwnerBegin = TargetSec ? TargetSec->VA : TargetSeg->VA;
          const uint64_t OwnerSize =
              TargetSec ? TargetSec->Size : TargetSeg->Size;
          if (!TargetReadable || OwnerSize > InvalidVA - OwnerBegin)
            return;
          const va_t OwnerEnd = OwnerBegin + OwnerSize;
          if (TargetVA < OwnerBegin ||
              (TargetExecutable ? TargetVA >= OwnerEnd : TargetVA > OwnerEnd))
            return;

          const RelocatedAddressField Field{EncodedValue, TargetVA,
                                            static_cast<uint8_t>(FieldWidth),
                                            OwnerBegin};
          if (TargetExecutable) {
            Img.DataAddressRelocOperands.erase(P);
            Img.CodeAddressRelocOperands[P] = Field;
            Img.CodeRefTargets.insert(
                normalizeCodeAddress(TargetVA, Img.Arch, Img.Mode));
            return;
          }

          Img.CodeAddressRelocOperands.erase(P);
          Img.DataAddressRelocOperands[P] = Field;
          if (TargetWritable)
            Img.WritableRelocDataAddrs.insert(TargetVA);
          else
            Img.RelocDataAddrs.insert(TargetVA);
        };

        auto RecordMaterializedTarget = [&](uint64_t TargetVA,
                                            uint64_t TargetOwnerVA,
                                            bool IsAddressValue) {
          if (TargetOwnerVA == InvalidVA)
            return;
          const Segment *TargetSeg = Img.getSegmentFor(TargetOwnerVA);
          if (!TargetSeg)
            return;
          const Section *TargetSec = Img.getSectionFor(TargetOwnerVA);
          const uint64_t OwnerBegin = TargetSec ? TargetSec->VA : TargetSeg->VA;
          const uint64_t OwnerSize =
              TargetSec ? TargetSec->Size : TargetSeg->Size;
          if (OwnerSize > InvalidVA - OwnerBegin)
            return;
          const uint64_t OwnerEnd = OwnerBegin + OwnerSize;
          const bool TargetExecutable =
              Img.hasExecutableCodeOwnerAt(TargetOwnerVA);
          if (TargetVA < OwnerBegin ||
              (TargetExecutable ? TargetVA >= OwnerEnd : TargetVA > OwnerEnd))
            return;
          if (IsAddressValue && Img.hasExecutableCodeOwnerAt(P))
            Img.InstructionAddressMaterializations[P] = {TargetVA,
                                                         TargetOwnerVA};
          if (TargetExecutable) {
            if (IsAddressValue)
              Img.CodeRefTargets.insert(
                  normalizeCodeAddress(TargetVA, Img.Arch, Img.Mode));
            return;
          }
          const bool TargetReadable =
              TargetSec ? TargetSec->isReadable() : TargetSeg->isReadable();
          if (!TargetReadable)
            return;
          const bool TargetWritable =
              isRuntimeWritableAddress(Img, TargetOwnerVA);
          if (TargetWritable)
            Img.WritableRelocDataAddrs.insert(TargetVA);
          else
            Img.RelocDataAddrs.insert(TargetVA);
        };

        if (Img.Arch == Arch::X64) {
          if (RType == IMAGE_REL_AMD64_REL32 ||
              RType == IMAGE_REL_AMD64_REL32_1 ||
              RType == IMAGE_REL_AMD64_REL32_2 ||
              RType == IMAGE_REL_AMD64_REL32_3 ||
              RType == IMAGE_REL_AMD64_REL32_4 ||
              RType == IMAGE_REL_AMD64_REL32_5) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t Extra = 0;
            if (RType >= IMAGE_REL_AMD64_REL32_1)
              Extra = static_cast<int32_t>(RType - IMAGE_REL_AMD64_REL32);
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            const uint64_t Bias = 4 + static_cast<uint64_t>(Extra);
            if (Bias > InvalidVA - P)
              continue;
            auto Target = AddSignedAddend(S, InPlace);
            if (!Target)
              continue;
            auto Val = EncodeSignedRel32(*Target, P + Bias);
            if (!Val)
              continue;
            std::memcpy(ApplySeg->Data.data() + RAddr, &*Val, 4);
          } else if (RType == IMAGE_REL_AMD64_ADDR64) {
            if (RAddr + 8 > ApplySeg->Data.size())
              continue;
            uint64_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 8);
            uint64_t Val = S + InPlace;
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 8);
            int64_t SignedAddend = 0;
            std::memcpy(&SignedAddend, &InPlace, sizeof(SignedAddend));
            if (auto FullTarget = AddSignedAddend(S, SignedAddend))
              RecordAbsoluteField(Val, *FullTarget, SymOwnerVA, 8);
          } else if (RType == IMAGE_REL_AMD64_ADDR32NB) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            uint32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            uint32_t Val = static_cast<uint32_t>(S - ImageBase + InPlace);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 4);
          } else if (RType == IMAGE_REL_AMD64_ADDR32) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            const uint32_t Val =
                static_cast<uint32_t>(S) + static_cast<uint32_t>(InPlace);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 4);
            if (auto FullTarget = AddSignedAddend(S, InPlace);
                FullTarget && *FullTarget <= UINT32_MAX)
              RecordAbsoluteField(Val, *FullTarget, SymOwnerVA, 4);
          }
        } else if (Img.Arch == Arch::X86) {
          if (RType == IMAGE_REL_I386_REL32) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            if (P > InvalidVA - 4)
              continue;
            auto Target = AddSignedAddend(S, InPlace);
            if (!Target)
              continue;
            auto Val = EncodeSignedRel32(*Target, P + 4);
            if (!Val)
              continue;
            std::memcpy(ApplySeg->Data.data() + RAddr, &*Val, 4);
          } else if (RType == IMAGE_REL_I386_DIR32) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            const uint32_t Val =
                static_cast<uint32_t>(S) + static_cast<uint32_t>(InPlace);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 4);
            if (auto FullTarget = AddSignedAddend(S, InPlace);
                FullTarget && *FullTarget <= UINT32_MAX)
              RecordAbsoluteField(Val, *FullTarget, SymOwnerVA, 4);
          }
        } else if (Img.Arch == Arch::AArch64) {
          if (RType == IMAGE_REL_ARM64_BRANCH26) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            uint32_t Insn;
            std::memcpy(&Insn, ApplySeg->Data.data() + RAddr, 4);
            if (!branch::A64BranchOrLink.matches(Insn))
              continue;
            const int64_t Addend = branch::a64BranchDisplacement(Insn);
            auto Target = AddSignedAddend(S, Addend);
            if (!Target)
              continue;
            auto Disp = SignedDifference(*Target, P);
            if (!Disp || !branch::isA64BranchDisplacement(*Disp))
              continue;
            Insn = branch::withA64BranchDisplacement(Insn, *Disp);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Insn, 4);
          } else if (RType == IMAGE_REL_ARM64_PAGEBASE_REL21) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            uint32_t Insn;
            std::memcpy(&Insn, ApplySeg->Data.data() + RAddr, 4);
            if ((Insn & 0x9f000000u) != 0x90000000u)
              continue;
            const uint32_t EncodedPages =
                (((Insn >> 5) & 0x7ffffu) << 2) | ((Insn >> 29) & 0x3u);
            const int64_t Addend = SignExtend(EncodedPages, 21) * 0x1000;
            auto Target = AddSignedAddend(S, Addend);
            if (!Target)
              continue;
            auto PageDelta =
                SignedDifference(*Target & ~0xfffULL, P & ~0xfffULL);
            if (!PageDelta || *PageDelta < -(int64_t(1) << 32) ||
                *PageDelta > (int64_t(1) << 32) - 0x1000)
              continue;
            const uint32_t ImmLo =
                static_cast<uint32_t>(*PageDelta >> 12) & 0x3u;
            const uint32_t ImmHi =
                static_cast<uint32_t>(*PageDelta >> 14) & 0x7ffffu;
            Insn = (Insn & 0x9f00001fu) | (ImmLo << 29) | (ImmHi << 5);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Insn, 4);
            if (Img.hasExecutableCodeOwnerAt(P) &&
                Img.relocatedTargetBelongsToOwner(*Target, SymOwnerVA))
              Img.InstructionPageAddressFragments[P] = {*Target, SymOwnerVA};
          } else if (RType == IMAGE_REL_ARM64_PAGEOFFSET_12A ||
                     RType == IMAGE_REL_ARM64_PAGEOFFSET_12L) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            uint32_t Insn;
            std::memcpy(&Insn, ApplySeg->Data.data() + RAddr, 4);
            unsigned Shift = 0;
            if (RType == IMAGE_REL_ARM64_PAGEOFFSET_12A) {
              if ((Insn & 0x7f800000u) != 0x11000000u ||
                  (Insn & (1u << 22)) != 0)
                continue;
            } else {
              if ((Insn & 0x3b000000u) != 0x39000000u)
                continue;
              Shift = Insn >> 30;
              if (Shift == 0 && (Insn & 0x04800000u) == 0x04800000u)
                Shift = 4;
            }
            const uint64_t Addend = static_cast<uint64_t>((Insn >> 10) & 0xfffu)
                                    << Shift;
            if (Addend > static_cast<uint64_t>(INT64_MAX))
              continue;
            auto Target = AddSignedAddend(S, static_cast<int64_t>(Addend));
            if (!Target)
              continue;
            const uint64_t PageOffset = *Target & 0xfffULL;
            if ((PageOffset & ((uint64_t(1) << Shift) - 1)) != 0)
              continue;
            const uint32_t Imm12 = static_cast<uint32_t>(PageOffset >> Shift);
            Insn = (Insn & 0xffc003ffu) | ((Imm12 & 0xfffu) << 10);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Insn, 4);
            RecordMaterializedTarget(*Target, SymOwnerVA,
                                     RType == IMAGE_REL_ARM64_PAGEOFFSET_12A);
          } else if (RType == IMAGE_REL_ARM64_ADDR64) {
            if (RAddr + 8 > ApplySeg->Data.size())
              continue;
            uint64_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 8);
            const uint64_t Val = S + InPlace;
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 8);
            int64_t SignedAddend = 0;
            std::memcpy(&SignedAddend, &InPlace, sizeof(SignedAddend));
            if (auto FullTarget = AddSignedAddend(S, SignedAddend))
              RecordAbsoluteField(Val, *FullTarget, SymOwnerVA, 8);
          } else if (RType == IMAGE_REL_ARM64_ADDR32) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            const uint32_t Val =
                static_cast<uint32_t>(S) + static_cast<uint32_t>(InPlace);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 4);
            if (auto FullTarget = AddSignedAddend(S, InPlace);
                FullTarget && *FullTarget <= UINT32_MAX)
              RecordAbsoluteField(Val, *FullTarget, SymOwnerVA, 4);
          } else if (RType == IMAGE_REL_ARM64_ADDR32NB) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            auto FullTarget = AddSignedAddend(S, InPlace);
            if (!FullTarget || *FullTarget < ImageBase ||
                *FullTarget - ImageBase > UINT32_MAX)
              continue;
            const uint32_t Val = static_cast<uint32_t>(*FullTarget - ImageBase);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 4);
          }
        } else if (Img.Arch == Arch::ARM) {
          if (RType == IMAGE_REL_ARM_BRANCH20T ||
              RType == IMAGE_REL_ARM_BRANCH24T ||
              RType == IMAGE_REL_ARM_BLX23T) {
            auto Reject = [&](llvm::StringRef Reason) {
              return llvm::make_error<llvm::StringError>(
                  "coff: Thumb branch relocation " + Reason.str(),
                  llvm::inconvertibleErrorCode());
            };
            if (!rangeInBounds(RAddr, 4, ApplySeg->Data.size()) ||
                (P & 1u) != 0 || P > UINT32_MAX - 4)
              return Reject("field is out of bounds or unaligned");
            uint16_t Hi = readLE<uint16_t>(ApplySeg->Data.data() + RAddr);
            uint16_t Lo = readLE<uint16_t>(ApplySeg->Data.data() + RAddr + 2);
            const bool Conditional = RType == IMAGE_REL_ARM_BRANCH20T;
            const bool Exchange = RType == IMAGE_REL_ARM_BLX23T;
            const uint16_t Form = Lo & 0xd000u;
            if ((Hi & 0xf800u) != 0xf000u ||
                (Conditional ? Form != 0x8000u || ((Hi >> 6) & 15u) >= 14
                 : Exchange  ? Form != 0xc000u || (Lo & 1u) != 0
                             : Form != 0x9000u && Form != 0xd000u))
              return Reject("has an invalid instruction");
            const uint32_t Sign = (Hi >> 10) & 1u;
            const uint32_t Encoded =
                Conditional
                    ? (Sign << 20) | ((Lo & 0x0800u) << 8) |
                          ((Lo & 0x2000u) << 5) | ((Hi & 0x003fu) << 12) |
                          ((Lo & 0x07ffu) << 1)
                    : (Sign << 24) | ((~((Lo >> 13) ^ Sign) & 1u) << 23) |
                          ((~((Lo >> 11) ^ Sign) & 1u) << 22) |
                          ((Hi & 0x03ffu) << 12) | ((Lo & 0x07ffu) << 1);
            const unsigned Bits = Conditional ? 21 : 25;
            const auto Target = AddSignedAddend(S, SignExtend(Encoded, Bits));
            const uint64_t Base = Exchange ? (P + 4) & ~uint64_t(3) : P + 4;
            if (!Target || *Target > UINT32_MAX ||
                (*Target & (Exchange ? 3u : 1u)) != 0)
              return Reject("target is out of bounds or unaligned");
            const auto Delta = SignedDifference(*Target, Base);
            if (!Delta || !llvm::isIntN(Bits, *Delta))
              return Reject("target exceeds direct range");
            // ARMNT is Thumb-only. An immediate BLX to an ordinary defined
            // or imported function needs a linker veneer; it cannot enter
            // that function in ARM state just because its address is even.
            if (Exchange && (Img.hasExecutableCodeOwnerAt(*Target) ||
                             Img.findImportAt(*Target)))
              return Reject("needs an unsupported interworking veneer");
            const uint32_t Value = static_cast<uint32_t>(*Delta);
            if (Conditional) {
              Hi = static_cast<uint16_t>((Hi & 0xfbc0u) |
                                         ((Value >> 10) & 0x0400u) |
                                         ((Value >> 12) & 0x003fu));
              Lo = static_cast<uint16_t>(0x8000u | ((Value >> 8) & 0x0800u) |
                                         ((Value >> 5) & 0x2000u) |
                                         ((Value >> 1) & 0x07ffu));
            } else {
              const uint32_t SBit = (Value >> 24) & 1u;
              Hi = static_cast<uint16_t>(0xf000u | (SBit << 10) |
                                         ((Value >> 12) & 0x03ffu));
              Lo = static_cast<uint16_t>(
                  Form | ((~((Value >> 23) ^ SBit) & 1u) << 13) |
                  ((~((Value >> 22) ^ SBit) & 1u) << 11) |
                  ((Value >> 1) & 0x07ffu));
            }
            writeLE<uint16_t>(ApplySeg->Data.data() + RAddr, Hi);
            writeLE<uint16_t>(ApplySeg->Data.data() + RAddr + 2, Lo);
            for (Section &Section : Img.Sections)
              if (Section.VA == ApplyVA &&
                  rangeInBounds(RAddr, 4, Section.Data.size())) {
                std::memcpy(Section.Data.data() + RAddr,
                            ApplySeg->Data.data() + RAddr, 4);
                break;
              }
          } else if (RType == IMAGE_REL_ARM_ADDR32) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            const uint32_t Val =
                static_cast<uint32_t>(S) + static_cast<uint32_t>(InPlace);
            std::memcpy(ApplySeg->Data.data() + RAddr, &Val, 4);
            if (auto FullTarget = AddSignedAddend(S, InPlace);
                FullTarget && *FullTarget <= UINT32_MAX)
              RecordAbsoluteField(Val, *FullTarget, SymOwnerVA, 4);
          } else if (RType == IMAGE_REL_ARM_REL32) {
            if (RAddr + 4 > ApplySeg->Data.size())
              continue;
            int32_t InPlace = 0;
            std::memcpy(&InPlace, ApplySeg->Data.data() + RAddr, 4);
            auto Target = AddSignedAddend(S, InPlace);
            if (!Target || P > InvalidVA - 4)
              continue;
            auto Val = EncodeSignedRel32(*Target, P + 4);
            if (!Val)
              continue;
            std::memcpy(ApplySeg->Data.data() + RAddr, &*Val, 4);
          } else if (RType == IMAGE_REL_ARM_MOV32T) {
            if (RAddr + 8 > ApplySeg->Data.size())
              continue;
            uint16_t MovWHi = 0, MovWLo = 0, MovTHi = 0, MovTLo = 0;
            std::memcpy(&MovWHi, ApplySeg->Data.data() + RAddr, 2);
            std::memcpy(&MovWLo, ApplySeg->Data.data() + RAddr + 2, 2);
            std::memcpy(&MovTHi, ApplySeg->Data.data() + RAddr + 4, 2);
            std::memcpy(&MovTLo, ApplySeg->Data.data() + RAddr + 6, 2);
            if ((MovWHi & 0xfbf0u) != 0xf240u || (MovTHi & 0xfbf0u) != 0xf2c0u)
              continue;
            auto DecodeThumbImm16 = [](uint16_t Hi, uint16_t Lo) {
              return static_cast<uint32_t>(
                  ((Hi & 0x000fu) << 12) | ((Hi & 0x0400u) << 1) |
                  ((Lo & 0x7000u) >> 4) | (Lo & 0x00ffu));
            };
            const uint32_t Encoded = DecodeThumbImm16(MovWHi, MovWLo) |
                                     (DecodeThumbImm16(MovTHi, MovTLo) << 16);
            auto Target = AddSignedAddend(S, static_cast<int32_t>(Encoded));
            if (!Target || *Target > UINT32_MAX)
              continue;
            auto EncodeThumbImm16 = [](uint16_t &Hi, uint16_t &Lo,
                                       uint16_t Value) {
              Hi = static_cast<uint16_t>((Hi & ~0x040fu) |
                                         ((Value >> 12) & 0x000fu) |
                                         ((Value >> 1) & 0x0400u));
              Lo = static_cast<uint16_t>((Lo & ~0x70ffu) |
                                         ((Value << 4) & 0x7000u) |
                                         (Value & 0x00ffu));
            };
            EncodeThumbImm16(MovWHi, MovWLo, static_cast<uint16_t>(*Target));
            EncodeThumbImm16(MovTHi, MovTLo,
                             static_cast<uint16_t>(*Target >> 16));
            std::memcpy(ApplySeg->Data.data() + RAddr, &MovWHi, 2);
            std::memcpy(ApplySeg->Data.data() + RAddr + 2, &MovWLo, 2);
            std::memcpy(ApplySeg->Data.data() + RAddr + 4, &MovTHi, 2);
            std::memcpy(ApplySeg->Data.data() + RAddr + 6, &MovTLo, 2);
            RecordMaterializedTarget(*Target, SymOwnerVA, true);
          } else if (RType == IMAGE_REL_ARM_MOV32A) {
            if (RAddr + 8 > ApplySeg->Data.size())
              continue;
            uint32_t MovW = 0, MovT = 0;
            std::memcpy(&MovW, ApplySeg->Data.data() + RAddr, 4);
            std::memcpy(&MovT, ApplySeg->Data.data() + RAddr + 4, 4);
            if ((MovW & 0x0ff00000u) != 0x03000000u ||
                (MovT & 0x0ff00000u) != 0x03400000u)
              continue;
            auto DecodeARMImm16 = [](uint32_t Insn) {
              return ((Insn >> 4) & 0xf000u) | (Insn & 0x0fffu);
            };
            const uint32_t Encoded =
                DecodeARMImm16(MovW) | (DecodeARMImm16(MovT) << 16);
            auto Target = AddSignedAddend(S, static_cast<int32_t>(Encoded));
            if (!Target || *Target > UINT32_MAX)
              continue;
            auto EncodeARMImm16 = [](uint32_t Insn, uint16_t Value) {
              return (Insn & ~0x000f0fffu) |
                     ((static_cast<uint32_t>(Value) & 0xf000u) << 4) |
                     (static_cast<uint32_t>(Value) & 0x0fffu);
            };
            MovW = EncodeARMImm16(MovW, static_cast<uint16_t>(*Target));
            MovT = EncodeARMImm16(MovT, static_cast<uint16_t>(*Target >> 16));
            std::memcpy(ApplySeg->Data.data() + RAddr, &MovW, 4);
            std::memcpy(ApplySeg->Data.data() + RAddr + 4, &MovT, 4);
            RecordMaterializedTarget(*Target, SymOwnerVA, true);
          }
        }
      }
    }
  }

  Progress.check();
  // --- Imports ---
  Progress.report("parse", 0, 1, "PE/COFF imports");
  coff_loader::parseImports(Obj, Img);
  coff_loader::readHybridImportSlots(Obj, Img, ImageBase);

  if (Img.Entry &&
      (!Img.isCodeAddress(Img.Entry) || !Img.readVA(Img.Entry, 1))) {
    Img.addLoadDiagnostic("pe.entry_unmapped",
                          "PE entry RVA 0x" + llvm::utohexstr(EntryRVA) +
                              " has no mapped executable byte; the entry is "
                              "unknown.");
    Img.Entry = 0;
  }

  Progress.check();
  // --- Exports ---
  const auto ExportNames = PEExportNameIndex::create(Obj);
  uint32_t ExportIndex = 0;
  for (auto I = Obj.export_directory_begin(), E = Obj.export_directory_end();
       I != E; ++I, ++ExportIndex) {
    llvm::StringRef Name;
    if (ExportNames) {
      const auto Found = ExportNames->name(Obj, ExportIndex);
      if (!Found)
        continue;
      Name = *Found;
    } else if (auto Err = I->getSymbolName(Name)) {
      llvm::consumeError(std::move(Err));
      continue;
    }
    uint32_t RVA = 0;
    if (auto Err = I->getExportRVA(RVA)) {
      llvm::consumeError(std::move(Err));
      continue;
    }
    uint32_t Ord = 0;
    if (auto Err = I->getOrdinal(Ord)) {
      llvm::consumeError(std::move(Err));
      continue;
    }

    if (RVA > InvalidVA - ImageBase)
      continue;
    va_t RawAddr = ImageBase + RVA;
    const Segment *TargetSeg = Img.getSegmentFor(RawAddr);
    va_t Addr = RawAddr;
    if (TargetSeg && TargetSeg->isExecutable()) {
      bool Forwarded = false;
      if (auto Err = I->isForwarder(Forwarded))
        return std::move(Err);
      // An x64 thunk of a hybrid image exports the ARM64EC code it leads to.
      const va_t CodeAddr = coff_loader::hybridEntry(
          Img, normalizeCodeAddress(RawAddr, Img.Arch, Img.Mode));
      if (Forwarded)
        // A merged .edata section can be executable. The export names a
        // forwarder string, so entry recovery must not assign it a code ABI.
        Img.DataInCode.insert(CodeAddr);
      else
        Addr = CodeAddr;
    }

    Export Exp;
    Exp.Name = Name.str();
    Exp.Ordinal = Ord;
    Exp.Addr = Addr;
    Img.Exports.push_back(std::move(Exp));
  }

  if (llvm::Error Failure =
          coff_loader::addHybridViewExports(Obj, Img, ImageBase))
    return std::move(Failure);

  Progress.check();
  // --- Delay Imports ---
  coff_loader::parseDelayImports(Obj, Img);

  Progress.check();
  // CodeView identifies the PDB. Linker contributions distinguish an address
  // of read-only data from an address of code on the same executable page.
  std::vector<coff_loader::LinkerDataRange> DataGroups;
  const auto *Relocations =
      Obj.getDataDirectory(llvm::COFF::BASE_RELOCATION_TABLE);
  coff_loader::parseDebugDirectory(
      Obj, Img, llvm::arrayRefFromStringRef(Buffer.getBuffer()),
      Relocations && Relocations->Size ? &DataGroups : nullptr);

  Progress.check();
  Progress.report("parse", 0, 1, "PE/COFF base relocations");
  if (auto Error =
          coff_loader::parseBaseRelocations(Obj, Img, ImageBase, DataGroups))
    return std::move(Error);

  // Named definitions own their entries before unwind discovery supplies
  // ranges. Otherwise .pdata creates an anonymous duplicate for every typed
  // symbol at the same address.
  // Declined, a linked image's COFF symbol table reads as stripped.
  if (Img.IsRelocatable || Img.ReadsStaticSymbols)
    coff_loader::parseSymbolTable(Obj, Img, ImageBase, SectionVAs);

  Progress.check();
  // --- Exceptions (.pdata) ---
  Progress.report("parse", 0, 1, "PE/COFF unwind records");
  coff_loader::parseExceptions(Obj, Img, ImageBase);

  Progress.check();
  // --- TLS callbacks ---
  Progress.report("parse", 0, 1, "PE/COFF runtime entries");
  coff_loader::parseTLSDirectory(Obj, Img, ImageBase);

  Progress.check();
  // --- Load Configuration (security cookie, CF Guard) ---
  coff_loader::parseLoadConfiguration(Obj, Img, ImageBase);
  // A checked cookie check returns only when its argument is the cookie, and
  // what it jumps to otherwise never returns, named or not.
  auto CookieChecks = coff_loader::getX86SecurityCookieChecks(Img);
  Img.DynInfo.SecurityCookieCheckVAs = std::move(CookieChecks.Checks);
  Img.DynInfo.SecurityFailureVAs = std::move(CookieChecks.Failures);
  // An x64 image's `__report_gsfailure` never returns either: a check's
  // success path then leaves RAX as its caller set it, which the caller
  // returns.
  if (Img.Arch == Arch::X64) {
    auto X64CookieChecks = coff_loader::getX64SecurityCookieChecks(Img);
    Img.DynInfo.SecurityCookieCheckVAs = std::move(X64CookieChecks.Checks);
    Img.DynInfo.SecurityFailureVAs = std::move(X64CookieChecks.Failures);
  }

  if (!IsRelocatable && Img.Entry != 0)
    Img.recordRuntimeFunction(Img.Entry);

  if (llvm::Error E = applyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(E);
  if (llvm::Error E = verifyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(E);
  // MinGW supplies exact function extents through .eh_frame even on x86,
  // where no .pdata directory exists. Publish those ranges before a padding
  // or data-pointer heuristic can turn an interior instruction into a symbol.
  // Personality resolution still follows import-veneer discovery below.
  dwarf_eh::recordFrameExtents(Img);
  // Authenticate dispatch storage before a heuristic can name its case
  // labels as functions. One loader pass owns CALL/JMP slot evidence in both
  // executable and ordinary data sections.
  coff_loader::recordSymbolTableDataInCode(Img);
  coff_loader::recordStructuralDataInCode(Img);
  coff_loader::recordRelocatedPointerRunsInCode(Img);
  coff_loader::recordIndexedTableBasesInCode(Img);
  readAArch64LinuxKernelMetadata(
      Img, llvm::arrayRefFromStringRef(Buffer.getBuffer()));
  runPostLoadDiscovery(
      Img,
      "coff: loaded " +
          pathToUTF8(std::filesystem::u8path(Buffer.getBufferIdentifier().str())
                         .filename()),
      Progress);
  Progress.report("parse", 0, 1, "PE/COFF code literals");
  coff_loader::recordConstantCodeSlots(Img);
  Progress.report("parse", 0, 1, "language runtime");
  // Classified before any table is read.  A PE is the format where schema and
  // language diverge most: Delphi and MSVC share the registration chain, Rust
  // and C++ share the `FuncInfo`, and a MinGW image carries Itanium tables
  // inside a PE.  None of those are separable from the table alone.
  Img.ExceptionMetadata.Runtime = detectLanguageRuntime(Img);
  Progress.report("parse", 0, 1, "Go exception records");
  // A Go PE has an exception directory covering only the cgo and runtime
  // assembly that Windows itself unwinds; everything Go compiled is described
  // by the pclntab instead.  Reading it first is what names the one routine Go
  // installs as a personality, which lives in the pclntab and in no PE symbol
  // table, and would otherwise leave that record permanently unclassified.
  Progress.check();
  go_loader::parseGoExceptions(Img);
  // Handler names may sit behind executable import veneers found during
  // post-load discovery.  Decode language tables only after those mappings and
  // the COFF symbol table are both available.
  Progress.check();
  coff_loader::resolveExceptionHandlers(Img);
  Progress.report("parse", 0, 1, "PE/COFF language exceptions");
  // x86-32 has no exception directory; its tables are reachable only from the
  // prologue that installs the FS:[0] registration record, so recovery needs
  // the discovered function bodies that scan runs over.  Delphi shares that
  // mechanism but nothing else, and its descriptors would read as unclassified
  // SEH handlers, so its frames are claimed first.
  Progress.check();
  coff_loader::parseDelphiExceptions(Img);
  Progress.check();
  coff_loader::parseX86RegistrationExceptions(Img);
  // A MinGW or `*-pc-windows-gnu` image carries both table families: the PE
  // exception directory Windows itself unwinds through, and a `.eh_frame` with
  // the Itanium LSDAs GCC's personality reads.  Decoding only the first would
  // report every C++ frame in such an image as having no handler at all.
  Progress.check();
  dwarf_eh::parseItaniumExceptions(Img);
  // Rust and Objective-C share whichever of those two table families their
  // target uses, so their readings of them run last, over records that are
  // already normalized.
  Progress.check();
  rust_eh::parseRustExceptions(Img);
  Progress.check();
  objc_eh::parseObjCExceptions(Img);
  Progress.report("parse", 1, 1);
  if (PendingDigest.valid()) {
    Img.InputFileSHA256 = PendingDigest.get();
    Progress.report("hash", Bytes.size(), Bytes.size());
  }
  return Img;
}

void COFFLoader::identify(llvm::MemoryBufferRef Buffer,
                          std::vector<LoadCandidate> &Rows) {
  LoadCandidate Row;
  Row.Row = llvm::identify_magic(Buffer.getBuffer()) ==
                    llvm::file_magic::pecoff_executable
                ? LoadRow::PE
                : LoadRow::COFF;
  Row.Format = BinaryFormat::COFF;
  // A PE or COFF header names the file more exactly than any other loader.
  Row.First = true;
  auto Obj = llvm::object::COFFObjectFile::create(Buffer);
  if (!Obj) {
    Row.Description =
        llvm::formatv(getLoadRowText(Row.Row).data(), machineName(0)).str();
    Row.Reason = llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                               llvm::toString(Obj.takeError()))
                     .str();
    Rows.push_back(std::move(Row));
    return;
  }
  const uint16_t Machine = (*Obj)->getMachine();
  // Any file that starts with two zero bytes reads as an object for no
  // machine; one without sections is not an object, but data such as a
  // firmware image.
  if (Row.Row == LoadRow::COFF &&
      Machine == llvm::COFF::IMAGE_FILE_MACHINE_UNKNOWN &&
      (*Obj)->getNumberOfSections() == 0)
    return;
  Row.Description =
      llvm::formatv(getLoadRowText(Row.Row).data(), machineName(Machine)).str();
  // The processor load() reads the image as.
  Row.TheArch = coff_loader::objectArchitecture(**Obj);
  Row.Loadable = Row.TheArch != Arch::Unknown;
  if (Row.Loadable)
    Row.Bits = Row.TheArch == Arch::X64 || Row.TheArch == Arch::AArch64 ||
                       isRISCV64(Row.TheArch)
                   ? 64
                   : 32;
  else
    Row.Reason = llvm::formatv(getLoadReasonText(LoadReason::Processor).data(),
                               machineName(Machine))
                     .str();
  // A hybrid image reads as its native view, AArch64 code, or as its x64
  // view, the code an x64 process runs (Loader::setHybridView).
  const bool Hybrid = Row.Row == LoadRow::PE && (*Obj)->getCHPEMetadata() &&
                      (Machine == llvm::COFF::IMAGE_FILE_MACHINE_ARM64EC ||
                       Machine == llvm::COFF::IMAGE_FILE_MACHINE_ARM64X);
  LoadCandidate View = Row;
  Rows.push_back(std::move(Row));
  if (Hybrid) {
    View.First = false;
    View.TheArch = Arch::X64;
    View.Description = llvm::formatv(getLoadRowText(LoadRow::PE).data(),
                                     machineName(Machine) + ", x64 view")
                           .str();
    View.HybridView = "x64";
    Rows.push_back(std::move(View));
  }
}

} // namespace neverd
