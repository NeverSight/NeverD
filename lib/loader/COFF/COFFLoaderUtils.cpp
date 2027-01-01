//===- COFFLoaderUtils.cpp - COFF/PE loader helpers ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/COFFLoaderUtils.h"

#include "COFFObjectView.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/InstructionRelocations.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/CVDebugRecord.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#define DEBUG_TYPE "neverd-coff-loader"

namespace neverd {
namespace coff_loader {

std::string ordinalImportName(Arch Architecture, llvm::StringRef Module,
                              uint16_t Ordinal) {
  struct Binding {
    const char *ModuleName;
    uint16_t Number;
    const char *Names[3]; // x86, x64, ARM64
  };
  static constexpr Binding Bindings[] = {
#include "WindowsOrdinalImports.inc"
  };
  const auto It = std::lower_bound(
      std::begin(Bindings), std::end(Bindings), Ordinal,
      [&](const Binding &Entry, uint16_t Number) {
        const int Order =
            llvm::StringRef(Entry.ModuleName).compare_insensitive(Module);
        return Order < 0 || (Order == 0 && Entry.Number < Number);
      });
  if (It != std::end(Bindings) && It->Number == Ordinal &&
      Module.equals_insensitive(It->ModuleName)) {
    const char *Name = nullptr;
    switch (Architecture) {
    case Arch::X86:
      Name = It->Names[0];
      break;
    case Arch::X64:
      Name = It->Names[1];
      break;
    case Arch::AArch64:
      Name = It->Names[2];
      break;
    default:
      break;
    }
    if (Name)
      return Name;
  }
  return (kOrdinalPrefix + llvm::Twine(Ordinal)).str();
}

using namespace llvm::COFF;
using namespace llvm::object;

static bool isEFILoadableSubsystem(uint16_t Subsystem) {
  return Subsystem == IMAGE_SUBSYSTEM_EFI_APPLICATION ||
         Subsystem == IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER ||
         Subsystem == IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER;
}

Arch objectArchitecture(const COFFObjectFile &Obj) {
  switch (Obj.getMachine()) {
  case IMAGE_FILE_MACHINE_AMD64:
    return Arch::X64;
  case IMAGE_FILE_MACHINE_I386:
    return Arch::X86;
  case IMAGE_FILE_MACHINE_ARM64:
    return Arch::AArch64;
  // A hybrid image: its ARM64 and ARM64EC code is AArch64 code, and the CHPE
  // code map says where its x64 code lies (readHybridMetadata()).
  case IMAGE_FILE_MACHINE_ARM64EC:
  case IMAGE_FILE_MACHINE_ARM64X:
    return Arch::AArch64;
  case IMAGE_FILE_MACHINE_ARMNT:
    return Arch::ARM;
  case IMAGE_FILE_MACHINE_RISCV32:
    if (const auto *PE = Obj.getPE32Header();
        PE && isEFILoadableSubsystem(PE->Subsystem))
      return Arch::RISCV32;
    return Arch::Unknown;
  case IMAGE_FILE_MACHINE_RISCV64:
    if (const auto *PE = Obj.getPE32PlusHeader();
        PE && isEFILoadableSubsystem(PE->Subsystem))
      return Arch::RISCV64;
    return Arch::Unknown;
  default:
    return Arch::Unknown;
  }
}

namespace {

enum class DelayAddressMode { RVA, VA };

constexpr uint32_t kDelayAddressIsRVA = 1;

std::optional<va_t> resolveDelayField(uint32_t Raw, DelayAddressMode Mode,
                                      const BinaryImage &Img) {
  if (Raw == 0)
    return std::nullopt;
  va_t Addr = Raw;
  if (Mode == DelayAddressMode::RVA) {
    if (Raw > InvalidVA - Img.Base)
      return std::nullopt;
    Addr = Img.Base + Raw;
  }
  if (!Img.containsVA(Addr))
    return std::nullopt;
  return Addr;
}

std::optional<std::string> readMappedCString(const BinaryImage &Img,
                                             va_t Addr) {
  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable())
    return std::nullopt;
  size_t Off = static_cast<size_t>(Addr - Seg->VA);
  if (Off >= Seg->Data.size())
    return std::nullopt;
  const char *Begin = reinterpret_cast<const char *>(Seg->Data.data() + Off);
  size_t MaxLen = Seg->Data.size() - Off;
  const void *End = std::memchr(Begin, '\0', MaxLen);
  if (!End)
    return std::nullopt;
  return std::string(Begin, static_cast<const char *>(End));
}

size_t mappedEntryCapacity(const BinaryImage &Img, va_t Addr,
                           uint32_t EntrySize) {
  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable() || EntrySize == 0)
    return 0;
  size_t Off = static_cast<size_t>(Addr - Seg->VA);
  if (Off >= Seg->Data.size())
    return 0;
  return (Seg->Data.size() - Off) / EntrySize;
}

struct ResolvedDelayDescriptor {
  DelayAddressMode Mode;
  va_t IATAddr;
  va_t INTAddr;
  std::string Module;
};

std::optional<ResolvedDelayDescriptor>
resolveDelayDescriptor(const delay_import_directory_table_entry &Desc,
                       const BinaryImage &Img) {
  auto TryMode =
      [&](DelayAddressMode Mode) -> std::optional<ResolvedDelayDescriptor> {
    auto NameAddr = resolveDelayField(Desc.Name, Mode, Img);
    auto IATAddr = resolveDelayField(Desc.DelayImportAddressTable, Mode, Img);
    auto INTAddr = resolveDelayField(Desc.DelayImportNameTable, Mode, Img);
    if (!NameAddr || !IATAddr || !INTAddr)
      return std::nullopt;
    auto Module = readMappedCString(Img, *NameAddr);
    uint32_t PtrSize = Img.getPointerSize();
    if (!Module || Module->empty() || !Img.readVA(*IATAddr, PtrSize) ||
        !Img.readVA(*INTAddr, PtrSize))
      return std::nullopt;
    return ResolvedDelayDescriptor{Mode, *IATAddr, *INTAddr,
                                   std::move(*Module)};
  };

  // dlattrRva explicitly selects RVA fields.  Zero-attribute descriptors in
  // current PE files are also documented as RVAs, while old delayimp images
  // used absolute VAs; mapped-address validation makes both forms safe.
  if ((static_cast<uint32_t>(Desc.Attributes) & kDelayAddressIsRVA) != 0)
    return TryMode(DelayAddressMode::RVA);
  if (auto Resolved = TryMode(DelayAddressMode::RVA))
    return Resolved;
  return TryMode(DelayAddressMode::VA);
}

} // anonymous namespace

namespace {

llvm::Error codeViewRangeError(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "coff CodeView: " + Message);
}

llvm::Error validateRawBackedSections(
    llvm::ArrayRef<detail::RawBackedSectionRange> Sections, uint64_t FileSize) {
  constexpr uint64_t RVAAddressSpace = uint64_t{1} << 32;
  for (const detail::RawBackedSectionRange &Section : Sections) {
    const uint64_t VirtualEnd =
        static_cast<uint64_t>(Section.RVA) + Section.VirtualSize;
    if (VirtualEnd > RVAAddressSpace)
      return codeViewRangeError("section virtual range overflows");
    if (Section.RawSize == 0)
      continue;
    const uint64_t RawEnd =
        static_cast<uint64_t>(Section.FileOffset) + Section.RawSize;
    if (Section.FileOffset == 0 || RawEnd > FileSize)
      return codeViewRangeError("section raw range is outside the file");
  }
  return llvm::Error::success();
}

llvm::Expected<uint64_t> resolveUniqueRawFileRange(
    llvm::ArrayRef<detail::RawBackedSectionRange> Sections, uint64_t FileSize,
    uint32_t FileOffset, uint32_t Size) {
  if (FileOffset == 0 || Size == 0)
    return codeViewRangeError("raw range is absent or empty");
  if (auto Error = validateRawBackedSections(Sections, FileSize))
    return std::move(Error);

  const uint64_t RequestedBegin = FileOffset;
  const uint64_t RequestedEnd = RequestedBegin + Size;
  if (RequestedEnd > FileSize)
    return codeViewRangeError("raw range is outside the file");

  const detail::RawBackedSectionRange *Owner = nullptr;
  bool CrossesOwner = false;
  for (const detail::RawBackedSectionRange &Section : Sections) {
    if (Section.RawSize == 0)
      continue;
    const uint64_t SectionBegin = Section.FileOffset;
    const uint64_t SectionEnd = SectionBegin + Section.RawSize;
    if (RequestedBegin >= SectionEnd || SectionBegin >= RequestedEnd)
      continue;
    if (RequestedBegin < SectionBegin || RequestedEnd > SectionEnd) {
      CrossesOwner = true;
      continue;
    }
    if (Owner)
      return codeViewRangeError("raw range has overlapping section owners");
    Owner = &Section;
  }
  if (CrossesOwner)
    return codeViewRangeError("raw range crosses its section boundary");
  if (!Owner)
    // VC6 / PDB 2.00 often stores the CodeView NB10 blob in the PE overlay
    // immediately after the last section, with AddressOfRawData left zero.
    // A range that shares no bytes with any section and fits in the file is
    // that overlay, not a missing owner.
    return RequestedBegin;

  const uint64_t OwnerBegin = Owner->FileOffset;
  const uint64_t Delta = RequestedBegin - OwnerBegin;
  if (Delta + Size > Owner->VirtualSize)
    return codeViewRangeError("raw range crosses the section virtual tail");
  return RequestedBegin;
}

} // namespace

llvm::Expected<uint64_t> detail::resolveUniqueRawBackedFileOffset(
    llvm::ArrayRef<RawBackedSectionRange> Sections, uint64_t FileSize,
    uint32_t RVA, uint32_t Size) {
  if (RVA == 0 || Size == 0)
    return codeViewRangeError("RVA range is absent or empty");
  if (auto Error = validateRawBackedSections(Sections, FileSize))
    return std::move(Error);

  constexpr uint64_t RVAAddressSpace = uint64_t{1} << 32;
  const uint64_t RequestedBegin = RVA;
  const uint64_t RequestedEnd = RequestedBegin + Size;
  if (RequestedEnd > RVAAddressSpace)
    return codeViewRangeError("RVA range overflows");

  const RawBackedSectionRange *Owner = nullptr;
  for (const RawBackedSectionRange &Section : Sections) {
    if (Section.VirtualSize == 0)
      continue;
    const uint64_t SectionBegin = Section.RVA;
    const uint64_t SectionEnd = SectionBegin + Section.VirtualSize;
    if (RequestedBegin >= SectionEnd || SectionBegin >= RequestedEnd)
      continue;
    if (Owner)
      return codeViewRangeError("RVA range has overlapping section owners");
    Owner = &Section;
  }
  if (!Owner)
    return codeViewRangeError("RVA range has no section owner");

  const uint64_t OwnerBegin = Owner->RVA;
  const uint64_t OwnerEnd = OwnerBegin + Owner->VirtualSize;
  if (RequestedBegin < OwnerBegin || RequestedEnd > OwnerEnd)
    return codeViewRangeError("RVA range crosses its section boundary");
  const uint64_t Delta = RequestedBegin - OwnerBegin;
  if (Owner->RawSize == 0 || Delta + Size > Owner->RawSize)
    return codeViewRangeError("RVA range crosses the section raw tail");

  const uint64_t FileOffset = Owner->FileOffset + Delta;
  if (FileOffset + Size > FileSize)
    return codeViewRangeError("resolved RVA range is outside the file");
  return FileOffset;
}

llvm::Expected<llvm::ArrayRef<uint8_t>>
detail::resolveCodeViewPayload(llvm::ArrayRef<uint8_t> FileData,
                               llvm::ArrayRef<RawBackedSectionRange> Sections,
                               uint32_t RVA, uint32_t RawFileOffset,
                               uint32_t Size) {
  if (Size == 0 || (RVA == 0 && RawFileOffset == 0))
    return codeViewRangeError("payload is absent or empty");

  std::optional<uint64_t> RVAOffset;
  if (RVA != 0) {
    auto Offset =
        resolveUniqueRawBackedFileOffset(Sections, FileData.size(), RVA, Size);
    if (!Offset)
      return Offset.takeError();
    RVAOffset = *Offset;
  }

  std::optional<uint64_t> RawOffset;
  if (RawFileOffset != 0) {
    auto Offset = resolveUniqueRawFileRange(Sections, FileData.size(),
                                            RawFileOffset, Size);
    if (!Offset)
      return Offset.takeError();
    RawOffset = *Offset;
  }

  if (RVAOffset && RawOffset && *RVAOffset != *RawOffset)
    return codeViewRangeError(
        "RVA and PointerToRawData identify different file offsets");
  const uint64_t Offset = RVAOffset ? *RVAOffset : *RawOffset;
  return FileData.slice(static_cast<size_t>(Offset), Size);
}

llvm::Expected<detail::CodeViewRSDSRecord>
detail::parseCodeViewRSDS(llvm::ArrayRef<uint8_t> Bytes) {
  using PDB70 = llvm::codeview::PDB70DebugInfo;
  if (Bytes.size() < sizeof(PDB70) + 1)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView RSDS record is truncated");

  PDB70 Info{};
  std::memcpy(&Info, Bytes.data(), sizeof(Info));
  if (Info.CVSignature != llvm::OMF::Signature::PDB70)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView record is not RSDS/PDB70");

  CodeViewRSDSRecord Record;
  std::copy(std::begin(Info.Signature), std::end(Info.Signature),
            Record.Identity.Guid.begin());
  Record.Identity.Age = Info.Age;
  if (!Record.Identity.isValid())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView RSDS identity is invalid");

  llvm::ArrayRef<uint8_t> PathBytes = Bytes.drop_front(sizeof(PDB70));
  const auto End = std::find(PathBytes.begin(), PathBytes.end(), uint8_t{0});
  if (End == PathBytes.end())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView RSDS path is unterminated");
  Record.Path.assign(reinterpret_cast<const char *>(PathBytes.data()),
                     static_cast<size_t>(End - PathBytes.begin()));
  return Record;
}

llvm::Expected<detail::CodeViewRSDSRecord>
detail::parseCodeViewNB10(llvm::ArrayRef<uint8_t> Bytes) {
  using PDB20 = llvm::codeview::PDB20DebugInfo;
  if (Bytes.size() < sizeof(PDB20) + 1)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView NB10 record is truncated");

  PDB20 Info{};
  std::memcpy(&Info, Bytes.data(), sizeof(Info));
  if (Info.CVSignature != llvm::OMF::Signature::PDB20)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView record is not NB10/PDB20");

  CodeViewRSDSRecord Record;
  Record.Identity.Kind = PDBIdentityKind::NB10;
  Record.Identity.Signature = Info.Signature;
  Record.Identity.Age = Info.Age;
  if (!Record.Identity.isValid())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView NB10 identity is invalid");

  llvm::ArrayRef<uint8_t> PathBytes = Bytes.drop_front(sizeof(PDB20));
  const auto End = std::find(PathBytes.begin(), PathBytes.end(), uint8_t{0});
  if (End == PathBytes.end())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView NB10 path is unterminated");
  Record.Path.assign(reinterpret_cast<const char *>(PathBytes.data()),
                     static_cast<size_t>(End - PathBytes.begin()));
  return Record;
}

llvm::Expected<detail::CodeViewRSDSRecord>
detail::parseCodeViewIdentity(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.size() < 4)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "CodeView record is truncated");
  uint32_t Signature = 0;
  std::memcpy(&Signature, Bytes.data(), sizeof(Signature));
  if (Signature == llvm::OMF::Signature::PDB70)
    return parseCodeViewRSDS(Bytes);
  if (Signature == llvm::OMF::Signature::PDB20)
    return parseCodeViewNB10(Bytes);
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "CodeView record is not RSDS/NB10");
}

void detail::CodeViewIdentityRegistry::observe(
    const CodeViewRSDSRecord &Record) {
  if (!Record.Identity.isValid()) {
    observeMalformed();
    return;
  }

  if (!Record.Path.empty() && (Path.empty() || Record.Path < Path))
    Path = Record.Path;

  if (State == PDBIdentityState::Ambiguous)
    return;
  if (State == PDBIdentityState::Absent) {
    State = PDBIdentityState::Unique;
    Identity = Record.Identity;
    return;
  }
  if (!Identity || *Identity != Record.Identity) {
    State = PDBIdentityState::Ambiguous;
    Identity.reset();
  }
}

void detail::CodeViewIdentityRegistry::observeMalformed() {
  State = PDBIdentityState::Ambiguous;
  Identity.reset();
}

size_t
parseDelayImportDescriptor(const delay_import_directory_table_entry &Desc,
                           BinaryImage &Img) {
  auto Resolved = resolveDelayDescriptor(Desc, Img);
  if (!Resolved)
    return 0;

  const uint32_t PtrSize = Img.getPointerSize();
  size_t Count = std::min(mappedEntryCapacity(Img, Resolved->IATAddr, PtrSize),
                          mappedEntryCapacity(Img, Resolved->INTAddr, PtrSize));
  size_t Added = 0;
  for (size_t I = 0; I < Count; ++I) {
    if (I > (InvalidVA - Resolved->INTAddr) / PtrSize ||
        I > (InvalidVA - Resolved->IATAddr) / PtrSize)
      break;
    va_t INTSlot = Resolved->INTAddr + I * PtrSize;
    va_t IATSlot = Resolved->IATAddr + I * PtrSize;
    const uint8_t *P = Img.readVA(INTSlot, PtrSize);
    if (!P || !Img.readVA(IATSlot, PtrSize))
      break;
    uint64_t Raw = readPtr(P, Img.is64Bit());
    if (Raw == 0)
      break;

    Import Imp;
    Imp.Module = (llvm::Twine(Resolved->Module) + kDelayImportSuffix).str();
    Imp.IATAddr = IATSlot;
    Imp.IsDelayImport = true;

    const uint64_t OrdinalMask =
        Img.is64Bit() ? (uint64_t(1) << 63) : (uint64_t(1) << 31);
    if ((Raw & OrdinalMask) != 0) {
      if (Raw & ~(OrdinalMask | uint64_t{0xffff}))
        continue;
      Imp.Ordinal = static_cast<uint16_t>(Raw & 0xffffu);
      Imp.Name = ordinalImportName(Img.Arch, Resolved->Module, Imp.Ordinal);
    } else {
      if (Raw > std::numeric_limits<uint32_t>::max())
        continue;
      auto HintNameAddr =
          resolveDelayField(static_cast<uint32_t>(Raw), Resolved->Mode, Img);
      if (!HintNameAddr || *HintNameAddr > InvalidVA - sizeof(uint16_t))
        continue;
      auto Name = readMappedCString(Img, *HintNameAddr + sizeof(uint16_t));
      if (!Name || Name->empty())
        continue;
      Imp.Name = std::move(*Name);
    }

    Img.recordImportStorageSlot(IATSlot, Imp.Name, 0,
                                ImportStorageEvidence::ImportDirectory);
    Img.Imports.push_back(std::move(Imp));
    ++Added;
  }
  return Added;
}

void parseDelayImports(const COFFObjectFile &Obj, BinaryImage &Img) {
  const auto *Directory = Obj.getDataDirectory(DELAY_IMPORT_DESCRIPTOR);
  if (!Directory || (!Directory->RelativeVirtualAddress && !Directory->Size))
    return;
  if (!Directory->RelativeVirtualAddress ||
      Directory->Size < sizeof(delay_import_directory_table_entry)) {
    Img.addLoadDiagnostic("pe.delay_import_directory_invalid",
                          "PE delay-import directory is incomplete; "
                          "delay imports were ignored.");
    return;
  }
  [[maybe_unused]] size_t Added = 0;
  for (auto I = Obj.delay_import_directory_begin(),
            E = Obj.delay_import_directory_end();
       I != E; ++I) {
    const delay_import_directory_table_entry *Desc = nullptr;
    if (auto Err = I->getDelayImportTable(Desc)) {
      llvm::consumeError(std::move(Err));
      continue;
    }
    if (Desc)
      Added += parseDelayImportDescriptor(*Desc, Img);
  }
  LLVM_DEBUG(llvm::dbgs() << "coff: parsed " << Added << " delay imports\n");
}

void parseSymbolTable(const COFFObjectFile &Obj, BinaryImage &Img,
                      uint64_t ImageBase, llvm::ArrayRef<va_t> SectionVAs) {
  for (const auto &SymRef : Obj.symbols()) {
    COFFSymbolRef CoffSym = Obj.getCOFFSymbol(SymRef);

    auto NameOrErr = Obj.getSymbolName(CoffSym);
    if (!NameOrErr) {
      llvm::consumeError(NameOrErr.takeError());
      continue;
    }
    if (NameOrErr->empty())
      continue;

    if (CoffSym.getSectionNumber() == llvm::COFF::IMAGE_SYM_UNDEFINED)
      continue;
    if (!Img.IsRelocatable && isDebugRecord(CoffSym))
      continue;

    uint64_t Addr = CoffSym.getValue();
    if (CoffSym.getSectionNumber() > 0) {
      const size_t SectionNumber =
          static_cast<size_t>(CoffSym.getSectionNumber());
      if (SectionNumber < SectionVAs.size() &&
          SectionVAs[SectionNumber] != InvalidVA) {
        if (CoffSym.getValue() > InvalidVA - SectionVAs[SectionNumber])
          continue;
        Addr = SectionVAs[SectionNumber] + CoffSym.getValue();
      } else {
        auto SecOrErr = Obj.getSection(CoffSym.getSectionNumber());
        if (SecOrErr) {
          uint64_t Offset = static_cast<uint64_t>((*SecOrErr)->VirtualAddress) +
                            CoffSym.getValue();
          if (Offset > InvalidVA - ImageBase)
            continue;
          Addr = ImageBase + Offset;
        } else {
          llvm::consumeError(SecOrErr.takeError());
        }
      }
    }
    bool IsFunc =
        CoffSym.getComplexType() == llvm::COFF::IMAGE_SYM_DTYPE_FUNCTION;
    if (IsFunc)
      Addr = normalizeCodeAddress(Addr, Img.Arch, Img.Mode);
    if (Addr == 0)
      continue;

    Symbol S;
    S.Name = NameOrErr->str();
    S.Addr = Addr;
    S.IsFunc = IsFunc;
    S.IsSection = !Img.IsRelocatable && isSectionDefinition(CoffSym);
    Img.Symbols.push_back(std::move(S));
  }
  LLVM_DEBUG(llvm::dbgs() << "coff: parsed " << Img.Symbols.size()
                          << " symbols from symbol table\n");
}

namespace {
/// Publish what the relocated pointers to and in data objects among code are,
/// once \p InData says which addresses those objects hold.
void publishDataInCodePointers(BinaryImage &Img,
                               llvm::function_ref<bool(va_t)> InData) {
  // A pointer to such an object, or into it, points to data.
  recordDataPointerTargets(Img, InData);
  // A pointer such an object holds, which the base relocations recorded as
  // an instruction's operand for its section's sake, is a pointer slot of
  // data: GNU ld's __CTOR_LIST__ lists the constructors to run.
  const uint32_t Width = Img.getPointerSize();
  std::vector<AbsolutePointerRelocationEffect> Slots;
  for (const auto &[SlotVA, Field] : Img.CodeAddressRelocOperands)
    if (Field.Width == Width && !Field.PCRelativeFromInstructionEnd &&
        Field.Kind == RelocatedAddressFieldKind::Generic && InData(SlotVA))
      Slots.push_back(decideAbsolutePointerRelocation(
          Img, SlotVA, Field.TargetVA, Field.TargetOwnerVA, [&](va_t Addr) {
            PointerRelocationAddressClass Class =
                classifyPointerRelocationAddress(Img, Addr);
            if (Addr == SlotVA)
              Class.Executable = false;
            return Class;
          }));
  for (const AbsolutePointerRelocationEffect &Slot : Slots)
    if (Slot.What != AbsolutePointerRelocationEffect::Kind::None) {
      Img.CodeAddressRelocOperands.erase(Slot.SlotVA);
      applyAbsolutePointerRelocation(Img, Slot);
    }
}

} // namespace

void recordSymbolTableDataInCode(BinaryImage &Img) {
  if (Img.IsRelocatable || !Img.ReadsStaticSymbols)
    return;
  Decoder Dec;
  if (!Dec.init(Img))
    return;
  std::vector<va_t> Objects;
  for (const Symbol &Sym : Img.Symbols) {
    // A local label (`.l_startw`, an import thunk's `.text`) names code.
    if (Sym.IsFunc || Sym.IsSection || Sym.Name.empty() ||
        Sym.Name.front() == '.' || !Img.isCodeAddress(Sym.Addr) ||
        Img.findImportStubAt(Sym.Addr))
      continue;
    // An assembler's code label has no function type either; code begins
    // with an instruction, and a table such as GNU ld's -1-headed
    // __CTOR_LIST__ does not.
    size_t Available = 16;
    const uint8_t *Bytes = nullptr;
    while (Available && !(Bytes = Img.readVA(Sym.Addr, Available)))
      --Available;
    DecodedInsn Insn{};
    if (!Available ||
        (Dec.selectMode(Img, Sym.Addr) &&
         Dec.decodeOneLight(Bytes, Available, Sym.Addr, Insn) > 0))
      continue;
    Objects.push_back(Sym.Addr);
  }
  if (!recordDataInCode(Img, Objects))
    return;
  // Such an object runs from its symbol up to the next one.
  std::vector<va_t> Starts;
  for (const Symbol &Sym : Img.Symbols)
    if (!Sym.IsSection && !Sym.Name.empty())
      Starts.push_back(Sym.Addr);
  llvm::sort(Starts);
  auto InData = [&](va_t Addr) {
    const auto Object = Img.DataInCode.upper_bound(Addr);
    if (Object == Img.DataInCode.begin())
      return false;
    const va_t Start = *std::prev(Object);
    const auto Next = std::upper_bound(Starts.begin(), Starts.end(), Start);
    return Next == Starts.end() || *Next > Addr;
  };
  publishDataInCodePointers(Img, InData);
}

void recordStructuralDataInCode(BinaryImage &Img) {
  if (Img.IsRelocatable || (Img.Arch != Arch::X86 && Img.Arch != Arch::X64))
    return;
  const uint32_t Width = Img.getPointerSize();
  const uint64_t AllOnes = Width == 8 ? ~uint64_t{0} : uint64_t{0xFFFFFFFF};
  const auto word = [&](va_t VA) -> std::optional<uint64_t> {
    const uint8_t *Bytes = Img.readVA(VA, Width);
    if (!Bytes)
      return std::nullopt;
    return readPtr(Bytes, Width == 8);
  };
  // The end of the list each tried address heads, past its zero word, or
  // none; and the lists found.
  std::map<va_t, std::optional<va_t>> Tried;
  std::map<va_t, va_t> Lists;
  const auto listAt = [&](va_t Head) -> std::optional<va_t> {
    if (auto Known = Tried.find(Head); Known != Tried.end())
      return Known->second;
    Tried[Head] = std::nullopt;
    if (!Img.isCodeAddress(Head) || word(Head) != AllOnes)
      return std::nullopt;
    for (va_t At = Head + Width; Img.isCodeAddress(At); At += Width) {
      const std::optional<uint64_t> Value = word(At);
      if (!Value)
        return std::nullopt;
      if (*Value == 0)
        return Tried[Head] = Lists[Head] = At + Width;
      const auto Field = Img.CodeAddressRelocOperands.find(At);
      if (Field == Img.CodeAddressRelocOperands.end() ||
          Field->second.Width != Width ||
          Field->second.PCRelativeFromInstructionEnd ||
          Field->second.Kind != RelocatedAddressFieldKind::Generic)
        return std::nullopt;
    }
    return std::nullopt;
  };
  // A relocated pointer in data names the list's head or its first entry,
  // as GNU ld's __do_global_dtors takes __DTOR_LIST__ + 1.
  std::vector<va_t> Objects;
  for (va_t Slot : Img.CodePtrRelocSlots) {
    if (Img.isCodeAddress(Slot))
      continue;
    const std::optional<uint64_t> Target = word(Slot);
    if (!Target || !Img.isCodeAddress(*Target))
      continue;
    for (va_t Head :
         {static_cast<va_t>(*Target), static_cast<va_t>(*Target - Width)}) {
      if (Head > *Target)
        continue;
      if (const std::optional<va_t> End = listAt(Head)) {
        if (*Target < *End)
          Objects.push_back(Head);
        break;
      }
    }
  }
  llvm::sort(Objects);
  Objects.erase(std::unique(Objects.begin(), Objects.end()), Objects.end());
  if (Objects.empty() || !recordDataInCode(Img, Objects))
    return;
  publishDataInCodePointers(Img, [&](va_t Addr) {
    const auto List = Lists.upper_bound(Addr);
    if (List == Lists.begin())
      return false;
    const auto &[Head, End] = *std::prev(List);
    return Img.DataInCode.count(Head) && Addr < End;
  });
}

void recordConstantCodeSlots(BinaryImage &Img) {
  if (Img.IsRelocatable || (Img.Arch != Arch::X86 && Img.Arch != Arch::X64))
    return;
  const uint32_t Width = Img.getPointerSize();
  // MinGW's runtime defines `__imp_X` for each function it supplies in place
  // of an import (__MINGW_IMP_SYMBOL), initialized to that function.
  std::map<va_t, va_t> Candidates;
  for (const Symbol &Sym : Img.Symbols) {
    const llvm::StringRef Name = Sym.Name;
    if (Sym.IsFunc || Sym.IsSection ||
        (!Name.starts_with("__imp_") && !Name.starts_with("_imp_")))
      continue;
    const va_t Slot = Sym.Addr;
    const Section *Sec = Img.getSectionFor(Slot);
    if (!Sec || Sec->isExecutable() || !Img.CodePtrRelocSlots.count(Slot) ||
        Img.ImportStorageSlots.count(Slot) || Img.findImportAt(Slot))
      continue;
    const uint8_t *Bytes = Img.readVA(Slot, Width);
    if (!Bytes)
      continue;
    const va_t Target = normalizeCodeAddress(
        static_cast<va_t>(readPtr(Bytes, Width == 8)), Img.Arch, Img.Mode);
    if (Img.hasAuthenticatedFunctionEntryAt(Target))
      Candidates.emplace(Slot, Target);
  }
  if (Candidates.empty())
    return;
  // The candidate slot \p Size bytes at \p Addr overlap, if any.
  auto SlotAt = [&](va_t Addr, uint64_t Size) -> std::optional<va_t> {
    const va_t Last = Addr + (Size ? Size - 1 : 0);
    if (Last < Addr)
      return std::nullopt;
    auto It = Candidates.upper_bound(Last);
    if (It == Candidates.begin())
      return std::nullopt;
    --It;
    if (It->first > InvalidVA - Width || It->first + Width <= Addr)
      return std::nullopt;
    return It->first;
  };
  std::set<va_t> Escaped;
  // A pointer to the slot in data, or an export of it, lets it escape.
  for (const std::set<uint64_t> *Pointers :
       {&Img.CodePtrRelocSlots, &Img.DataPtrRelocSlots})
    for (const uint64_t Pointer : *Pointers)
      if (const uint8_t *Bytes = Img.readVA(Pointer, Width))
        if (auto Slot =
                SlotAt(static_cast<va_t>(readPtr(Bytes, Width == 8)), 1))
          Escaped.insert(*Slot);
  for (const Export &Exp : Img.Exports)
    if (auto Slot = SlotAt(Exp.Addr, 1))
      Escaped.insert(*Slot);
  Decoder Dec;
  if (!Dec.init(Img))
    return;
  // Instruction starts the image's metadata gives resynchronize the sweep.
  std::set<va_t> Starts;
  auto AddStart = [&](va_t Addr) {
    Starts.insert(normalizeCodeAddress(Addr, Img.Arch, Img.Mode));
  };
  if (Img.Entry)
    AddStart(Img.Entry);
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && !Sym.IsSection)
      AddStart(Sym.Addr);
  for (const va_t Addr : Img.RuntimeFunctionAddrs)
    AddStart(Addr);
  for (const auto &[Begin, End] : Img.KnownCodeRanges)
    AddStart(Begin);
  for (const Export &Exp : Img.Exports)
    AddStart(Exp.Addr);
  const uint64_t AddressMask =
      Img.Arch == Arch::X86 ? uint64_t{0xFFFFFFFF} : ~uint64_t{0};
  for (const Section &Sec : Img.Sections) {
    if (!Sec.isExecutable() || Sec.Size > InvalidVA - Sec.VA)
      continue;
    const va_t End = Sec.VA + Sec.Size;
    va_t Cur = Sec.VA;
    while (Cur < End && Escaped.size() < Candidates.size()) {
      size_t Available = static_cast<size_t>(std::min<va_t>(16, End - Cur));
      const uint8_t *Bytes = nullptr;
      while (Available && !(Bytes = Img.readVA(Cur, Available)))
        --Available;
      DecodedInsn Insn{};
      const int Len = Bytes && Dec.selectMode(Img, Cur)
                          ? Dec.decodeOne(Bytes, Available, Cur, Insn)
                          : 0;
      if (Len <= 0 || !Insn.Raw || !Insn.Raw->detail) {
        ++Cur;
        continue;
      }
      // Each memory operand at a fixed address names what it reads or
      // writes there; a load of the address itself, or the address as an
      // immediate, lets the slot escape.
      const cs_x86 &X86 = Insn.Raw->detail->x86;
      for (uint8_t I = 0; I < X86.op_count; ++I) {
        const cs_x86_op &Operand = X86.operands[I];
        if (Operand.type == X86_OP_IMM) {
          if (auto Slot =
                  SlotAt(static_cast<va_t>(static_cast<uint64_t>(Operand.imm) &
                                           AddressMask),
                         1))
            Escaped.insert(*Slot);
          continue;
        }
        if (Operand.type != X86_OP_MEM || Operand.mem.index != X86_REG_INVALID)
          continue;
        std::optional<va_t> Address;
        if (Operand.mem.base == X86_REG_RIP)
          Address =
              Insn.Addr + Insn.Size + static_cast<uint64_t>(Operand.mem.disp);
        else if (Operand.mem.base == X86_REG_INVALID)
          Address = static_cast<uint64_t>(Operand.mem.disp) & AddressMask;
        if (!Address)
          continue;
        if (auto Slot = SlotAt(*Address, Operand.size ? Operand.size : 1))
          if (Insn.Id == X86_INS_LEA || !(Operand.access & CS_AC_READ) ||
              (Operand.access & CS_AC_WRITE))
            Escaped.insert(*Slot);
      }
      // An instruction that runs over a known instruction start has lost the
      // boundaries: take them up again at that start.
      va_t After = Cur + static_cast<va_t>(Len);
      if (auto Inside = Starts.upper_bound(Cur);
          Inside != Starts.end() && *Inside < After)
        After = *Inside;
      Cur = After;
    }
  }
  for (const auto &[Slot, Target] : Candidates)
    if (!Escaped.count(Slot))
      Img.ConstantCodeSlots.emplace(Slot, Target);
}

namespace {
/// The image's address space cut at every section and segment boundary:
/// each one's start, end and file-backed end, and a segment's data end.
/// Within one piece, every per-address fact the indexed-table walk reads of
/// the image is the same: the section getSectionFor gives, the segment
/// readVA reads, and each condition isFileBackedCodeImageRange checks.  An
/// answer computed once at a piece's start therefore serves every address,
/// and every range that stays inside the piece; any other query is asked of
/// the image.  A PE whose metadata ranges wrap gets no pieces.
class LayoutPieces {
public:
  explicit LayoutPieces(const BinaryImage &Img) : Img(Img) {
    if (Img.Format != BinaryFormat::COFF || Img.Arch == Arch::ARM)
      return;
    std::vector<va_t> Cuts;
    const auto Cut = [&](va_t Base, uint64_t Extent) {
      if (Extent > InvalidVA - Base)
        return false;
      Cuts.push_back(Base + Extent);
      return true;
    };
    for (const Section &Sec : Img.Sections) {
      Cuts.push_back(Sec.VA);
      if (!Cut(Sec.VA, Sec.Size) || !Cut(Sec.VA, Sec.FileSz))
        return;
    }
    for (const Segment &Seg : Img.Segments) {
      Cuts.push_back(Seg.VA);
      if (!Cut(Seg.VA, Seg.Size) || !Cut(Seg.VA, Seg.FileSz) ||
          !Cut(Seg.VA, Seg.Data.size()))
        return;
    }
    std::sort(Cuts.begin(), Cuts.end());
    Cuts.erase(std::unique(Cuts.begin(), Cuts.end()), Cuts.end());
    Starts = std::move(Cuts);
    Facts.resize(Starts.size());
  }

  /// The piece [Starts[I], Starts[I + 1]) that holds \p Addr.  The open
  /// pieces before the first cut and after the last, and one starting at
  /// address zero, which the readers refuse outright, are not served.
  std::optional<size_t> pieceOf(va_t Addr) const {
    const auto It = std::upper_bound(Starts.begin(), Starts.end(), Addr);
    if (It == Starts.begin() || It == Starts.end() || !*std::prev(It))
      return std::nullopt;
    return static_cast<size_t>(std::prev(It) - Starts.begin());
  }
  const Section *section(size_t Piece) { return fact(Piece).Sec; }
  /// Img.readVA(Addr, Size) for \p Addr inside \p Piece: the first segment
  /// holding the piece decides.
  const uint8_t *readVA(size_t Piece, va_t Addr, size_t Size) {
    const Segment *Seg = fact(Piece).Seg;
    if (!Seg || !rangeInBounds(Addr - Seg->VA, Size, Seg->Data.size()))
      return nullptr;
    return Seg->Data.data() + (Addr - Seg->VA);
  }
  /// isFileBackedCodeImageRange(Img, Addr, Size).
  bool fileBackedCode(va_t Addr, uint32_t Size) {
    if (Size && Size <= ::neverd::limits::loader::kMaxImageReadBytes)
      if (const auto Piece = pieceOf(Addr);
          Piece && Size <= Starts[*Piece + 1] - Addr)
        return fact(*Piece).FileBackedCode;
    return isFileBackedCodeImageRange(Img, Addr, Size);
  }

private:
  struct Fact {
    bool Known = false;
    const Section *Sec = nullptr;
    const Segment *Seg = nullptr;
    bool FileBackedCode = false;
  };
  const Fact &fact(size_t Piece) {
    Fact &Found = Facts[Piece];
    if (!Found.Known) {
      const va_t At = Starts[Piece];
      Found.Sec = Img.getSectionFor(At);
      Found.Seg = Img.getSegmentFor(At);
      Found.FileBackedCode = isFileBackedCodeImageRange(Img, At, 1);
      Found.Known = true;
    }
    return Found;
  }

  const BinaryImage &Img;
  std::vector<va_t> Starts;
  std::vector<Fact> Facts;
};

/// One flag byte for each address of the image's executable sections, kept
/// in pages allocated where the walk first marks one.  Every instruction the
/// walk decodes lies in such a section; other addresses read as unmarked.
class CodeAddressFlags {
public:
  enum : uint8_t { Seen = 1, Pending = 2, Start = 4, Interior = 8 };

  explicit CodeAddressFlags(const BinaryImage &Img) {
    std::vector<std::pair<va_t, va_t>> Ranges;
    for (const Section &Sec : Img.Sections)
      if (Sec.isExecutable() && Sec.Size && Sec.Size <= InvalidVA - Sec.VA)
        Ranges.emplace_back(Sec.VA, Sec.VA + Sec.Size);
    std::sort(Ranges.begin(), Ranges.end());
    for (const auto &[Begin, End] : Ranges) {
      if (!Regions.empty() && Begin <= Regions.back().End) {
        Regions.back().End = std::max(Regions.back().End, End);
        continue;
      }
      Regions.push_back({Begin, End, {}});
    }
    for (Region &Each : Regions)
      Each.Pages.resize((Each.End - Each.Begin + PageBytes - 1) / PageBytes);
  }

  /// Whether \p Addr lies in an executable section.
  bool covers(va_t Addr) const { return regionOf(Addr) != nullptr; }
  uint8_t get(va_t Addr) const {
    const Region *In = regionOf(Addr);
    if (!In)
      return 0;
    const uint64_t Offset = Addr - In->Begin;
    const auto &Page = In->Pages[Offset / PageBytes];
    return Page ? Page[Offset % PageBytes] : 0;
  }
  /// Marks \p Addr, which covers() holds for.
  void set(va_t Addr, uint8_t Bits) { byte(Addr) |= Bits; }
  void clear(va_t Addr, uint8_t Bits) { byte(Addr) &= ~Bits; }

private:
  static constexpr uint64_t PageBytes = 4096;
  struct Region {
    va_t Begin;
    va_t End;
    std::vector<std::unique_ptr<uint8_t[]>> Pages;
  };
  const Region *regionOf(va_t Addr) const {
    const auto It = std::upper_bound(
        Regions.begin(), Regions.end(), Addr,
        [](va_t Value, const Region &Each) { return Value < Each.Begin; });
    if (It == Regions.begin())
      return nullptr;
    const Region &In = *std::prev(It);
    return Addr < In.End ? &In : nullptr;
  }
  uint8_t &byte(va_t Addr) {
    auto *In = const_cast<Region *>(regionOf(Addr));
    const uint64_t Offset = Addr - In->Begin;
    auto &Page = In->Pages[Offset / PageBytes];
    if (!Page)
      Page = std::make_unique<uint8_t[]>(PageBytes);
    return Page[Offset % PageBytes];
  }

  std::vector<Region> Regions;
};

/// Whether an instruction of \p Img can name the base of a table in it as
/// recordIndexedTableBasesInCode() reads one: a displacement beside an index,
/// or an immediate added to a register. 64-bit code has 32 bits for either,
/// which it extends by their sign, so in an image linked above the first two
/// gigabytes no code names a table so.
bool mayNameTableBase(const BinaryImage &Img, uint32_t Width) {
  if (Width != 8)
    return true;
  constexpr va_t LowEnd = va_t(1) << 31;
  constexpr va_t HighBegin = ~(LowEnd - 1);
  return llvm::any_of(Img.Sections, [](const Section &Sec) {
    return Sec.VA < LowEnd || Sec.VA >= HighBegin ||
           Sec.Size > HighBegin - Sec.VA;
  });
}

/// Decodes the instruction at \p Cur as the walk of
/// recordIndexedTableBasesInCode() takes it up: its size, or 0 where the walk
/// takes up nothing there.
int decodeWalkInstruction(const BinaryImage &Img, Decoder &Dec,
                          LayoutPieces &Layout, va_t Cur, DecodedInsn &Insn) {
  if (Img.DataInCode.count(Cur))
    return 0;
  const auto Piece = Layout.pieceOf(Cur);
  const Section *Sec = Piece ? Layout.section(*Piece) : Img.getSectionFor(Cur);
  if (!Sec || !Sec->isExecutable() || Sec->isWritable() ||
      Sec->Size > InvalidVA - Sec->VA)
    return 0;
  size_t Available =
      std::min<va_t>(x86::kMaxInstructionLen, Sec->VA + Sec->Size - Cur);
  const uint8_t *Bytes = nullptr;
  while (Available && !(Bytes = Piece ? Layout.readVA(*Piece, Cur, Available)
                                      : Img.readVA(Cur, Available)))
    --Available;
  const int Len = Bytes && Dec.selectMode(Img, Cur)
                      ? Dec.decodeOne(Bytes, Available, Cur, Insn)
                      : 0;
  if (Len <= 0 || !Insn.Raw || !Insn.Raw->detail ||
      !Layout.fileBackedCode(Cur, Len))
    return 0;
  return Len;
}

/// Whether the walk of recordIndexedTableBasesInCode() from \p Starts must
/// run out of its \p Remaining steps. It takes a step for every address it
/// takes up, and it takes up every instruction it reaches by running on from
/// a start; a walk that runs out publishes nothing, as one whose instructions
/// conflict does. So when more such instructions decode than there are steps
/// left, the walk need not be taken. They are decoded as the walk decodes
/// them and each is counted once, on worker threads, until the count passes
/// \p Remaining.
bool indexedTableWalkRunsOut(const BinaryImage &Img,
                             llvm::ArrayRef<va_t> Starts, size_t Remaining) {
  // One mark for each address of the executable sections, merged as the
  // walk's flags merge them: an instruction start counted once.
  struct Region {
    va_t Begin;
    va_t End;
    std::unique_ptr<std::atomic<uint64_t>[]> Marks;
  };
  std::vector<std::pair<va_t, va_t>> Ranges;
  for (const Section &Sec : Img.Sections)
    if (Sec.isExecutable() && Sec.Size && Sec.Size <= InvalidVA - Sec.VA)
      Ranges.emplace_back(Sec.VA, Sec.VA + Sec.Size);
  std::sort(Ranges.begin(), Ranges.end());
  std::vector<Region> Regions;
  uint64_t CodeBytes = 0;
  for (const auto &[Begin, End] : Ranges) {
    if (!Regions.empty() && Begin <= Regions.back().End) {
      Regions.back().End = std::max(Regions.back().End, End);
      continue;
    }
    Regions.push_back({Begin, End, nullptr});
  }
  for (const Region &Each : Regions)
    CodeBytes += Each.End - Each.Begin;
  // Every instruction takes at least a byte. On one thread the count would
  // cost what the walk does.
  if (CodeBytes <= Remaining || workerThreadCount() < 2)
    return false;
  for (Region &Each : Regions)
    Each.Marks = std::make_unique<std::atomic<uint64_t>[]>(
        (Each.End - Each.Begin + 63) / 64);
  // Whether \p Addr lies in a region, unmarked until now.
  const auto MarkFirst = [&](va_t Addr) {
    const auto It = std::upper_bound(
        Regions.begin(), Regions.end(), Addr,
        [](va_t Value, const Region &Each) { return Value < Each.Begin; });
    if (It == Regions.begin() || Addr >= std::prev(It)->End)
      return false;
    const Region &In = *std::prev(It);
    const uint64_t Offset = Addr - In.Begin;
    const uint64_t Bit = uint64_t(1) << (Offset % 64);
    return !(In.Marks[Offset / 64].fetch_or(Bit, std::memory_order_relaxed) &
             Bit);
  };
  std::atomic<size_t> Counted{0};
  constexpr size_t Batch = limits::loader::kCOFFIndexedTableCountBatch;
  std::atomic<bool> Undecided{false};
  parallelForEach(Starts.size(), [&](auto Claim, size_t Total) {
    Decoder Dec;
    if (!Dec.init(Img)) {
      Undecided = true;
      return;
    }
    LayoutPieces Layout(Img);
    // Publish in small batches so neighbouring instructions do not contend
    // on a shared counter. Only successful decodes with distinct marks count.
    size_t Pending = 0;
    for (size_t I = Claim();
         I < Total && Counted.load(std::memory_order_relaxed) <= Remaining;
         I = Claim())
      for (va_t Cur = Starts[I]; MarkFirst(Cur);) {
        DecodedInsn Insn{};
        const int Len = decodeWalkInstruction(Img, Dec, Layout, Cur, Insn);
        if (Len <= 0)
          break;
        if (++Pending == Batch) {
          if (Counted.fetch_add(Batch, std::memory_order_relaxed) + Batch >
              Remaining)
            return;
          Pending = 0;
        }
        if (Dec.isFunctionTerminator(Insn))
          break;
        Cur += static_cast<va_t>(Len);
      }
    if (Pending)
      Counted.fetch_add(Pending, std::memory_order_relaxed);
  });
  return Counted > Remaining && !Undecided;
}
} // namespace

void recordIndexedTableBasesInCode(BinaryImage &Img) {
  if (!Img.isCOFF() || Img.IsRelocatable ||
      (Img.Arch != Arch::X86 && Img.Arch != Arch::X64))
    return;
  const uint32_t Width = Img.getPointerSize();
  if ((Width != 4 && Width != 8) || !mayNameTableBase(Img, Width))
    return;

  size_t Remaining = limits::loader::kCOFFIndexedTableEvidenceWork;
  std::map<va_t, RelocatedAddressField> Candidates;
  for (const auto *Operands :
       {&Img.CodeAddressRelocOperands, &Img.DataAddressRelocOperands})
    for (const auto &[Slot, Field] : *Operands) {
      if (!Remaining--)
        return;
      if (Field.Width == Width && !Field.PCRelativeFromInstructionEnd &&
          Field.Kind == RelocatedAddressFieldKind::Generic)
        Candidates.emplace(Slot, Field);
    }
  if (Candidates.empty() && Img.CodePtrRelocSlots.empty() &&
      Img.DataPtrRelocSlots.empty())
    return;

  std::set<va_t> Anchors = Img.RelCodeTableAnchors;
  for (const Symbol &Sym : Img.Symbols) {
    if (!Remaining--)
      return;
    if (!Sym.IsSection)
      Anchors.insert(Sym.Addr);
  }
  for (const auto &[Slot, Field] : Img.DataAddressRelocOperands) {
    if (!Remaining--)
      return;
    if (!Field.PCRelativeFromInstructionEnd && Field.TargetVA != InvalidVA)
      Anchors.insert(Field.TargetVA);
  }

  // The walk takes its addresses smallest first and holds each once while it
  // waits, as an ordered set would, so its visits and their work charges are
  // the set's; a heap and per-address marks avoid a tree node per visit.
  // Seen, waiting and decoded-instruction marks live in Flags; an address
  // outside every executable section only ever waits.
  CodeAddressFlags Flags(Img);
  LayoutPieces Layout(Img);
  std::vector<va_t> Work;
  std::set<va_t> WaitingOutside;
  const auto enqueue = [&](va_t Addr) {
    if (Flags.covers(Addr)) {
      if (Flags.get(Addr) & CodeAddressFlags::Pending)
        return false;
      Flags.set(Addr, CodeAddressFlags::Pending);
    } else if (!WaitingOutside.insert(Addr).second) {
      return false;
    }
    Work.push_back(Addr);
    return true;
  };
  const auto push = [&](va_t Addr) {
    if (enqueue(Addr))
      std::push_heap(Work.begin(), Work.end(), std::greater<va_t>());
  };
  if (Img.Entry)
    enqueue(Img.Entry);
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && !Sym.IsSection)
      enqueue(Sym.Addr);
  for (const va_t Addr : Img.RuntimeFunctionAddrs)
    enqueue(Addr);
  for (const auto &[Begin, End] : Img.KnownCodeRanges)
    enqueue(Begin);
  for (const Export &Exp : Img.Exports)
    enqueue(Exp.Addr);
  // A switch in a filter or a handler has a table like any other's.
  for (const va_t Addr : getX86RegistrationCallbacks(Img))
    enqueue(Addr);
  std::make_heap(Work.begin(), Work.end(), std::greater<va_t>());

  // Only reached, complete instructions supply table-read evidence. A linear
  // sweep could decode a table or a dead byte string as another indexed CALL.
  Decoder Dec;
  if (!Dec.init(Img))
    return;
  struct TableRead {
    va_t Instruction;
    bool Call;
    bool Jump;
  };
  std::map<va_t, std::vector<TableRead>> Reads;
  // The indirect jump or call the instruction at \p At makes through
  // \p Loaded: unoptimized code loads a switch's case, or a callback, into
  // a register and transfers through it next (`mov eax, [eax*4 + table];
  // jmp eax`).  A decoder of its own keeps the walk's instruction intact.
  Decoder Ahead;
  bool AheadReady = false;
  // A register an `add reg, imm` just made a table's base plus an index,
  // keyed by the address after it: unoptimized code can read the slot
  // through that register (`shl eax, 2; add eax, table; mov eax, [eax]`).
  std::map<va_t, std::pair<x86_reg, uint64_t>> AddedBases;
  auto TransferThrough = [&](va_t At, x86_reg Loaded) -> unsigned {
    if (!AheadReady && !(AheadReady = Ahead.init(Img)))
      return X86_INS_INVALID;
    DecodedInsn Next{};
    if (decodeWalkInstruction(Img, Ahead, Layout, At, Next) <= 0)
      return X86_INS_INVALID;
    const cs_x86 &Operands = Next.Raw->detail->x86;
    if ((Next.Id != X86_INS_JMP && Next.Id != X86_INS_CALL) ||
        Operands.op_count != 1 || Operands.operands[0].type != X86_OP_REG ||
        Operands.operands[0].reg != Loaded)
      return X86_INS_INVALID;
    return Next.Id;
  };
  std::map<va_t, std::vector<va_t>> TableSlots;
  std::set<va_t> FollowedTables;
  // Cache each relocation run once. Its instruction overlap and all discovered
  // anchors are checked before publishing evidence, including any run used to
  // reach another dispatcher.
  auto SlotsAt = [&](va_t Base) -> const std::vector<va_t> * {
    auto [It, Inserted] = TableSlots.try_emplace(Base);
    auto &Slots = It->second;
    if (!Inserted)
      return &Slots;
    const Section *Sec = Img.getSectionFor(Base);
    const auto OwnerEnd = Img.mappedObjectOwnerEnd(Base);
    if (!OwnerEnd || Sec->Size > InvalidVA - Sec->VA)
      return &Slots;
    va_t End = std::min(Sec->VA + Sec->Size, *OwnerEnd);
    if (const auto Next = Anchors.upper_bound(Base); Next != Anchors.end())
      End = std::min(End, *Next);
    for (va_t Slot = Base; Slot < End && Width <= End - Slot; Slot += Width) {
      if (!Remaining--)
        return nullptr;
      const uint8_t *Bytes = Img.readVA(Slot, Width);
      if (!Bytes ||
          (Sec->isExecutable() && !Layout.fileBackedCode(Slot, Width)))
        break;
      if (!Candidates.count(Slot) && !Img.CodePtrRelocSlots.count(Slot) &&
          !Img.DataPtrRelocSlots.count(Slot)) {
        // A constructor-list sentinel grants no callable identity itself.
        const uint64_t Value = readPtr(Bytes, Img.is64Bit());
        const uint64_t AllOnes = Width == 4 ? uint64_t(UINT32_MAX) : UINT64_MAX;
        if (Slot == Base && (Value == 0 || Value == AllOnes) &&
            !Img.hasPointerStorageProvenanceAt(Slot))
          continue;
        break;
      }
      Slots.push_back(Slot);
    }
    return &Slots;
  };
  // A large image's code holds several times the steps: the walk would end
  // as it does when they run out, having published nothing.
  if (indexedTableWalkRunsOut(Img, Work, Remaining))
    return;
  while (!Work.empty()) {
    if (!Remaining--)
      return; // Publish no partial evidence after exhausting the walk.
    std::pop_heap(Work.begin(), Work.end(), std::greater<va_t>());
    const va_t Cur = Work.back();
    Work.pop_back();
    // No executable section holds Cur, so the section check below would
    // refuse it whenever it is taken.
    if (!Flags.covers(Cur)) {
      WaitingOutside.erase(Cur);
      continue;
    }
    const uint8_t Marks = Flags.get(Cur);
    Flags.clear(Cur, CodeAddressFlags::Pending);
    if (Marks & CodeAddressFlags::Seen)
      continue;
    Flags.set(Cur, CodeAddressFlags::Seen);
    DecodedInsn Insn{};
    const int Len = decodeWalkInstruction(Img, Dec, Layout, Cur, Insn);
    if (Len <= 0)
      continue;
    const va_t End = Cur + Len;
    // Reached instructions never overlap, so another one meets this one only
    // by covering its first byte or by starting inside it.
    if (Flags.get(Cur) & CodeAddressFlags::Interior)
      return; // Conflicting instruction boundaries cannot authenticate data.
    for (va_t At = Cur + 1; At < End; ++At)
      if (Flags.get(At) & CodeAddressFlags::Start)
        return;
    Flags.set(Cur, CodeAddressFlags::Start);
    for (va_t At = Cur + 1; At < End; ++At)
      Flags.set(At, CodeAddressFlags::Interior);

    const cs_detail &Detail = *Insn.Raw->detail;
    const cs_x86 &X86 = Detail.x86;
    if (Insn.Id == X86_INS_ADD && X86.op_count == 2 &&
        X86.operands[0].type == X86_OP_REG && X86.operands[0].size == Width &&
        X86.operands[1].type == X86_OP_IMM)
      AddedBases[End] = {X86.operands[0].reg,
                         Width == 4 ? uint32_t(X86.operands[1].imm)
                                    : uint64_t(X86.operands[1].imm)};
    for (uint8_t I = 0; I < X86.op_count; ++I) {
      const cs_x86_op &Operand = X86.operands[I];
      if (Insn.Id == X86_INS_LEA || Operand.type != X86_OP_MEM ||
          Operand.size != Width || !(Operand.access & CS_AC_READ) ||
          (Operand.access & CS_AC_WRITE) || X86.addr_size != Width ||
          Operand.mem.segment != X86_REG_INVALID)
        continue;
      va_t Base = InvalidVA;
      if (Operand.mem.base == X86_REG_INVALID &&
          Operand.mem.index != X86_REG_INVALID &&
          Operand.mem.scale == static_cast<int>(Width)) {
        Base = Width == 4 ? uint32_t(Operand.mem.disp)
                          : uint64_t(Operand.mem.disp);
      } else if (const auto Added = AddedBases.find(Cur);
                 Added != AddedBases.end() && Insn.Id == X86_INS_MOV &&
                 I == 1 && Operand.mem.base == Added->second.first &&
                 Operand.mem.index == X86_REG_INVALID &&
                 Operand.mem.disp == 0 && X86.operands[0].type == X86_OP_REG &&
                 TransferThrough(End, X86.operands[0].reg) != X86_INS_INVALID) {
        // The slot's address is the base the `add` gave, plus an index:
        // only a transfer through the loaded value makes it a table read.
        Base = Added->second.second;
      }
      if (Base == InvalidVA)
        continue;
      const Section *Table = Img.getSectionFor(Base);
      if (Base % Width == 0 && Table && Table->isReadable()) {
        unsigned Transfer = Insn.Id;
        if (Insn.Id == X86_INS_MOV && I == 1 && X86.op_count == 2 &&
            X86.operands[0].type == X86_OP_REG && X86.operands[0].size == Width)
          Transfer = TransferThrough(End, X86.operands[0].reg);
        const bool ControlFlow =
            Transfer == X86_INS_CALL || Transfer == X86_INS_JMP;
        Reads[Base].push_back(
            {Cur, Transfer == X86_INS_CALL, Transfer == X86_INS_JMP});
        if (!ControlFlow || !FollowedTables.insert(Base).second)
          continue;
        const auto *Slots = SlotsAt(Base);
        if (!Slots)
          return;
        for (va_t Slot : *Slots) {
          va_t Target = InvalidVA;
          if (Img.CodePtrRelocSlots.count(Slot) &&
              !Img.DataPtrRelocSlots.count(Slot))
            Target = readPtr(Img.readVA(Slot, Width), Img.is64Bit());
          else if (const auto Field = Candidates.find(Slot);
                   Field != Candidates.end() &&
                   Img.CodeAddressRelocOperands.count(Slot))
            Target = Field->second.TargetVA;
          if (Target != InvalidVA && !Img.DataInCode.count(Target) &&
              Img.hasExecutableCodeOwnerAt(Target))
            push(Target);
        }
      }
    }
    bool Branch = false;
    for (uint8_t I = 0; I < Detail.groups_count; ++I)
      Branch |= Detail.groups[I] == CS_GRP_JUMP;
    if (Branch && X86.op_count == 1 && X86.operands[0].type == X86_OP_IMM)
      push(static_cast<va_t>(X86.operands[0].imm));
    if (const va_t Callee = Dec.directCallTarget(Insn); Callee != InvalidVA)
      push(Callee);
    if (!Dec.isFunctionTerminator(Insn))
      push(End);
  }

  // An instruction starts in the slot, or one that starts before covers it.
  auto OverlapsCode = [&](va_t Slot) {
    for (uint32_t Offset = 0; Offset < Width; ++Offset) {
      const va_t At = Slot + Offset;
      if (At < Slot)
        break;
      if (Flags.get(At) & CodeAddressFlags::Start)
        return true;
    }
    return (Flags.get(Slot) & CodeAddressFlags::Interior) != 0;
  };
  std::vector<AbsolutePointerRelocationEffect> Effects;
  struct TableRun {
    va_t Base;
    va_t FirstSlot;
    va_t End;
  };
  std::vector<TableRun> Runs;
  for (const auto &[Base, Uses] : Reads)
    Anchors.insert(Base);
  for (const auto &[Base, Uses] : Reads) {
    const auto *Slots = SlotsAt(Base);
    if (!Slots)
      return;
    const auto Next = Anchors.upper_bound(Base);
    const va_t End = Next == Anchors.end() ? InvalidVA : *Next;
    size_t Count = 0;
    // A skipped constructor sentinel is still table storage: reached code
    // overlapping that header invalidates the table and its flow edges too.
    if (!OverlapsCode(Base))
      while (Count < Slots->size() && (*Slots)[Count] < End &&
             Width <= End - (*Slots)[Count] && !OverlapsCode((*Slots)[Count]))
        ++Count;
    if (FollowedTables.count(Base) && Count != Slots->size())
      return; // A disproved flow edge cannot authenticate its descendants.
    if (Count == 0)
      continue;
    if (Count > Remaining / Uses.size())
      return;
    Remaining -= Count * Uses.size();
    Runs.push_back({Base, Slots->front(), (*Slots)[Count - 1] + Width});
  }

  // Each complete contiguous run supplies its exact slots. A gap, instruction
  // operand or section end never borrows table identity from nearby storage.
  std::vector<va_t> Starts;
  for (const auto &Run : Runs)
    if (Img.hasExecutableCodeOwnerAt(Run.Base) &&
        !Img.DataInCode.count(Run.Base))
      Starts.push_back(Run.Base);
  recordDataInCode(Img, Starts);
  for (const auto &Run : Runs)
    if (FollowedTables.count(Run.Base) &&
        Img.hasExecutableCodeOwnerAt(Run.Base) &&
        !Img.DataInCode.count(Run.Base)) {
      // The shared metadata authority vetoed a flow table. Roll back only
      // this pass's new markers; no descendant may keep that rejected edge.
      for (va_t Start : Starts)
        Img.DataInCode.erase(Start);
      return;
    }
  std::map<va_t, va_t> AcceptedRuns;
  for (const auto &[Begin, FirstSlot, End] : Runs) {
    const bool InCode = Img.hasExecutableCodeOwnerAt(Begin);
    if (InCode && !Img.DataInCode.count(Begin))
      continue;
    AcceptedRuns.emplace(Begin, End);
    for (va_t Slot = FirstSlot; Slot < End; Slot += Width) {
      if (auto It = Candidates.find(Slot); It != Candidates.end()) {
        const auto &Field = It->second;
        Effects.push_back(decideAbsolutePointerRelocation(
            Img, Slot, Field.TargetVA, Field.TargetOwnerVA, [&](va_t Addr) {
              auto Class = classifyPointerRelocationAddress(Img, Addr);
              if (Addr == Slot)
                Class.Executable = false;
              return Class;
            }));
      }
      for (const TableRead &Use : Reads.at(Begin)) {
        if (Use.Call)
          Img.CallDispatchRelocSlots.insert(Slot);
        if (Use.Jump)
          Img.JumpDispatchTableSources[Slot].insert(Use.Instruction);
      }
    }
  }
  // A relocated operand naming an exact accepted object is a data address.
  for (const auto &[Slot, Field] : Img.CodeAddressRelocOperands) {
    const auto Run = AcceptedRuns.upper_bound(Field.TargetVA);
    if (Run == AcceptedRuns.begin() ||
        Field.TargetVA >= std::prev(Run)->second || Field.Width != Width ||
        Field.PCRelativeFromInstructionEnd ||
        Field.Kind != RelocatedAddressFieldKind::Generic)
      continue;
    const auto Storage = AcceptedRuns.upper_bound(Slot);
    if (Storage != AcceptedRuns.begin() && Slot < std::prev(Storage)->second)
      continue;
    Effects.push_back(decideAbsolutePointerRelocation(
        Img, Slot, Field.TargetVA, InvalidVA, [&](va_t Addr) {
          auto Class = classifyPointerRelocationAddress(Img, Addr);
          if (Addr == Field.TargetVA)
            Class.Executable = false;
          return Class;
        }));
  }
  for (const auto &Effect : Effects)
    if (Effect.What != AbsolutePointerRelocationEffect::Kind::None) {
      Img.CodeAddressRelocOperands.erase(Effect.SlotVA);
      Img.DataAddressRelocOperands.erase(Effect.SlotVA);
      applyAbsolutePointerRelocation(Img, Effect);
    }
}

void recordRelocatedPointerRunsInCode(BinaryImage &Img) {
  if (Img.IsRelocatable)
    return;
  const uint32_t Width = Img.getPointerSize();
  const std::optional<unsigned> PerInstruction =
      maxAdjacentRelocatedFields(Img.Arch, Width);
  if (!PerInstruction)
    return;
  // The absolute pointer-wide fields among the code, whatever they name.
  std::vector<std::pair<va_t, RelocatedAddressField>> Fields;
  auto Collect = [&](const std::map<va_t, RelocatedAddressField> &Operands) {
    for (const auto &[SlotVA, Field] : Operands)
      if (Field.Width == Width && !Field.PCRelativeFromInstructionEnd &&
          Field.Kind == RelocatedAddressFieldKind::Generic)
        Fields.emplace_back(SlotVA, Field);
  };
  Collect(Img.CodeAddressRelocOperands);
  Collect(Img.DataAddressRelocOperands);
  llvm::sort(Fields, llvm::less_first());
  std::vector<AbsolutePointerRelocationEffect> Slots;
  std::vector<std::pair<va_t, va_t>> Runs;
  for (size_t Begin = 0; Begin < Fields.size();) {
    size_t End = Begin + 1;
    while (End < Fields.size() &&
           Fields[End].first - Fields[End - 1].first == Width)
      ++End;
    if (End - Begin > *PerInstruction) {
      Runs.emplace_back(Fields[Begin].first, Fields[End - 1].first + Width);
      for (size_t I = Begin; I < End; ++I) {
        const auto &[SlotVA, Field] = Fields[I];
        // The relocation as it would have been recorded had the slot's
        // section kept data only.
        Slots.push_back(decideAbsolutePointerRelocation(
            Img, SlotVA, Field.TargetVA, Field.TargetOwnerVA, [&](va_t Addr) {
              PointerRelocationAddressClass Class =
                  classifyPointerRelocationAddress(Img, Addr);
              if (Addr == SlotVA)
                Class.Executable = false;
              return Class;
            }));
      }
    }
    Begin = End;
  }
  if (Runs.empty())
    return;
  auto InRun = [&](va_t Addr) {
    const auto Run = std::upper_bound(
        Runs.begin(), Runs.end(), Addr,
        [](va_t A, const std::pair<va_t, va_t> &R) { return A < R.first; });
    return Run != Runs.begin() && Addr < std::prev(Run)->second;
  };
  // An operand naming such a run names data, as one naming a table in .rdata
  // does.
  for (const auto &[SlotVA, Field] : Img.CodeAddressRelocOperands)
    if (!InRun(SlotVA) && InRun(Field.TargetVA) &&
        !Field.PCRelativeFromInstructionEnd &&
        Field.Kind == RelocatedAddressFieldKind::Generic) {
      // Decided as it would have been had the run's section kept data only;
      // the target owns itself, as recordDataPointerTargets has it.
      const va_t Target = Field.TargetVA;
      Slots.push_back(decideAbsolutePointerRelocation(
          Img, SlotVA, Target, InvalidVA, [&](va_t Addr) {
            PointerRelocationAddressClass Class =
                classifyPointerRelocationAddress(Img, Addr);
            if (Addr == Target)
              Class.Executable = false;
            return Class;
          }));
    }
  for (const AbsolutePointerRelocationEffect &Slot : Slots)
    if (Slot.What != AbsolutePointerRelocationEffect::Kind::None) {
      Img.CodeAddressRelocOperands.erase(Slot.SlotVA);
      Img.DataAddressRelocOperands.erase(Slot.SlotVA);
      applyAbsolutePointerRelocation(Img, Slot);
    }
  std::vector<va_t> Starts;
  for (const auto &[Begin, End] : Runs)
    Starts.push_back(Begin);
  recordDataInCode(Img, Starts);
}

namespace {
template <typename Visit>
void visitTLSCallbacks(const COFFObjectFile &Obj, const BinaryImage &Img,
                       PETLSCallbackTable &Table, Visit &&OnEntry) {
  bool Is64 = (Obj.getPE32PlusHeader() != nullptr);
  uint32_t PtrSize = getPointerSize(Is64);

  uint64_t CallbackTableVA = 0;
  if (Is64) {
    if (const auto *TLS = Obj.getTLSDirectory64())
      CallbackTableVA = TLS->AddressOfCallBacks;
  } else {
    if (const auto *TLS = Obj.getTLSDirectory32())
      CallbackTableVA = TLS->AddressOfCallBacks;
  }

  Table.Address = CallbackTableVA;
  if (CallbackTableVA == 0)
    return;

  const Segment *TableSeg = Img.getSegmentFor(CallbackTableVA);
  if (!TableSeg || !TableSeg->isReadable())
    return;
  size_t TableOff = static_cast<size_t>(CallbackTableVA - TableSeg->VA);
  if (TableOff >= TableSeg->Data.size())
    return;

  size_t MaxCallbacks = (TableSeg->Data.size() - TableOff) / PtrSize;
  bool ValidEntries = true;
  for (size_t I = 0; I < MaxCallbacks; ++I) {
    if (I > (InvalidVA - CallbackTableVA) / PtrSize)
      break;
    const va_t Slot = CallbackTableVA + I * PtrSize;
    const uint8_t *P = Img.readVA(Slot, PtrSize);
    if (!P)
      break;
    uint64_t RawAddr = readPtr(P, Is64);
    if (RawAddr == 0) {
      Table.Complete = ValidEntries;
      break;
    }
    uint64_t Addr = normalizeCodeAddress(RawAddr, Img.Arch, Img.Mode);
    ValidEntries &= OnEntry(Slot, Addr);
  }
}
} // namespace

void parseTLSDirectory(const COFFObjectFile &Obj, BinaryImage &Img,
                       uint64_t /*ImageBase*/) {
  PETLSCallbackTable Table{};
  [[maybe_unused]] size_t Added = 0;
  std::optional<std::set<va_t>> Existing;
  visitTLSCallbacks(Obj, Img, Table, [&](va_t, va_t Addr) {
    if (!Img.recordRuntimeFunction(Addr))
      return false;
    if (!Existing)
      Existing = Img.getSymbolAddresses();
    if (Existing->insert(Addr).second) {
      Symbol S;
      S.Name = (kTLSCallbackPrefix + llvm::utohexstr(Addr)).str();
      S.Addr = Addr;
      S.IsFunc = true;
      Img.Symbols.push_back(std::move(S));
      ++Added;
    }
    return true;
  });
  LLVM_DEBUG(llvm::dbgs() << "coff: TLS directory found " << Added
                          << " callbacks\n");
}

std::optional<PETLSCallbackTable>
readPETLSCallbackTable(const BinaryImage &Img) {
  const auto &Original = Img.BytePatchOriginal ? *Img.BytePatchOriginal : Img;
  if (!Original.DynInfo.PESubsystem || Original.Raw.empty())
    return std::nullopt;
  const llvm::StringRef Bytes(
      reinterpret_cast<const char *>(Original.Raw.data()), Original.Raw.size());
  // Read the directory through the loader's own view, which maps a section
  // whose VirtualSize is zero where LLVM's reader alone would not.
  auto View =
      COFFObjectView::create(llvm::MemoryBufferRef(Bytes, "<loaded-pe>"));
  if (!View) {
    llvm::consumeError(View.takeError());
    return std::nullopt;
  }
  PETLSCallbackTable Table{};
  visitTLSCallbacks(View->object(), Original, Table, [&](va_t Slot, va_t Addr) {
    if (!Original.isRuntimeFunctionAt(Addr))
      return false;
    Table.Entries.emplace_back(Slot, Addr);
    return true;
  });
  if (!Table.Address)
    return std::nullopt;
  return Table;
}

namespace {

/// Decode the PGU and LTCG linker group tables. A group names an input
/// contribution even after the linker folds it into a larger output section.
/// Validate the complete table before using any individual group's name.
bool collectLinkerDataRanges(
    llvm::ArrayRef<uint8_t> Bytes,
    llvm::ArrayRef<detail::RawBackedSectionRange> Sections,
    const BinaryImage &Img, std::vector<LinkerDataRange> &DataGroups) {
  using llvm::support::endian::read32le;
  if (Bytes.size() < sizeof(uint32_t))
    return false;
  constexpr uint32_t PGU = 0x50475500, LTCG = 0x4C544347;
  const uint32_t Signature = read32le(Bytes.data());
  if (Signature != PGU && Signature != LTCG)
    return true;
  Bytes = Bytes.drop_front(sizeof(uint32_t));
  struct Group {
    uint32_t RVA;
    uint32_t Size;
    bool Data;
  };
  std::vector<Group> Groups;
  while (!Bytes.empty()) {
    constexpr size_t HeaderSize = 2 * sizeof(uint32_t);
    if (Bytes.size() <= HeaderSize)
      return false;
    const uint32_t RVA = read32le(Bytes.data());
    const uint32_t Size = read32le(Bytes.data() + sizeof(uint32_t));
    llvm::StringRef Names(
        reinterpret_cast<const char *>(Bytes.data() + HeaderSize),
        Bytes.size() - HeaderSize);
    const size_t Nul = Names.find('\0');
    if (Nul == llvm::StringRef::npos)
      return false;
    const size_t NameBytes = llvm::alignTo(Nul + 1, sizeof(uint32_t));
    if (NameBytes > Names.size())
      return false;
    llvm::StringRef Name = Names.take_front(Nul);
    Bytes = Bytes.drop_front(HeaderSize + NameBytes);
    if (Size == 0)
      continue;
    if (Name.empty() || static_cast<uint64_t>(RVA) + Size > (uint64_t{1} << 32))
      return false;
    Groups.push_back({RVA, Size,
                      Name == ".rdata" || Name.starts_with(".rdata$") ||
                          Name.starts_with(".CRT$X") || Name == ".gfids"});
  }
  llvm::sort(Groups,
             [](const Group &A, const Group &B) { return A.RVA < B.RVA; });
  // The directory reader has already checked each section's virtual and file
  // extents. Walk the groups and their unique virtual owners in address order.
  std::vector<detail::RawBackedSectionRange> Owners(Sections.begin(),
                                                    Sections.end());
  llvm::erase_if(Owners, [](const auto &S) { return S.VirtualSize == 0; });
  llvm::sort(Owners,
             [](const auto &A, const auto &B) { return A.RVA < B.RVA; });
  auto VirtualEnd = [](const auto &S) {
    return uint64_t(S.RVA) + S.VirtualSize;
  };
  for (size_t I = 1; I < Owners.size(); ++I)
    if (VirtualEnd(Owners[I - 1]) > Owners[I].RVA)
      return false;
  auto Owner = Owners.begin();
  uint64_t PreviousEnd = 0;
  for (const Group &G : Groups) {
    if (G.RVA < PreviousEnd)
      return false;
    PreviousEnd = uint64_t(G.RVA) + G.Size;
    while (Owner != Owners.end() && VirtualEnd(*Owner) <= G.RVA)
      ++Owner;
    if (Owner == Owners.end() || G.RVA < Owner->RVA ||
        PreviousEnd > VirtualEnd(*Owner))
      return false;
    if (!G.Data)
      continue;
    if (PreviousEnd > InvalidVA - Img.Base)
      return false;
    const va_t Begin = Img.Base + G.RVA;
    if (!Img.hasExecutableCodeOwnerAt(Begin))
      continue;
    if (PreviousEnd - Owner->RVA > Owner->RawSize)
      return false;
    DataGroups.push_back({Begin, Img.Base + PreviousEnd});
  }
  return true;
}
} // namespace

void parseDebugDirectory(const COFFObjectFile &Obj, BinaryImage &Img,
                         llvm::ArrayRef<uint8_t> OriginalBytes,
                         std::vector<LinkerDataRange> *DataGroups) {
  if (DataGroups)
    DataGroups->clear();
  Img.DynInfo.PDBPath.clear();
  Img.DynInfo.CodeViewPDBIdentityState = PDBIdentityState::Absent;
  Img.DynInfo.CodeViewPDBIdentity.reset();

  const data_directory *DebugDir =
      Obj.getDataDirectory(llvm::COFF::DEBUG_DIRECTORY);
  if (!DebugDir || DebugDir->RelativeVirtualAddress == 0 || DebugDir->Size == 0)
    return;

  detail::CodeViewIdentityRegistry Registry;
  auto Publish = [&] {
    Img.DynInfo.CodeViewPDBIdentityState = Registry.state();
    Img.DynInfo.CodeViewPDBIdentity = Registry.identity();
    Img.DynInfo.PDBPath = Registry.path();
  };
  if (DebugDir->Size < sizeof(llvm::object::debug_directory) ||
      DebugDir->Size % sizeof(llvm::object::debug_directory) != 0) {
    Registry.observeMalformed();
    Publish();
    return;
  }

  // File-only records can name header bytes. Read their original occurrence,
  // including on restricted loads that do not retain BinaryImage::Raw.
  const auto FileBytes = OriginalBytes.empty()
                             ? llvm::arrayRefFromStringRef(Obj.getData())
                             : OriginalBytes;
  std::vector<detail::RawBackedSectionRange> Sections;
  Sections.reserve(Obj.getNumberOfSections());
  for (const SectionRef &SectionRef : Obj.sections()) {
    const coff_section *Section = Obj.getCOFFSection(SectionRef);
    Sections.push_back({Section->VirtualAddress, Section->VirtualSize,
                        Section->PointerToRawData, Section->SizeOfRawData});
  }

  auto DirectoryOffset = detail::resolveUniqueRawBackedFileOffset(
      Sections, FileBytes.size(), DebugDir->RelativeVirtualAddress,
      DebugDir->Size);
  if (!DirectoryOffset) {
    llvm::consumeError(DirectoryOffset.takeError());
    Registry.observeMalformed();
    Publish();
    return;
  }
  const llvm::ArrayRef<uint8_t> DirectoryBytes =
      FileBytes.slice(static_cast<size_t>(*DirectoryOffset), DebugDir->Size);
  const size_t NumEntries =
      DirectoryBytes.size() / sizeof(llvm::object::debug_directory);

  std::optional<llvm::ArrayRef<uint8_t>> LinkerPayload;
  bool BadLinkerPayload = false;
  for (size_t I = 0; I < NumEntries; ++I) {
    llvm::object::debug_directory DbgEntry;
    std::memcpy(&DbgEntry, DirectoryBytes.data() + I * sizeof(DbgEntry),
                sizeof(DbgEntry));
    const bool Linker = DbgEntry.Type == llvm::COFF::IMAGE_DEBUG_TYPE_POGO;
    if (DbgEntry.Type != llvm::COFF::IMAGE_DEBUG_TYPE_CODEVIEW &&
        !(Linker && DataGroups))
      continue;
    auto Payload = detail::resolveCodeViewPayload(
        FileBytes, Sections, DbgEntry.AddressOfRawData,
        DbgEntry.PointerToRawData, DbgEntry.SizeOfData);
    if (!Payload) {
      llvm::consumeError(Payload.takeError());
      if (Linker)
        BadLinkerPayload = true;
      else
        Registry.observeMalformed();
      continue;
    }
    if (Linker) {
      if (LinkerPayload && *LinkerPayload != *Payload)
        BadLinkerPayload = true;
      LinkerPayload = *Payload;
      continue;
    }

    auto Record = detail::parseCodeViewIdentity(*Payload);
    if (!Record) {
      llvm::consumeError(Record.takeError());
      Registry.observeMalformed();
      continue;
    }
    Registry.observe(*Record);
  }

  if (DataGroups &&
      (BadLinkerPayload ||
       (LinkerPayload && !collectLinkerDataRanges(*LinkerPayload, Sections, Img,
                                                  *DataGroups)))) {
    DataGroups->clear();
    Img.addLoadDiagnostic("pe.linker_data_groups",
                          "Malformed or conflicting PE linker group metadata; "
                          "section permissions retained for base relocations.");
  }
  Publish();
  LLVM_DEBUG(llvm::dbgs() << "coff: CodeView PDB identity state = "
                          << static_cast<unsigned>(
                                 Img.DynInfo.CodeViewPDBIdentityState)
                          << ", path = " << Img.DynInfo.PDBPath << "\n");
}

namespace {
template <typename LoadCfgT>
llvm::ArrayRef<LoadConfigCallableField> callableFields() {
  static constexpr LoadConfigCallableField Fields[] = {
      {offsetof(LoadCfgT, GuardCFCheckFunction),
       RuntimeCallablePointerSlotKind::GuardCFCheck},
      {offsetof(LoadCfgT, GuardCFCheckDispatch),
       RuntimeCallablePointerSlotKind::GuardCFDispatch},
      {offsetof(LoadCfgT, GuardRFFailureRoutineFunctionPointer),
       RuntimeCallablePointerSlotKind::GuardRFFailureRoutine},
      {offsetof(LoadCfgT, GuardRFVerifyStackPointerFunctionPointer),
       RuntimeCallablePointerSlotKind::GuardRFVerifyStackPointer},
      {offsetof(LoadCfgT, GuardXFGCheckFunctionPointer),
       RuntimeCallablePointerSlotKind::GuardXFGCheck},
      {offsetof(LoadCfgT, GuardXFGDispatchFunctionPointer),
       RuntimeCallablePointerSlotKind::GuardXFGDispatch},
      {offsetof(LoadCfgT, GuardXFGTableDispatchFunctionPointer),
       RuntimeCallablePointerSlotKind::GuardXFGTableDispatch},
      {offsetof(LoadCfgT, CastGuardOsDeterminedFailureMode),
       RuntimeCallablePointerSlotKind::CastGuardOsDeterminedFailureMode},
      // The append-only ABI places GuardMemcpy after CastGuard. LLVM's
      // older typed structures stop at CastGuard; don't change their sizeof.
      {offsetof(LoadCfgT, CastGuardOsDeterminedFailureMode) +
           sizeof(LoadCfgT::CastGuardOsDeterminedFailureMode),
       RuntimeCallablePointerSlotKind::GuardMemcpy}};
  return Fields;
}
} // namespace

llvm::ArrayRef<LoadConfigCallableField> loadConfigCallableFields(Bitness Bits) {
  if (Bits == Bitness::Bits64)
    return callableFields<coff_load_configuration64>();
  if (Bits == Bitness::Bits32)
    return callableFields<coff_load_configuration32>();
  return {};
}

namespace {
template <typename LoadCfgT>
void extractLoadCfgFields(uintptr_t CfgPtr, size_t AvailableSize,
                          uint64_t ImageBase, BinaryImage &Img) {
  if (AvailableSize < sizeof(uint32_t))
    return;
  LoadCfgT Cfg{};
  std::memcpy(&Cfg, reinterpret_cast<const void *>(CfgPtr),
              std::min(AvailableSize, sizeof(Cfg)));
  auto Has = [&](size_t Offset, size_t Size) {
    return rangeInBounds(Offset, Size, AvailableSize);
  };
  auto ToRVA = [&](uint64_t VA) -> va_t {
    return VA >= ImageBase ? VA - ImageBase : 0;
  };
  auto RecordRuntimeCallableSlot = [&](size_t Offset, size_t Width,
                                       uint64_t SlotVA,
                                       RuntimeCallablePointerSlotKind Kind) {
    if (!Has(Offset, Width) || SlotVA < ImageBase ||
        SlotVA > std::numeric_limits<va_t>::max())
      return;
    if (!Img.recordRuntimeCallablePointerSlot(static_cast<va_t>(SlotVA), Kind))
      return;
    // Until the loader writes the slot, it names a function of this image
    // the runtime calls instead, such as _guard_check_icall_nop.
    if (const uint8_t *P =
            Img.readVA(static_cast<va_t>(SlotVA), Img.getPointerSize()))
      if (const uint64_t Default = readPtr(P, Img.is64Bit()))
        Img.recordRuntimeFunction(static_cast<va_t>(Default));
  };

  if (Has(offsetof(LoadCfgT, SecurityCookie), sizeof(Cfg.SecurityCookie)) &&
      Cfg.SecurityCookie >= ImageBase)
    Img.DynInfo.SecurityCookieRVA = Cfg.SecurityCookie - ImageBase;
  if (Has(offsetof(LoadCfgT, GuardCFCheckFunction),
          sizeof(Cfg.GuardCFCheckFunction)) &&
      Cfg.GuardCFCheckFunction >= ImageBase)
    Img.DynInfo.GuardCFCheckFunctionRVA = Cfg.GuardCFCheckFunction - ImageBase;
  if (Has(offsetof(LoadCfgT, GuardFlags), sizeof(Cfg.GuardFlags)))
    Img.DynInfo.GuardFlags = Cfg.GuardFlags;
  if (Has(offsetof(LoadCfgT, GuardCFFunctionTable),
          sizeof(Cfg.GuardCFFunctionTable)))
    Img.DynInfo.GuardCFFunctionTableRVA = ToRVA(Cfg.GuardCFFunctionTable);
  if (Has(offsetof(LoadCfgT, GuardCFFunctionCount),
          sizeof(Cfg.GuardCFFunctionCount)))
    Img.DynInfo.GuardCFFunctionCount = Cfg.GuardCFFunctionCount;
  if (Has(offsetof(LoadCfgT, GuardEHContinuationTable),
          sizeof(Cfg.GuardEHContinuationTable)))
    Img.DynInfo.GuardEHContinuationTableRVA =
        ToRVA(Cfg.GuardEHContinuationTable);
  if (Has(offsetof(LoadCfgT, GuardEHContinuationCount),
          sizeof(Cfg.GuardEHContinuationCount)))
    Img.DynInfo.GuardEHContinuationCount = Cfg.GuardEHContinuationCount;

  const size_t PointerWidth = sizeof(Cfg.CastGuardOsDeterminedFailureMode);
  for (const auto &Field : loadConfigCallableFields(Img.Bits)) {
    if (!Has(Field.Offset, PointerWidth))
      continue;
    const auto *Bytes =
        reinterpret_cast<const uint8_t *>(CfgPtr) + Field.Offset;
    RecordRuntimeCallableSlot(Field.Offset, PointerWidth,
                              readPtr(Bytes, PointerWidth == sizeof(uint64_t)),
                              Field.Kind);
  }
}
} // anonymous namespace

void parseLoadConfiguration(const COFFObjectFile &Obj, BinaryImage &Img,
                            uint64_t ImageBase) {
  bool Is64 = (Obj.getPE32PlusHeader() != nullptr);
  const data_directory *LoadCfgDir =
      Obj.getDataDirectory(llvm::COFF::LOAD_CONFIG_TABLE);
  if (!LoadCfgDir || LoadCfgDir->RelativeVirtualAddress == 0 ||
      LoadCfgDir->Size == 0)
    return;

  Img.DynInfo.LoadConfigRVA = LoadCfgDir->RelativeVirtualAddress;

  uintptr_t CfgPtr;
  if (auto Err = Obj.getRvaPtr(LoadCfgDir->RelativeVirtualAddress, CfgPtr)) {
    llvm::consumeError(std::move(Err));
    return;
  }

  llvm::StringRef FileData = Obj.getData();
  uintptr_t FileBegin = reinterpret_cast<uintptr_t>(FileData.data());
  uintptr_t FileEnd = FileBegin + FileData.size();
  size_t AvailableSize =
      (CfgPtr >= FileBegin && CfgPtr <= FileEnd) ? (FileEnd - CfgPtr) : 0;
  if (AvailableSize < sizeof(uint32_t))
    return;
  // The structure's own leading `Size` decides which fields exist, not the
  // data directory's size.  Every MSVC link.exe since the field was added has
  // left the directory size at the value contemporary with the linker while
  // emitting the full modern structure, so clamping to it drops the SafeSEH
  // handler table and the whole Control Flow Guard block on images that
  // plainly carry them.  Windows itself reads this field, so trusting it is
  // what makes the decode agree with the loader.
  uint32_t DeclaredSize =
      readLE<uint32_t>(reinterpret_cast<const uint8_t *>(CfgPtr));
  if (DeclaredSize < sizeof(uint32_t))
    return;
  AvailableSize = std::min<size_t>(AvailableSize, DeclaredSize);
  Img.DynInfo.LoadConfigSize = static_cast<uint32_t>(AvailableSize);

  if (Is64)
    extractLoadCfgFields<llvm::object::coff_load_configuration64>(
        CfgPtr, AvailableSize, ImageBase, Img);
  else
    extractLoadCfgFields<llvm::object::coff_load_configuration32>(
        CfgPtr, AvailableSize, ImageBase, Img);

  LLVM_DEBUG({
    if (Img.DynInfo.SecurityCookieRVA != 0)
      llvm::dbgs() << "coff: security cookie RVA=0x"
                   << llvm::utohexstr(Img.DynInfo.SecurityCookieRVA) << "\n";
    if (Img.DynInfo.GuardCFCheckFunctionRVA != 0)
      llvm::dbgs() << "coff: CF Guard check RVA=0x"
                   << llvm::utohexstr(Img.DynInfo.GuardCFCheckFunctionRVA)
                   << "\n";
  });
}

} // namespace coff_loader
} // namespace neverd
