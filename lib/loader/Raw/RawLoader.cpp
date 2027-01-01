//===- RawLoader.cpp - Binary files no header describes -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/Raw/RawLoader.h"

#include "../AArch64LinuxEFI.h"
#include "../AArch64LinuxKallsyms.h"
#include "GameBoyAdvance.h"
#include "M68KVectorTable.h"
#include "MegaDrive.h"

#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImageFlags.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/Raw/CortexM.h"
#include "neverd/object/PELayout.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/Path.h"

#include <algorithm>
#include <map>
#include <set>

namespace neverd {

namespace {

#define NEVERD_RAW_TEXT(Id, Text) constexpr llvm::StringLiteral k##Id(Text);
#include "neverd/loader/Raw/RawLoader.def"

llvm::Error rawError(const llvm::Twine &Message) {
  return llvm::make_error<llvm::StringError>("binary: " + Message,
                                             llvm::inconvertibleErrorCode());
}

struct BootSections {
  PESectionFields Text, Data;
  uint64_t FileEnd;
};

// An arm64 Image is a flat boot image even when it doubles as an EFI
// application. Neither the PE entry nor its preferred base replaces the
// caller's raw mapping. Both ways into the kernel must reach stored code.
std::optional<BootSections> bootSections(BinaryImage &Img) {
  if (Img.Raw[0] != 'M' || Img.Raw[1] != 'Z')
    return std::nullopt;
  const auto PE = locatePEHeaders(Img.Raw.data(), Img.Raw.size());
  const auto *Opt = getPE32PlusOptionalHeader(PE);
  if (!Opt || PE.PeOffset < 64 || PE.NumSections != 2 ||
      PE.FileHeader->Machine != llvm::COFF::IMAGE_FILE_MACHINE_ARM64 ||
      Opt->Subsystem != llvm::COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION)
    return std::nullopt;
  const uint64_t Size = getPESizeOfImage(PE);
  const auto BootSize = aarch64LinuxImageSize(Img.Raw);
  if (Size > InvalidVA - Img.Base ||
      (BootSize ? BootSize != Size : Size != Img.Raw.size()))
    return std::nullopt;

  BootSections Layout;
  auto &[Text, Data, FileEnd] = Layout;
  const size_t HeadersEnd = PE.SectionTable - Img.Raw.data() +
                            PE.NumSections * sizeof(llvm::object::coff_section);
  if (!findPESection(PE, ".text", Text) ||
      Text.VirtualAddress != getPESizeOfHeaders(PE) ||
      Text.VirtualAddress < HeadersEnd ||
      Text.PointerToRawData != Text.VirtualAddress ||
      Text.SizeOfRawData > Text.VirtualSize)
    return std::nullopt;
  const auto InCode = [&](uint64_t At) {
    return At >= Text.VirtualAddress && At % 4 == 0 &&
           rangeInBounds(At - Text.VirtualAddress, 4, Text.SizeOfRawData);
  };
  const auto Word = readLE<uint32_t>(Img.Raw.data() + 4);
  const auto Target = branch::a64BranchTarget(Word, 4);
  if (!branch::A64Branch.matches(Word) || !Target || !InCode(*Target) ||
      !InCode(getPEAddressOfEntryPoint(PE)) ||
      Img.Entry - Img.Base >=
          uint64_t(Text.VirtualAddress) + Text.SizeOfRawData)
    return std::nullopt;

  const auto RX = SegmentFlags::Readable | SegmentFlags::Executable;
  const auto RW = SegmentFlags::Readable | SegmentFlags::Writable;
  const uint64_t TextEnd = uint64_t(Text.VirtualAddress) + Text.VirtualSize;
  if (findPESection(PE, ".data", Data)) {
    if (!BootSize || Text.SizeOfRawData != Text.VirtualSize ||
        coffFlagsToNd(Text.Characteristics) != RX ||
        TextEnd != Data.VirtualAddress || !Data.VirtualSize ||
        Data.PointerToRawData != Data.VirtualAddress ||
        Data.SizeOfRawData > Data.VirtualSize ||
        uint64_t(Data.VirtualAddress) + Data.VirtualSize != Size ||
        coffFlagsToNd(Data.Characteristics) != RW)
      return std::nullopt;
  } else {
    // Early EFI stubs put code and data together. The empty relocation
    // placeholder owns no bytes. A pre-image_size stub has no virtual tail.
    PESectionFields Reloc;
    if (!findPESection(PE, ".reloc", Reloc) || Reloc.VirtualAddress ||
        Reloc.VirtualSize || Reloc.PointerToRawData || Reloc.SizeOfRawData ||
        coffFlagsToNd(Reloc.Characteristics) != SegmentFlags::Readable ||
        coffFlagsToNd(Text.Characteristics) != (RX | SegmentFlags::Writable) ||
        TextEnd != Size ||
        (!BootSize && Text.SizeOfRawData != Text.VirtualSize))
      return std::nullopt;
  }
  // A certificate can occupy the same file offsets as virtual zero fill.
  // Never interpret file-only material as initialized kernel data.
  const auto &Last = Data.VirtualSize ? Data : Text;
  const uint64_t End = uint64_t(Last.PointerToRawData) + Last.SizeOfRawData;
  if (End > Img.Raw.size())
    return std::nullopt;
  FileEnd = Img.Raw.size();
  if (const auto *Table = getPEDataDirectory(PE, llvm::COFF::CERTIFICATE_TABLE);
      Table && (Table->Size || Table->RelativeVirtualAddress)) {
    if (!linux_arm64::hasCertificateSuffix(PE, End, FileEnd))
      return std::nullopt;
    FileEnd = End;
  } else if (std::any_of(Img.Raw.begin() + End,
                         Img.Raw.begin() + std::min(FileEnd, Size),
                         [](uint8_t Byte) { return Byte != 0; }))
    return std::nullopt;
  return Layout;
}

} // namespace

std::optional<std::pair<Arch, InstructionMode>>
parseRawProcessor(llvm::StringRef Name) {
#define NEVERD_RAW_PROCESSOR(Spelling, TheArch, TheMode)                       \
  if (Name == Spelling)                                                        \
    return std::make_pair(Arch::TheArch, InstructionMode::TheMode);
#include "neverd/loader/Raw/RawLoader.def"
  return std::nullopt;
}

llvm::StringRef getRawProcessorName(Arch TheArch, InstructionMode Mode) {
#define NEVERD_RAW_PROCESSOR(Spelling, A, M)                                   \
  if (TheArch == Arch::A && Mode == InstructionMode::M)                        \
    return Spelling;
#include "neverd/loader/Raw/RawLoader.def"
  return {};
}

std::optional<BinaryFormat> parseRawPlatform(llvm::StringRef Name) {
#define NEVERD_RAW_PLATFORM(Spelling, Format, Text)                            \
  if (Name == Spelling)                                                        \
    return BinaryFormat::Format;
#include "neverd/loader/Raw/RawLoader.def"
  return std::nullopt;
}

llvm::StringRef getRawPlatformName(BinaryFormat Format) {
#define NEVERD_RAW_PLATFORM(Spelling, F, Text)                                 \
  if (Format == BinaryFormat::F)                                               \
    return Spelling;
#include "neverd/loader/Raw/RawLoader.def"
  return {};
}

llvm::StringRef getRawPlatformText(BinaryFormat Format) {
#define NEVERD_RAW_PLATFORM(Spelling, F, Text)                                 \
  if (Format == BinaryFormat::F)                                               \
    return Text;
#include "neverd/loader/Raw/RawLoader.def"
  return {};
}

llvm::Error RawLoadOptions::validateProcessorOptions() const {
  if ((Vectors || !AdditionalEntries.empty()) && TheArch != Arch::M68K)
    return rawError("vectors and additional entries require a 68000 image");
  if (isLaterM68KMode(Mode) && TheArch != Arch::M68K)
    return rawError("68010 and 68020 modes require an M68K image");
  if (TheArch == Arch::M68K && (getRawProcessorName(TheArch, Mode).empty() ||
                                (Platform && *Platform != BinaryFormat::ELF)))
    return rawError("unsupported 68000 processor mode or platform");
  return llvm::Error::success();
}

static llvm::Expected<RawMapping>
resolveRawExtent(const RawLoadOptions &Options, uint64_t FileSize) {
  if (auto Error = Options.validateProcessorOptions())
    return std::move(Error);
  // The bytes the options name, all of them, at the address they name.
  if (Options.Offset >= FileSize)
    return rawError(llvm::formatv("file offset {0:x} is not before the end of "
                                  "the file ({1} bytes)",
                                  Options.Offset, FileSize));
  const uint64_t Available = FileSize - Options.Offset;
  if (Options.Size > Available)
    return rawError(llvm::formatv("{0} bytes from offset {1:x} pass the end of "
                                  "the file, which holds {2} there",
                                  Options.Size, Options.Offset, Available));
  const uint64_t Size = Options.Size ? Options.Size : Available;
  const bool Wide =
      Options.TheArch == Arch::X64 || Options.TheArch == Arch::AArch64;
  if (Options.Base + Size < Options.Base)
    return rawError("the bytes do not fit above the base address");
  // A 32-bit processor's addresses end at 4 GiB.
  if (!Wide && Options.Base + Size > (uint64_t(1) << 32))
    return rawError("the bytes do not fit below 4 GiB, where a 32-bit "
                    "processor's addresses end");
  const va_t Entry = Options.Entry.value_or(Options.Base);
  if (Entry < Options.Base || Entry - Options.Base >= Size)
    return rawError(
        llvm::formatv("entry {0:x} is outside the loaded bytes", Entry));
  if (Options.TheArch == Arch::M68K) {
    const auto Valid = [&](va_t Address) {
      return m68k::vectors::namesInstruction(Size, Options.Base, 0, Address);
    };
    if (!Valid(Entry) || !llvm::all_of(Options.AdditionalEntries, Valid))
      return rawError("68000 entry must point to an aligned instruction word");
  }
  return RawMapping{Size, Entry, Wide ? Bitness::Bits64 : Bitness::Bits32};
}

llvm::Expected<RawMapping> resolveRawMapping(const RawLoadOptions &Options,
                                             uint64_t FileSize) {
  if (Options.Vectors)
    return rawError("reading the 68000 reset vector requires the file bytes");
  return resolveRawExtent(Options, FileSize);
}

llvm::Expected<RawMapping> resolveRawMapping(const RawLoadOptions &Options,
                                             llvm::ArrayRef<uint8_t> File) {
  auto Mapping = resolveRawExtent(Options, File.size());
  if (!Mapping)
    return Mapping;
  const auto Bytes = File.slice(Options.Offset, Mapping->Size);
  if (Options.TheArch == Arch::ARM && Options.Mode == InstructionMode::ARM &&
      Options.Base == gba::kBase && gba::resetTarget(Bytes)) {
    const auto At = Mapping->Entry - Options.Base;
    if (At != 0 &&
        (At < gba::kHeaderBytes || At % branch::ArmInstructionBytes ||
         !rangeInBounds(At, branch::ArmInstructionBytes, Bytes.size())))
      return rawError(
          "Game Boy Advance entry does not name a complete ARM instruction");
    Mapping->Header = RawHeader::GameBoyAdvance;
  }
  if (Options.TheArch == Arch::ARM && Options.Mode == InstructionMode::ARM &&
      Options.Base == gba::kEWRAMBase) {
    const auto Entry = Options.Entry.value_or(Options.Base + gba::kHeaderBytes);
    if (const auto Boot = gba::readMultiboot(Bytes, Entry - Options.Base)) {
      if (!Boot->Diagnostic.empty())
        return rawError(Boot->Diagnostic);
      Mapping->Header = RawHeader::GameBoyAdvanceMultiboot;
      Mapping->CodeOffset = Boot->CodeOffset;
      Mapping->Entry = Entry;
    }
  }
  if (Options.TheArch != Arch::M68K)
    return Mapping;
  const auto ROM = Options.Base || Options.Mode != InstructionMode::Default
                       ? std::nullopt
                       : mega_drive::readHeader(Bytes);
  if (ROM) {
    if (!ROM->Diagnostic.empty())
      return rawError(ROM->Diagnostic);
    Mapping->Header = RawHeader::MegaDrive;
    Mapping->CodeOffset = mega_drive::kProgram;
    Mapping->Entry = Options.Entry.value_or(ROM->Entry);
  } else if (Options.Vectors) {
    Mapping->Header = RawHeader::M68KVectors;
    Mapping->CodeOffset = m68k::vectors::kTableSize;
    const auto Reset =
        m68k::vectors::readReset(Bytes, Options.Base, Mapping->CodeOffset);
    if (!Reset)
      return rawError("invalid 68000 reset vectors");
    Mapping->Entry = Options.Entry.value_or(*Reset);
  }
  const auto InData = [&](va_t Address) {
    return Address - Options.Base < Mapping->CodeOffset;
  };
  if (InData(Mapping->Entry) || llvm::any_of(Options.AdditionalEntries, InData))
    return rawError(ROM ? "Mega Drive entry overlaps the vectors or ROM header"
                        : "68000 entry overlaps the vector table");
  return Mapping;
}

std::unique_ptr<RawLoader> RawLoader::detect(llvm::ArrayRef<uint8_t> Bytes) {
  RawLoadOptions Options;
  if (linux_arm64::flatBootEntry(Bytes)) {
    Options.TheArch = Arch::AArch64;
    Options.Platform = BinaryFormat::ELF;
    return std::make_unique<RawLoader>(std::move(Options));
  }
  if (gba::resetTarget(Bytes)) {
    Options.TheArch = Arch::ARM;
    Options.Mode = InstructionMode::ARM;
    Options.Base = gba::kBase;
    Options.ProcessorDetected = true;
    Options.ProcessorEvidence = kGBAEvidence.str();
    return std::make_unique<RawLoader>(std::move(Options));
  }
  if (mega_drive::readHeader(Bytes)) {
    // loadBuffer validates the selected bytes and reads the reset PC.
    // The cartridge declares no operating system or C calling convention.
    Options.TheArch = Arch::M68K;
    Options.ProcessorDetected = true;
    Options.ProcessorEvidence = kMegaDriveEvidence.str();
    return std::make_unique<RawLoader>(std::move(Options));
  }
  // A Cortex-M part runs only Thumb code, under the AAPCS, from the Reset
  // handler its vector table names.
  const auto Placement = placeCortexMImage(Bytes);
  if (!Placement)
    return nullptr;
  Options.TheArch = Arch::ARM;
  Options.Mode = InstructionMode::Thumb;
  Options.ProcessorDetected = true;
  Options.ProcessorEvidence = kCortexMEvidence.str();
  Options.Base = Placement->Base;
  Options.Entry = Placement->Entry;
  Options.Platform = BinaryFormat::ELF;
  Options.PlatformDetected = true;
  Options.PlatformEvidence = kCortexMEvidence.str();
  return std::make_unique<RawLoader>(std::move(Options));
}

llvm::Expected<BinaryImage> RawLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
RawLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  if (getRawProcessorName(Options.TheArch, Options.Mode).empty())
    return rawError("no processor to read the file as");
  BinaryImage Img;
  initializeImage(Buffer, Img, BinaryFormat::Raw, true, Progress);
  auto Mapping = resolveRawMapping(Options, llvm::ArrayRef<uint8_t>(Img.Raw));
  if (!Mapping)
    return Mapping.takeError();
  const auto Size = Mapping->Size;
  const auto Entry = Mapping->Entry;
  Img.Arch = Options.TheArch;
  Img.Mode = Options.Mode;
  Img.Bits = Mapping->Bits;
  Img.Base = Options.Base;
  // Unknown until detection reads the platform from the code.
  Img.ConventionFormat = Options.Platform.value_or(BinaryFormat::Unknown);
  Img.IsRelocatable = false;

  const llvm::ArrayRef<uint8_t> Bytes(Img.Raw.data() + Options.Offset, Size);
  Img.Entry = Entry;
  Img.ARMGameBoyAdvance = Mapping->Header == RawHeader::GameBoyAdvance ||
                          Mapping->Header == RawHeader::GameBoyAdvanceMultiboot;
  const auto map = [&](llvm::StringRef Name, uint64_t At, uint64_t Length,
                       uint64_t FileSize, SegmentFlags Flags) {
    auto &Seg = Img.Segments.emplace_back();
    auto &Sec = Img.Sections.emplace_back();
    Seg.Name = Sec.Name = Sec.SegmentName = Name.str();
    Seg.VA = Sec.VA = Options.Base + At;
    Seg.Size = Sec.Size = Length;
    Seg.FileOff = Sec.FileOff = Options.Offset + At;
    Seg.FileSz = Sec.FileSz = FileSize;
    Seg.Flags = Sec.Flags = Flags;
    const auto File = Bytes.slice(At, Seg.FileSz);
    copyImageBytes(File, Seg.Data, Progress);
    copyImageBytes(File, Sec.Data, Progress);
    if (Length > Seg.FileSz && Length <= limits::kMaxSegmentZeroFill)
      Seg.Data.resize(Length, 0);
  };
  const bool Kernel =
      Img.Arch == Arch::AArch64 && linux_arm64::hasImageHeader(Bytes);
  const auto Symbols =
      Kernel ? linux_arm64::readKallsyms(Bytes, Img.Base) : std::nullopt;
  const bool Whole = Kernel && Size == Img.Raw.size();
  const auto RX = SegmentFlags::Readable | SegmentFlags::Executable;
  const auto RW = SegmentFlags::Readable | SegmentFlags::Writable;
  const auto Layout = Whole ? bootSections(Img) : std::nullopt;
  if (Mapping->Header == RawHeader::GameBoyAdvance) {
    // The first word executes. The rest of the header cannot be code.
    for (const auto &Region : gba::regions(Size))
      map(Region.Name, Region.Offset, Region.Size, Region.Size,
          Region.Executable ? RX : SegmentFlags::Readable);
  } else if (Mapping->Header == RawHeader::GameBoyAdvanceMultiboot) {
    // The BIOS writes boot parameters here. Program bytes also reside
    // in writable memory, so a literal is not an immutable ROM value.
    for (const auto &Region : gba::multibootRegions(Size, Mapping->CodeOffset))
      map(Region.Name, Region.Offset, Region.Size, Region.Size,
          Region.Executable ? RW | SegmentFlags::Executable : RW);
  } else if (Mapping->Header != RawHeader::None) {
    const bool ROM = Mapping->Header == RawHeader::MegaDrive;
    const auto Program = Mapping->CodeOffset;
    map(ROM ? kMegaDriveHeaderName : kM68KVectorTableName, 0, Program, Program,
        SegmentFlags::Readable);
    map(ROM ? kMegaDriveROMName : kSegmentName, Program, Size - Program,
        Size - Program, RX);
  } else if (Layout) {
    // The first words execute in the non-EFI boot path. Keep extra raw
    // bytes after image_size addressable, but not part of executable text.
    map("<Image header>", 0, Layout->Text.VirtualAddress,
        Layout->Text.VirtualAddress, RX);
    uint64_t End = Layout->Text.VirtualAddress;
    for (const auto *S : {&Layout->Text, &Layout->Data}) {
      if (!S->VirtualSize)
        continue;
      map(readCOFFName(S->Name), S->VirtualAddress, S->VirtualSize,
          S->SizeOfRawData, coffFlagsToNd(S->Characteristics));
      End += S->VirtualSize;
    }
    if (Layout->FileEnd > End) {
      const auto Tail = Layout->FileEnd - End;
      map("<Image tail>", End, Tail, Tail, SegmentFlags::Readable);
    }
  } else if (Whole && Symbols && Symbols->Regions &&
             Symbols->Regions->hasCodeAt(Entry - Img.Base)) {
    const auto &[Rodata, Init, Data, InitData] = *Symbols->Regions;
    const auto region = [&](llvm::StringRef Name, uint64_t Begin, uint64_t End,
                            SegmentFlags Flags) {
      map(Name, Begin, End - Begin, End - Begin, Flags);
    };
    region(".text", 0, Rodata, RX);
    region(".rodata", Rodata, Init, SegmentFlags::Readable);
    if (InitData) {
      region(".init.text", Init, *InitData, RX);
      region(".init.data", *InitData, Data, RW);
    } else {
      region(".init", Init, Data, RX | SegmentFlags::Writable);
    }
    region(".data", Data, Size, RW);
  } else {
    map(kSegmentName, 0, Size, Size, RX);
  }
  // A valid vector names one function even if several exceptions share it.
  std::map<va_t, unsigned> Handlers;
  const bool CortexM = Img.Arch == Arch::ARM &&
                       Img.Mode == InstructionMode::Thumb &&
                       isCortexMVectorTable(Bytes);
  if (CortexM) {
    Img.ARMRequiredMode = InstructionMode::Thumb;
    Img.ARMMicrocontrollerProfile = true;
    for (const CortexMVector &Vector : readCortexMVectors(Bytes, Img.Base))
      Handlers.try_emplace(Vector.Handler, Vector.Exception);
    if (Options.ProcessorDetected)
      if (const auto Placement = placeCortexMImage(Bytes);
          Placement && !Placement->Confirmed && Placement->Base == Img.Base)
        Img.addLoadDiagnostic(
            kCortexMPlacementCode.str(),
            llvm::formatv(kCortexMPlacementText.data(), Img.Base).str());
  }
  if (Mapping->Header == RawHeader::MegaDrive ||
      Mapping->Header == RawHeader::M68KVectors)
    Handlers = m68k::vectors::readHandlers(Bytes, Img.Base, Mapping->CodeOffset,
                                           Img.Mode);
  const auto HandlerName = [&](unsigned Vector) {
    if (CortexM)
      return cortexMHandlerName(Vector);
    if (Vector == m68k::vectors::kResetVector / sizeof(uint32_t))
      return kM68KResetName.str();
    return llvm::formatv(kM68KHandlerName.data(), Vector).str();
  };
  const auto EntryHandler = Handlers.find(Entry);
  Img.addSymbol(EntryHandler != Handlers.end()
                    ? HandlerName(EntryHandler->second)
                    : kEntryName.str(),
                Entry, 0, /*IsFunc=*/true);
  for (const auto &[Handler, Exception] : Handlers)
    if (Handler != Entry)
      Img.addSymbol(HandlerName(Exception), Handler, 0,
                    /*IsFunc=*/true);
  std::set<va_t> Extra;
  for (const auto Address : Options.AdditionalEntries)
    if (Address != Entry && !Handlers.count(Address) &&
        Extra.insert(Address).second)
      Img.addSymbol(llvm::formatv(kM68KExtraEntryName.data(), Address).str(),
                    Address, 0, /*IsFunc=*/true);
  // Code whose address the image keeps starts a function only if discovery
  // decodes one there.
  if (CortexM)
    for (const va_t Target : readCortexMCodePointers(Bytes, Img.Base))
      if (Target != Entry && !Handlers.count(Target)) {
        auto Candidate = Symbol::makeFunc(Target);
        Candidate.IsBoundaryGuess = true;
        Img.Symbols.push_back(std::move(Candidate));
      }
  if (Img.ARMGameBoyAdvance) {
    // Only a cartridge executes the first word in the file.
    Img.ARMCodeModeEntries.emplace(Img.Base + Mapping->CodeOffset,
                                   InstructionMode::ARM);
    Img.ARMCodeModeEntries.emplace(Img.Entry, InstructionMode::ARM);
    if (llvm::Error E = discoverARMReachableModes(Img))
      return std::move(E);
  }
  if (Symbols)
    linux_arm64::populateKernelMetadata(Img, Bytes, &*Symbols);
  runPostLoadDiscovery(
      Img,
      "binary: loaded " +
          llvm::sys::path::filename(Buffer.getBufferIdentifier()).str(),
      Progress);
  return Img;
}

} // namespace neverd
