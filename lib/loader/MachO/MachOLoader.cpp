//===- MachOLoader.cpp - Mach-O binary format loader --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements Mach-O loading using LLVM's Object/MachO API: header
/// validation, segment/section parsing, symbol table resolution, and
/// stub-to-import mapping via indirect symbol table.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/MachO/MachOLoader.h"

#include "DataInCode.h"
#include "DyldCacheLoading.h"
#include "MachOFileset.h"

#include "neverd/Limits.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Go/GoRuntimeEH.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/MachO/DyldSharedCache.h"
#include "neverd/loader/MachO/MachOARM32Mode.h"
#include "neverd/loader/MachO/MachOExceptions.h"
#include "neverd/loader/MachO/MachOLoaderUtils.h"
#include "neverd/loader/ObjC/ObjCEH.h"
#include "neverd/loader/ObjC/ObjCMethods.h"
#include "neverd/loader/Rust/RustEH.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/Limits.h"
#include "neverd/support/SHA256.h"
#include "neverd/support/WorkerThreadCount.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/MachOUniversal.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <future>
#include <vector>

#define DEBUG_TYPE "neverd-macho-loader"

namespace neverd {

namespace {

using namespace llvm::MachO;

Arch cpuTypeToArch(uint32_t CpuType, bool Is64) {
  if (Is64) {
    switch (CpuType) {
    case CPU_TYPE_X86_64:
      return Arch::X64;
    case CPU_TYPE_ARM64:
      return Arch::AArch64;
    default:
      return Arch::Unknown;
    }
  }
  switch (CpuType) {
  case CPU_TYPE_X86:
    return Arch::X86;
  case CPU_TYPE_ARM:
    return Arch::ARM;
  default:
    return Arch::Unknown;
  }
}

/// How the load dialog names a cputype value.
std::string cpuName(uint32_t CpuType, uint32_t CpuSubtype = 0) {
#define NEVERD_MACHO_CPU_SUBTYPE(CPU, Subtype, Name)                           \
  if (CpuType == CPU && (CpuSubtype & ~uint32_t(CPU_SUBTYPE_MASK)) == Subtype) \
    return Name;
#include "neverd/loader/MachO/MachONames.def"
  switch (CpuType) {
#define NEVERD_MACHO_CPU(Value, Name)                                          \
  case Value:                                                                  \
    return Name;
#include "neverd/loader/MachO/MachONames.def"
  }
  return llvm::formatv("CPU {0:x}", CpuType).str();
}

/// How the load dialog names a filetype value.
std::string fileTypeName(uint32_t FileType) {
  switch (FileType) {
#define NEVERD_MACHO_FILE(Value, Name)                                         \
  case Value:                                                                  \
    return Name;
#include "neverd/loader/MachO/MachONames.def"
  }
  return llvm::formatv("type {0}", FileType).str();
}

/// Whether load() reads \p Obj, as which processor, into \p Row.
void judge(const llvm::object::MachOObjectFile &Obj, LoadCandidate &Row) {
  const uint32_t CpuType =
      Obj.is64Bit() ? Obj.getHeader64().cputype : Obj.getHeader().cputype;
  Row.TheArch = cpuTypeToArch(CpuType, Obj.is64Bit());
  Row.Bits = Obj.is64Bit() ? 64 : 32;
  Row.BigEndian = !Obj.isLittleEndian();
  Row.Loadable = Row.TheArch != Arch::Unknown;
  if (!Row.Loadable)
    Row.Reason = llvm::formatv(getLoadReasonText(LoadReason::Processor).data(),
                               cpuName(CpuType))
                     .str();
}

} // anonymous namespace

llvm::Expected<BinaryImage>
MachOLoader::load(const std::filesystem::path &Path) {
  if (!CacheImage.empty()) {
    auto Opened = macho_loader::DyldSharedCache::open(Path, Progress);
    if (!Opened)
      return Opened.takeError();
    auto Cache =
        std::make_shared<macho_loader::DyldSharedCache>(std::move(*Opened));
    const auto Images = Cache->images();
    auto Selected = llvm::find_if(
        Images, [&](const auto &Image) { return Image.Path == CacheImage; });
    if (Selected == Images.end() ||
        llvm::count_if(Images, [&](const auto &Image) {
          return Image.Path == CacheImage;
        }) != 1)
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     macho_loader::cache_load::kImageMissing);
    const size_t Index = Selected - Images.begin();
    auto Prepared = Cache->prepareImage(Index, Progress);
    if (!Prepared)
      return Prepared.takeError();
    const llvm::StringRef Bytes(
        reinterpret_cast<const char *>(Prepared->data()), Prepared->size());
    return loadBufferImpl(llvm::MemoryBufferRef(Bytes, Selected->Path),
                          std::move(Cache), Index);
  }
  auto Buffer = readFileBuffer(Path, BinaryFormat::MachO, Progress);
  if (!Buffer)
    return Buffer.takeError();
  if (macho_loader::DyldSharedCache::hasMagic((*Buffer)->getBuffer()))
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        macho_loader::cache_load::kSelectionRequired);
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
MachOLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  if (!CacheImage.empty())
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        macho_loader::cache_load::kBufferUnavailable);
  return loadBufferImpl(Buffer, nullptr);
}

llvm::Expected<BinaryImage> MachOLoader::loadBufferImpl(
    llvm::MemoryBufferRef Buffer,
    std::shared_ptr<const macho_loader::DyldSharedCache> Cache,
    size_t ImageIndex) {
  Progress.report("parse", 0, 1, "Mach-O tables");
  // A slice is read from a universal file, never from a shared cache.
  macho_loader::UniversalSliceRead SliceRead;
  auto OpenOr = macho_loader::openMachOBuffer(
      Buffer, Cache ? "" : UniversalSlice, &SliceRead);
  if (!OpenOr)
    return OpenOr.takeError();

  auto MachOObj = std::move(*OpenOr);
  // A file set holds images, each read on its own: the one its member
  // choice names, from its header's file offset, the collection kept for
  // the fixups it holds for its images.
  std::unique_ptr<llvm::object::MachOObjectFile> Collection;
  std::string FilesetImage;
  if (!Cache && macho_loader::isFileset(*MachOObj)) {
    auto Entries = macho_loader::filesetEntries(*MachOObj);
    if (!Entries)
      return Entries.takeError();
    if (FilesetMember.empty()) {
      std::string Ids;
      for (const auto &E : *Entries)
        Ids += (Ids.empty() ? "" : ", ") + E.Id;
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "macho: the file is a Mach-O file set of " +
              std::to_string(Entries->size()) +
              " images; choose one (archive_member): " + Ids);
    }
    auto Entry = macho_loader::chooseFilesetEntry(*Entries, FilesetMember);
    if (!Entry)
      return Entry.takeError();
    auto EntryObj = llvm::object::MachOObjectFile::create(
        MachOObj->getMemoryBufferRef(), MachOObj->isLittleEndian(),
        MachOObj->is64Bit(), 0, 0, Entry->FileOff);
    if (!EntryObj)
      return EntryObj.takeError();
    if (macho_loader::isFileset(**EntryObj))
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "macho: file set: its image " + Entry->Id +
                                         " is a file set itself");
    // A pageable or auxiliary kernel collection keeps each image's fixups
    // with the image, of pointers that lead into the collections below it.
    for (const auto &LC : (*EntryObj)->load_commands())
      if (LC.C.cmd == LC_DYLD_CHAINED_FIXUPS)
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "macho: file set: its image " + Entry->Id +
                " keeps its own chained fixups, as a pageable or auxiliary "
                "kernel collection's images do, whose pointers lead into "
                "other collections, which NeverD does not read");
    Collection = std::move(MachOObj);
    MachOObj = std::move(*EntryObj);
    FilesetImage = Entry->Id;
  } else if (!FilesetMember.empty()) {
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "a member is chosen, but the file is no static library or Mach-O "
        "file set");
  }
  const auto &Obj = *MachOObj;

  if (Cache && Obj.getHeader().filetype != MH_DYLIB &&
      Obj.getHeader().filetype != MH_DYLINKER)
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        macho_loader::cache_load::kImageTypeUnsupported);

  bool Is64 = Obj.is64Bit();
  bool IsLE = Obj.isLittleEndian();
  if (!IsLE)
    return llvm::make_error<llvm::StringError>(
        "macho: big-endian not supported", llvm::inconvertibleErrorCode());

  BinaryImage Img;
  const auto OriginalBytes = llvm::arrayRefFromStringRef(Buffer.getBuffer());
  std::future<decltype(sha256(OriginalBytes))> PendingDigest;
  if (Cache) {
    Img.Format = BinaryFormat::MachO;
    Img.MachOSharedCache = std::move(Cache);
    Img.MachOSharedCacheImagePath =
        Img.MachOSharedCache->images()[ImageIndex].Path;
    Img.MachOSharedCacheFileSHA256 =
        Img.MachOSharedCache->fileDigests(Progress);
    Img.InputFileSHA256 = Img.MachOSharedCacheFileSHA256.front();
  } else if (DigestsInput && !Progress.Stop &&
             OriginalBytes.size() > limits::support::kLoadByteCheckpointBytes &&
             workerThreadCount() > 1) {
    Img.Format = BinaryFormat::MachO;
    Progress.report("hash", 0, OriginalBytes.size());
    // The selected object and the digest only read the borrowed input. The
    // future joins before the buffer can expire, including on parse errors.
    PendingDigest =
        std::async([OriginalBytes] { return sha256(OriginalBytes); });
  } else {
    initializeImage(Buffer, Img, BinaryFormat::MachO, /*CopyRaw=*/false,
                    Progress);
  }
  Img.IsRelocatable = Obj.getHeader().filetype == MH_OBJECT;
  Img.ReadsStaticSymbols = ReadsStaticSymbols;
  Img.MachOUniversalSlice = std::move(SliceRead.Name);
  Img.MachOUniversalOtherSlice = SliceRead.Other;
  Img.MachOIsDylib = Obj.getHeader().filetype == MH_DYLIB;
  Img.DynInfo.MachOFileType = Obj.getHeader().filetype;
  // An executable linked without MH_PIE runs at its link address.
  Img.LoadsAtLinkAddress = !Img.MachOSharedCache &&
                           Obj.getHeader().filetype == MH_EXECUTE &&
                           !(Obj.getHeader().flags & MH_PIE);
  llvm::StringRef ObjBytes = Obj.getData();
  copyImageBytes(llvm::arrayRefFromStringRef(ObjBytes), Img.Raw, Progress);

  uint32_t CpuType = Is64 ? Obj.getHeader64().cputype : Obj.getHeader().cputype;
  Img.Arch = cpuTypeToArch(CpuType, Is64);
  Img.MachOCPUSubtype =
      Is64 ? Obj.getHeader64().cpusubtype : Obj.getHeader().cpusubtype;
  Img.Bits = Is64 ? Bitness::Bits64 : Bitness::Bits32;
  if (Img.Arch == Arch::Unknown)
    return llvm::make_error<llvm::StringError>(
        "macho: unsupported cpu type 0x" + llvm::utohexstr(CpuType),
        llvm::inconvertibleErrorCode());
  if (Img.Arch == Arch::ARM) {
    auto ModeInfo = macho_arm32::parseModeInfo(
        Img.Raw, Img.ReadsStaticSymbols || Img.IsRelocatable);
    if (!ModeInfo)
      return ModeInfo.takeError();
    Img.Mode = ModeInfo->UniformMode;
    Img.ARMRequiredMode = ModeInfo->RequiredMode;
    // Only the M-profile CPU subtypes require a state.
    Img.ARMMicrocontrollerProfile =
        ModeInfo->RequiredMode == InstructionMode::Thumb;
    Img.ARMCodeModeEntries = std::move(ModeInfo->CodeSymbolModes);
  }

  va_t TextVMAddr = 0;
  bool HasTextVMAddr = false;
  macho_loader::DyldInfoOffsets DyldInfo;
  macho_loader::FunctionStartsInfo FuncStarts;
  linkedit_data_command Dice{};
  macho_loader::ChainedFixupsInfo ChainedFixups;
  std::vector<macho_loader::SectionInfo> Sections;
  const uint8_t *BasePtr = Img.Raw.data();
  size_t FileSize = Img.Raw.size();
  bool InvalidAddressRange = false;
  bool InvalidFileRange = false;
  bool OverlappingObjectSections = false;

  auto AddSection = [&](const char *SectName, const char *SegName,
                        uint64_t Addr, uint64_t Size, uint32_t Offset,
                        uint32_t Align, uint32_t Flags, uint32_t Reserved1,
                        uint32_t Reserved2, uint32_t SegProt) {
    if (Size > InvalidVA - Addr) {
      InvalidAddressRange = true;
      return;
    }
    macho_loader::SectionInfo Info;
    Info.Name = readMachOName(SectName);
    Info.SegName = readMachOName(SegName);
    Info.Addr = Addr;
    Info.Size = Size;
    Info.Reserved1 = Reserved1;
    Info.Flags = Flags & llvm::MachO::SECTION_TYPE;
    Info.StubSize = Reserved2;
    Sections.push_back(Info);
    bool IsZeroFill = Info.Flags == llvm::MachO::S_ZEROFILL ||
                      Info.Flags == llvm::MachO::S_GB_ZEROFILL ||
                      Info.Flags == llvm::MachO::S_THREAD_LOCAL_ZEROFILL;
    if (!IsZeroFill && Size > 0 && !rangeInBounds(Offset, Size, FileSize)) {
      InvalidFileRange = true;
      return;
    }

    Section ImgSec;
    ImgSec.Name = Info.Name;
    ImgSec.SegmentName = Info.SegName;
    ImgSec.VA = Addr;
    ImgSec.Size = Size;
    ImgSec.FileOff = Offset;
    ImgSec.FileSz = IsZeroFill ? 0 : Size;
    // section.align is an exponent.  Malformed values >= the uint32_t width
    // must not become an undefined shift; fall back to byte alignment.
    ImgSec.Alignment = Align < 32 ? (1u << Align) : 1u;
    ImgSec.Type = Flags;
    if (Img.IsRelocatable) {
      // MH_OBJECT uses one coarse LC_SEGMENT (commonly RWX) for sections that
      // will land in different final segments.  Section attrs and segname carry
      // the intended permissions.
      ImgSec.Flags = SegmentFlags::Readable;
      bool IsInstructions = Flags & (llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
                                     llvm::MachO::S_ATTR_SOME_INSTRUCTIONS);
      bool IsReadOnlySegment =
          Info.SegName == section_names::macho::TextSeg ||
          Info.SegName == section_names::macho::DataConstSeg;
      if (IsInstructions) {
        ImgSec.Flags = ImgSec.Flags | SegmentFlags::Executable;
      } else if (!IsReadOnlySegment &&
                 (Info.SegName == section_names::macho::DataSeg ||
                  (SegProt & llvm::MachO::VM_PROT_WRITE))) {
        ImgSec.Flags = ImgSec.Flags | SegmentFlags::Writable;
      }
    } else {
      ImgSec.Flags = machoProtToNd(SegProt);
    }
    if (ImgSec.FileSz > 0) {
      ImgSec.Data.assign(BasePtr + Offset, BasePtr + Offset + Size);
    } else if (Img.IsRelocatable && IsZeroFill &&
               Size <= limits::kMaxSegmentZeroFill) {
      ImgSec.Data.resize(static_cast<size_t>(Size), 0);
    }
    if (Img.IsRelocatable && ImgSec.Size != 0) {
      Segment Seg;
      Seg.Name = ImgSec.SegmentName;
      Seg.VA = ImgSec.VA;
      Seg.Size = ImgSec.Size;
      Seg.FileOff = ImgSec.FileOff;
      Seg.FileSz = ImgSec.FileSz;
      Seg.Flags = ImgSec.Flags;
      Seg.Data = ImgSec.Data;
      for (const Segment &Existing : Img.Segments) {
        Progress.check();
        if (Seg.VA < Existing.VA + Existing.Size &&
            Existing.VA < Seg.VA + Seg.Size) {
          OverlappingObjectSections = true;
          break;
        }
      }
      if (!HasTextVMAddr && Seg.Name == section_names::macho::TextSeg &&
          Seg.isExecutable()) {
        TextVMAddr = Seg.VA;
        HasTextVMAddr = true;
      }
      Img.Segments.push_back(std::move(Seg));
    }
    Img.Sections.push_back(std::move(ImgSec));
  };

  auto AddSegment = [&](const char *Name, uint64_t VMAddr, uint64_t VMSize,
                        uint64_t FileOff, uint64_t FileSz, uint32_t Prot,
                        uint32_t Flags) {
    if (VMSize > InvalidVA - VMAddr) {
      InvalidAddressRange = true;
      return;
    }
    if (FileSz > 0 && !rangeInBounds(FileOff, FileSz, FileSize)) {
      InvalidFileRange = true;
      return;
    }
    if (Img.IsRelocatable)
      return;
    // Packed linkedit bytes have file identity only. Their original VM range
    // remains readable through the owning cache, never through this projection.
    if (Img.MachOSharedCache &&
        readMachOName(Name) == section_names::macho::LinkeditSeg)
      return;
    // A segment may carry more file bytes than it maps.  Go's internal Mach-O
    // linker emits `__DWARF` with a zero vmsize and the entire debug payload in
    // the file, and a `.dSYM` companion is built the same way.  Those bytes are
    // deliberately outside the address space, so the segment maps only what its
    // vmsize covers; treating the excess as corruption would reject every Go
    // macOS binary.
    const uint64_t MappedFileSz = std::min(FileSz, VMSize);
    Segment Seg;
    Seg.Name = readMachOName(Name);
    Seg.VA = VMAddr;
    Seg.Size = VMSize;
    Seg.FileOff = FileOff;
    Seg.FileSz = MappedFileSz;
    Seg.Flags = machoProtToNd(Prot);
    Seg.ReadOnlyAfterRelocations = (Flags & SG_READ_ONLY) != 0;
    if (MappedFileSz > 0) {
      Seg.Data.assign(BasePtr + FileOff, BasePtr + FileOff + MappedFileSz);
      // vmsize is untrusted; only zero-fill up to the cap (see
      // kMaxSegmentZeroFill) so a crafted size cannot force a huge allocation.
      if (VMSize > MappedFileSz && VMSize <= limits::kMaxSegmentZeroFill)
        Seg.Data.resize(static_cast<size_t>(VMSize), 0);
    }
    if (Seg.Name == section_names::macho::TextSeg) {
      TextVMAddr = Seg.VA;
      HasTextVMAddr = true;
    }
    Img.Segments.push_back(std::move(Seg));
  };

  for (const auto &LC : Obj.load_commands()) {
    Progress.check();
    if (LC.C.cmd == LC_SEGMENT_64 && Is64) {
      auto SegCmd = Obj.getSegment64LoadCommand(LC);
      AddSegment(SegCmd.segname, SegCmd.vmaddr, SegCmd.vmsize, SegCmd.fileoff,
                 SegCmd.filesize, SegCmd.initprot, SegCmd.flags);
      for (uint32_t SI = 0; SI < SegCmd.nsects; ++SI) {
        Progress.check();
        auto S = Obj.getSection64(LC, SI);
        AddSection(S.sectname, S.segname, S.addr, S.size, S.offset, S.align,
                   S.flags, S.reserved1, S.reserved2, SegCmd.initprot);
      }
    }

    if (LC.C.cmd == LC_SEGMENT && !Is64) {
      auto SegCmd = Obj.getSegmentLoadCommand(LC);
      AddSegment(SegCmd.segname, SegCmd.vmaddr, SegCmd.vmsize, SegCmd.fileoff,
                 SegCmd.filesize, SegCmd.initprot, SegCmd.flags);
      for (uint32_t SI = 0; SI < SegCmd.nsects; ++SI) {
        Progress.check();
        auto S = Obj.getSection(LC, SI);
        AddSection(S.sectname, S.segname, S.addr, S.size, S.offset, S.align,
                   S.flags, S.reserved1, S.reserved2, SegCmd.initprot);
      }
    }

    if (LC.C.cmd == LC_DATA_IN_CODE)
      Dice = Obj.getLinkeditDataLoadCommand(LC);

    if (LC.C.cmd == LC_FUNCTION_STARTS &&
        LC.C.cmdsize >= sizeof(linkedit_data_command)) {
      auto LDC = Obj.getLinkeditDataLoadCommand(LC);
      FuncStarts.DataOff = LDC.dataoff;
      FuncStarts.DataSize = LDC.datasize;
    }

    if (LC.C.cmd == LC_DYLD_CHAINED_FIXUPS &&
        LC.C.cmdsize >= sizeof(linkedit_data_command)) {
      Img.MachOChainedFixupsAmbiguous |= Img.MachOHasChainedFixups;
      Img.MachOHasChainedFixups = true;
      auto LDC = Obj.getLinkeditDataLoadCommand(LC);
      ChainedFixups.DataOff = LDC.dataoff;
      ChainedFixups.DataSize = LDC.datasize;
    }

    if (LC.C.cmd == LC_DYLD_EXPORTS_TRIE &&
        LC.C.cmdsize >= sizeof(linkedit_data_command)) {
      auto LDC = Obj.getLinkeditDataLoadCommand(LC);
      if (DyldInfo.ExportOff == 0) {
        DyldInfo.ExportOff = LDC.dataoff;
        DyldInfo.ExportSize = LDC.datasize;
      }
    }
  }

  if (InvalidAddressRange)
    return llvm::make_error<llvm::StringError>(
        "macho: virtual address range overflows",
        llvm::inconvertibleErrorCode());
  if (InvalidFileRange)
    return llvm::make_error<llvm::StringError>(
        "macho: segment or section file range is invalid",
        llvm::inconvertibleErrorCode());
  if (OverlappingObjectSections)
    return llvm::make_error<llvm::StringError>(
        "macho: relocatable sections overlap", llvm::inconvertibleErrorCode());

  if (Dice.datasize)
    if (auto E =
            loadMachODataInCode(Img, Dice,
                                Obj.isLittleEndian() ? llvm::endianness::little
                                                     : llvm::endianness::big))
      return E;

  macho_loader::parseDyldInfoLoadCommands(Obj, DyldInfo);

  if (Img.Segments.empty())
    return llvm::make_error<llvm::StringError>("macho: no segments found",
                                               llvm::inconvertibleErrorCode());

  va_t Lo = InvalidVA;
  for (const auto &Seg : Img.Segments)
    if (Seg.VA < Lo)
      Lo = Seg.VA;
  Img.Base = (Lo != InvalidVA) ? Lo : 0;

  // TextVMAddr is the image base: the VA of the segment that maps the Mach
  // header (file offset 0).  LC_MAIN entryoff, LC_FUNCTION_STARTS deltas, the
  // export trie and chained-fixup offsets are all encoded relative to it.
  // Conventionally that segment is named __TEXT (handled above), but a
  // packer/protector can rename it; when no segment carries the canonical name
  // fall back to whichever segment actually maps file offset 0 so symbol VAs
  // stay correct for renamed layouts.  filesize>0 excludes __PAGEZERO (which
  // also has fileoff 0 but maps no bytes).
  if (!HasTextVMAddr)
    for (const auto &Seg : Img.Segments)
      if (Seg.FileOff == 0 && Seg.FileSz > 0) {
        TextVMAddr = Seg.VA;
        HasTextVMAddr = true;
        break;
      }

  macho_loader::parseEntryPoint(Obj, Img, TextVMAddr);
  macho_loader::parseRuntimeLoadCommands(Obj, Img);

  for (const macho_loader::SectionInfo &Sec : Sections)
    if (Sec.Flags == llvm::MachO::S_SYMBOL_STUBS ||
        Sec.Name == section_names::macho::ObjCStubs ||
        Sec.Name == section_names::macho::StubHelper)
      Img.recordImportStubRange(Sec.Addr, Sec.Size);

  Progress.check();
  // --- Symbol table ---
  for (auto SI = Obj.symbol_begin(), SE = Obj.symbol_end(); SI != SE; ++SI) {
    Progress.check();
    llvm::object::DataRefImpl DRI = SI->getRawDataRefImpl();
    uint64_t SymAddr;
    uint8_t NType, NSect;

    if (Is64) {
      auto Entry = Obj.getSymbol64TableEntry(DRI);
      SymAddr = Entry.n_value;
      NType = Entry.n_type;
      NSect = Entry.n_sect;
    } else {
      auto Entry = Obj.getSymbolTableEntry(DRI);
      SymAddr = Entry.n_value;
      NType = Entry.n_type;
      NSect = Entry.n_sect;
    }

    // STABS entries describe debug records, not addressable symbols. N_FUN
    // duplicates ordinary function names; N_OSO carries an object timestamp.
    if ((NType & llvm::MachO::N_STAB) != 0)
      continue;

    // N_UNDF's n_value is a common-symbol size or linker bookkeeping, not an
    // addressable definition. Some linked Swift images retain a nonzero
    // undefined record beside the actual N_SECT metadata symbol. Publishing
    // both as image symbols makes the exact storage identity look ambiguous.
    if ((NType & llvm::MachO::N_TYPE) == llvm::MachO::N_UNDF)
      continue;
    // Declined, a linked image keeps what strip leaves: the symbols it
    // exports.
    if (!Img.ReadsStaticSymbols && !Img.IsRelocatable &&
        macho_loader::isStrippedSymbol(NType))
      continue;

    bool IsSect = (NType & llvm::MachO::N_TYPE) == llvm::MachO::N_SECT &&
                  NSect > 0 && NSect <= Img.Sections.size();
    if (SymAddr == 0 && !IsSect)
      continue;

    auto NameOrErr = Obj.getSymbolName(DRI);
    if (!NameOrErr) {
      llvm::consumeError(NameOrErr.takeError());
      continue;
    }
    if (NameOrErr->empty())
      continue;
    // LLVM's local `ltmp<N>` marks where a section of an object starts, for
    // the relocations that name it, at the address of whatever begins there:
    // a function or a datum another symbol names.
    if ((NType & llvm::MachO::N_EXT) == 0 && NameOrErr->starts_with("ltmp"))
      continue;

    if (Img.Arch == Arch::ARM && IsSect)
      SymAddr = clearThumbBit(SymAddr);

    Symbol Sym;
    Sym.Name = NameOrErr->str();
    Sym.Addr = SymAddr;
    if (IsSect) {
      const Section &Sec = Img.Sections[NSect - 1];
      const bool IsInstructions =
          (Sec.Type & (llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
                       llvm::MachO::S_ATTR_SOME_INSTRUCTIONS)) != 0;
      // Mach-O has no ELF-style symbol type for distinguishing functions from
      // labels. Clang/LLVM's `.L` names are assembler-local control-flow labels
      // inside a function and must not shorten the owning function's CFG.
      const bool IsAssemblerLocalLabel = NameOrErr->starts_with(".L");
      Sym.IsFunc =
          IsInstructions && Sec.contains(SymAddr) && !IsAssemblerLocalLabel &&
          machODataInCodeRanges(Img.MachODataInCode, SymAddr, 1).empty();
    }
    Img.Symbols.push_back(Sym);

    if (Sym.IsFunc) {
      Export Exp;
      Exp.Name = Sym.Name;
      Exp.Addr = SymAddr;
      Img.Exports.push_back(std::move(Exp));
    }
  }

  // MH_OBJECT nlists have no size field. In a pure-instruction section, the
  // next distinct function symbol or the section end bounds each function.
  // Do not extrapolate through a mixed code/data section.
  if (Obj.getHeader().filetype == MH_OBJECT) {
    for (const Section &Sec : Img.Sections) {
      Progress.check();
      if ((Sec.Type & S_ATTR_PURE_INSTRUCTIONS) == 0 || Sec.Size == 0 ||
          Sec.Size > InvalidVA - Sec.VA)
        continue;
      std::vector<size_t> Functions;
      for (size_t I = 0; I < Img.Symbols.size(); ++I)
        if (Img.Symbols[I].IsFunc && Sec.contains(Img.Symbols[I].Addr))
          Functions.push_back(I);
      std::sort(Functions.begin(), Functions.end(), [&](size_t A, size_t B) {
        return Img.Symbols[A].Addr < Img.Symbols[B].Addr;
      });
      const va_t SectionEnd = Sec.VA + Sec.Size;
      for (size_t I = 0; I < Functions.size(); ++I) {
        Progress.check();
        Symbol &Sym = Img.Symbols[Functions[I]];
        va_t End = SectionEnd;
        for (size_t J = I + 1; J < Functions.size(); ++J)
          if (Img.Symbols[Functions[J]].Addr > Sym.Addr) {
            End = Img.Symbols[Functions[J]].Addr;
            break;
          }
        Sym.Size = End - Sym.Addr;
      }
    }
  }

  Progress.check();
  // --- Apply relocations for .o files ---
  if (Obj.getHeader().filetype == MH_OBJECT) {
    if (llvm::Error Err = macho_loader::applyObjectRelocations(Obj, Img))
      return std::move(Err);
  }

  Progress.check();
  // --- Stub-to-import mapping via indirect symbol table ---
  macho_loader::parseStubImports(Obj, Sections, BasePtr, FileSize, Is64, Img);

  Progress.check();
  // --- Pointer-slot (__got / __la_symbol_ptr) -> import mapping.  Names the
  // GOT-indirect stack-probe call (____chkstk_darwin) the rewriter elides. ---
  macho_loader::parseNonLazyPtrImports(Obj, Sections, BasePtr, FileSize, Is64,
                                       Img);

  macho_loader::parseFunctionStarts(BasePtr, FileSize, FuncStarts, TextVMAddr,
                                    Img);
  macho_loader::parseNeededLibraries(Obj, Img);
  if (Img.MachOSharedCache) {
    if (auto Error = macho_loader::applyCacheSlideFixups(Img, Progress))
      return std::move(Error);
  } else {
    // Both chain containers establish the same exact-slot provenance. Keep
    // load-command presence separate from that post-parse image property.
    const bool HasModernChainedFixups = Img.MachOHasChainedFixups;
    macho_loader::parseBindStreams(BasePtr, FileSize, DyldInfo, Img,
                                   HasTextVMAddr ? TextVMAddr : InvalidVA);
    if (Img.MachOChainedFixupsError.empty()) {
      macho_loader::parseRebaseStream(BasePtr, FileSize, DyldInfo, Img);
      if (HasModernChainedFixups) {
        macho_loader::parseChainedFixupsImports(BasePtr, FileSize,
                                                ChainedFixups, Img);
        macho_loader::parseChainedFixupsRebases(BasePtr, FileSize,
                                                ChainedFixups, TextVMAddr, Img);
      }
    }
  }
  if (!Img.MachOChainedFixupsError.empty())
    return llvm::make_error<llvm::StringError>(Img.MachOChainedFixupsError,
                                               llvm::inconvertibleErrorCode());
  if (Collection) {
    if (llvm::Error Failure = macho_loader::applyKernelCollectionFixups(
            *Collection, Img.Raw, Img))
      return std::move(Failure);
    // The image is a member of the collection, as a static library's is:
    // the project input names it, and its project files are its own. Its
    // file offsets are the file's.
    Img.ArchiveMember = std::move(FilesetImage);
  }
  macho_loader::parseRuntimeFunctionSections(Sections, TextVMAddr, Img);
  macho_loader::parseExportTrie(BasePtr, FileSize, DyldInfo, TextVMAddr, Img);
  macho_loader::parseUUID(Obj, Img);
  macho_loader::parseBuildVersion(Obj, Img);

  parseObjCMethods(Img);
  parseObjCStorage(Img);

  if (llvm::Error Err = applyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(Err);
  if (Img.Arch == Arch::ARM)
    if (llvm::Error Err = discoverARMReachableModes(Img))
      return std::move(Err);
  if (llvm::Error Err = verifyARMFunctionModeHints(Img, ARMFunctionModes))
    return std::move(Err);

  runPostLoadDiscovery(
      Img,
      "macho: loaded " +
          pathToUTF8(std::filesystem::u8path(Buffer.getBufferIdentifier().str())
                         .filename()),
      Progress);
  // Classified before any table is read: a compact-unwind entry names a
  // personality slot, not a language, so what its LSDA means is settled by the
  // image's symbols and sections rather than by the entry.
  Img.ExceptionMetadata.Runtime = detectLanguageRuntime(Img);
  // Personality routines are reached through __got slots bound at load time,
  // so language-table decoding waits until stubs and bindings are known.
  Progress.check();
  macho_unwind::parseDarwinExceptions(Img);
  Progress.check();
  go_loader::parseGoExceptions(Img);
  // Rust and Objective-C share the Itanium tables above rather than emitting
  // their own, so their readings of them run last, over records that are
  // already normalized.
  Progress.check();
  rust_eh::parseRustExceptions(Img);
  Progress.check();
  objc_eh::parseObjCExceptions(Img);
  if (PendingDigest.valid()) {
    Img.InputFileSHA256 = PendingDigest.get();
    Progress.report("hash", OriginalBytes.size(), OriginalBytes.size());
  }
  Progress.report("parse", 1, 1);
  return Img;
}

void MachOLoader::identify(llvm::MemoryBufferRef Buffer,
                           std::vector<LoadCandidate> &Rows) {
  const auto malformed = [&](LoadRow Kind, llvm::Error Error) {
    LoadCandidate Row;
    Row.Row = Kind;
    Row.Format = BinaryFormat::MachO;
    Row.Description =
        Kind == LoadRow::MachO
            ? llvm::formatv(getLoadRowText(Kind).data(), fileTypeName(0),
                            cpuName(0))
                  .str()
            : llvm::formatv(getLoadRowText(Kind).data(), 1, cpuName(0)).str();
    Row.Reason = llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                               llvm::toString(std::move(Error)))
                     .str();
    Rows.push_back(std::move(Row));
  };
  auto Binary = llvm::object::createBinary(Buffer);
  if (!Binary)
    return malformed(LoadRow::MachO, Binary.takeError());
  if (auto *Universal =
          llvm::dyn_cast<llvm::object::MachOUniversalBinary>(Binary->get())) {
    // A row for every slice; load() reads the one chooseUniversalSlice picks
    // unless the load options name another.
    const auto Chosen = macho_loader::chooseUniversalSlice(*Universal);
    std::string ChosenName;
    size_t Index = 0;
    for (const auto &Slice : Universal->objects())
      if (Index++ == Chosen)
        ChosenName = cpuName(Slice.getCPUType(), Slice.getCPUSubType());
    Index = 0;
    for (const auto &Slice : Universal->objects()) {
      LoadCandidate Row;
      Row.Row = LoadRow::FatMachO;
      Row.Format = BinaryFormat::MachO;
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::FatMachO).data(), Index + 1,
                        cpuName(Slice.getCPUType(), Slice.getCPUSubType()))
              .str();
      Row.MachOSlice = Slice.getArchFlagName();
      if (auto Obj = Slice.getAsObjectFile()) {
        judge(**Obj, Row);
      } else {
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Obj.takeError()))
                .str();
      }
      if (Row.Loadable && Chosen != Index) {
        Row.Loadable = false;
        Row.Reason = llvm::formatv(getLoadReasonText(LoadReason::Slice).data(),
                                   ChosenName, Row.MachOSlice)
                         .str();
      }
      Rows.push_back(std::move(Row));
      ++Index;
    }
    return;
  }
  auto *Obj = llvm::dyn_cast<llvm::object::MachOObjectFile>(Binary->get());
  if (!Obj)
    return malformed(LoadRow::MachO,
                     llvm::make_error<llvm::StringError>(
                         "not a Mach-O file", llvm::inconvertibleErrorCode()));
  // A row for every image of a file set, each read on its own.
  if (macho_loader::isFileset(*Obj)) {
    auto Entries = macho_loader::filesetEntries(*Obj);
    if (!Entries)
      return malformed(LoadRow::MachO, Entries.takeError());
    for (const auto &E : *Entries) {
      LoadCandidate Row;
      Row.Row = LoadRow::FilesetEntry;
      Row.Format = BinaryFormat::MachO;
      Row.ArchiveMember = E.Id;
      auto Image = llvm::object::MachOObjectFile::create(
          Obj->getMemoryBufferRef(), Obj->isLittleEndian(), Obj->is64Bit(), 0,
          0, E.FileOff);
      if (!Image) {
        Row.Description =
            llvm::formatv(getLoadRowText(LoadRow::FilesetEntry).data(), E.Id,
                          llvm::formatv(getLoadRowText(LoadRow::MachO).data(),
                                        fileTypeName(0), cpuName(0))
                              .str());
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Image.takeError()))
                .str();
        Rows.push_back(std::move(Row));
        continue;
      }
      const auto &I = **Image;
      const uint32_t Type =
          I.is64Bit() ? I.getHeader64().filetype : I.getHeader().filetype;
      const uint32_t Cpu =
          I.is64Bit() ? I.getHeader64().cputype : I.getHeader().cputype;
      const uint32_t Subtype =
          I.is64Bit() ? I.getHeader64().cpusubtype : I.getHeader().cpusubtype;
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::FilesetEntry).data(), E.Id,
                        llvm::formatv(getLoadRowText(LoadRow::MachO).data(),
                                      fileTypeName(Type), cpuName(Cpu, Subtype))
                            .str())
              .str();
      judge(I, Row);
      Rows.push_back(std::move(Row));
    }
    return;
  }
  LoadCandidate Row;
  Row.Row = LoadRow::MachO;
  Row.Format = BinaryFormat::MachO;
  const uint32_t FileType =
      Obj->is64Bit() ? Obj->getHeader64().filetype : Obj->getHeader().filetype;
  const uint32_t CpuType =
      Obj->is64Bit() ? Obj->getHeader64().cputype : Obj->getHeader().cputype;
  const uint32_t CpuSubtype = Obj->is64Bit() ? Obj->getHeader64().cpusubtype
                                             : Obj->getHeader().cpusubtype;
  Row.Description =
      llvm::formatv(getLoadRowText(LoadRow::MachO).data(),
                    fileTypeName(FileType), cpuName(CpuType, CpuSubtype))
          .str();
  judge(*Obj, Row);
  Rows.push_back(std::move(Row));
}

} // namespace neverd
