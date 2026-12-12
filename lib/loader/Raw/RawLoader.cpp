//===- RawLoader.cpp - Binary files no header describes -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/Raw/RawLoader.h"

#include "../AArch64LinuxEFI.h"

#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImageFlags.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/object/PELayout.h"
#include "neverd/support/FilePath.h"

#include "llvm/Support/FormatVariadic.h"

#include <algorithm>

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
// application. Only use the EFI permissions when its two load regions
// describe exactly that flat layout. Neither the PE entry nor its preferred
// base replaces the caller's raw mapping.
std::optional<BootSections> bootSections(BinaryImage &Img) {
  const uint64_t Size = aarch64LinuxImageSize(Img.Raw);
  if (!Size || Size > InvalidVA - Img.Base || Img.Raw[0] != 'M' ||
      Img.Raw[1] != 'Z')
    return std::nullopt;
  const auto PE = locatePEHeaders(Img.Raw.data(), Img.Raw.size());
  const auto *Opt = getPE32PlusOptionalHeader(PE);
  if (!Opt || PE.PeOffset < 64 || PE.NumSections != 2 ||
      PE.FileHeader->Machine != llvm::COFF::IMAGE_FILE_MACHINE_ARM64 ||
      Opt->Subsystem != llvm::COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION ||
      getPESizeOfImage(PE) != Size)
    return std::nullopt;
  BootSections Layout;
  auto &[Text, Data, FileEnd] = Layout;
  const size_t HeadersEnd = PE.SectionTable - Img.Raw.data() +
                            PE.NumSections * sizeof(llvm::object::coff_section);
  if (!findPESection(PE, ".text", Text) ||
      Text.VirtualAddress != getPESizeOfHeaders(PE) ||
      Text.VirtualAddress < HeadersEnd || !Text.VirtualSize ||
      Text.PointerToRawData != Text.VirtualAddress ||
      Text.SizeOfRawData != Text.VirtualSize ||
      coffFlagsToNd(Text.Characteristics) !=
          (SegmentFlags::Readable | SegmentFlags::Executable))
    return std::nullopt;
  if (!findPESection(PE, ".data", Data) ||
      uint64_t(Text.VirtualAddress) + Text.VirtualSize != Data.VirtualAddress ||
      Data.PointerToRawData != Data.VirtualAddress || !Data.VirtualSize ||
      Data.SizeOfRawData > Data.VirtualSize ||
      uint64_t(Data.VirtualAddress) + Data.VirtualSize != Size ||
      uint64_t(Data.PointerToRawData) + Data.SizeOfRawData > Img.Raw.size() ||
      getPEAddressOfEntryPoint(PE) < Text.VirtualAddress ||
      getPEAddressOfEntryPoint(PE) >= Data.VirtualAddress ||
      Img.Entry - Img.Base >= Data.VirtualAddress ||
      coffFlagsToNd(Data.Characteristics) !=
          (SegmentFlags::Readable | SegmentFlags::Writable))
    return std::nullopt;
  // A certificate can occupy the same file offsets as virtual zero fill.
  // Never interpret file-only material as initialized kernel data.
  const uint64_t End = uint64_t(Data.PointerToRawData) + Data.SizeOfRawData;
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

llvm::Expected<RawMapping> resolveRawMapping(const RawLoadOptions &Options,
                                             uint64_t FileSize) {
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
  return RawMapping{Size, Entry, Wide ? Bitness::Bits64 : Bitness::Bits32};
}

llvm::Expected<BinaryImage> RawLoader::load(const std::filesystem::path &Path) {
  if (getRawProcessorName(Options.TheArch, Options.Mode).empty())
    return rawError("no processor to read the file as");
  BinaryImage Img;
  auto Buffer = readFileInto(Path, Img, BinaryFormat::Raw, true, Progress);
  if (!Buffer)
    return Buffer.takeError();
  auto Mapping = resolveRawMapping(Options, Img.Raw.size());
  if (!Mapping)
    return Mapping.takeError();
  const auto Size = Mapping->Size;
  const auto Entry = Mapping->Entry;
  Img.Arch = Options.TheArch;
  Img.Mode = Options.Mode;
  Img.Bits = Mapping->Bits;
  Img.Base = Options.Base;
  Img.Entry = Entry;
  // Unknown until detection reads the platform from the code.
  Img.ConventionFormat = Options.Platform.value_or(BinaryFormat::Unknown);
  Img.IsRelocatable = false;

  const llvm::ArrayRef<uint8_t> Bytes(Img.Raw.data() + Options.Offset, Size);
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
  const auto RX = SegmentFlags::Readable | SegmentFlags::Executable;
  const auto Layout = Img.Arch == Arch::AArch64 && Size == Img.Raw.size()
                          ? bootSections(Img)
                          : std::nullopt;
  if (Layout) {
    // The first words execute in the non-EFI boot path. Keep extra raw
    // bytes after image_size addressable, but not part of executable text.
    map("<Image header>", 0, Layout->Text.VirtualAddress,
        Layout->Text.VirtualAddress, RX);
    for (const auto &S : {Layout->Text, Layout->Data})
      map(readCOFFName(S.Name), S.VirtualAddress, S.VirtualSize,
          S.SizeOfRawData, coffFlagsToNd(S.Characteristics));
    const uint64_t End =
        uint64_t(Layout->Data.VirtualAddress) + Layout->Data.VirtualSize;
    if (Layout->FileEnd > End) {
      const auto Tail = Layout->FileEnd - End;
      map("<Image tail>", End, Tail, Tail, SegmentFlags::Readable);
    }
  } else {
    map(kSegmentName, 0, Size, Size, RX);
  }
  Img.addSymbol(kEntryName, Entry, 0, /*IsFunc=*/true);
  readAArch64LinuxKernelMetadata(Img, Bytes);
  runPostLoadDiscovery(Img, "binary: loaded " + pathToUTF8(Path.filename()),
                       Progress);
  return Img;
}

} // namespace neverd
