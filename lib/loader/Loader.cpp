//===- Loader.cpp - Binary format auto-detection and factory -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the Loader factory methods that auto-detect binary format
/// from file content and instantiate the appropriate format-specific
/// loader.  Follows the LLVM ObjectFile::createObjectFile pattern.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/Loader.h"

#include "AArch64LinuxKallsyms.h"

#include "neverd/evm/bytecode/EVMBytecode.h"
#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/Archive/StaticLibraryLoader.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/ESP/ESPAppImage.h"
#include "neverd/loader/ESP/ESPImageLoader.h"
#include "neverd/loader/EVM/EVMLoader.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/MachO/DyldSharedCache.h"
#include "neverd/loader/MachO/MachOLoader.h"
#include "neverd/loader/NE/NEModule.h"
#include "neverd/loader/ObjectFileUtils.h"
#include "neverd/loader/PSX/PSXDisc.h"
#include "neverd/loader/PSX/PSXExecutable.h"
#include "neverd/loader/PSX/PSXLoader.h"
#include "neverd/loader/RPX/RPXLoader.h"
#include "neverd/loader/RPX/RPXModule.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/loader/Vita/VitaLoader.h"
#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/XBE/XBELoader.h"
#include "neverd/loader/XBE/XBEModule.h"
#include "neverd/loader/XBE/XboxDisc.h"
#include "neverd/support/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <climits>
#include <system_error>

namespace neverd {

llvm::Expected<BinaryImage>
Loader::loadWithProgress(const std::filesystem::path &Path,
                         const LoadProgress &Control) {
  llvm::SaveAndRestore<LoadProgress> Scope(Progress, Control);
  try {
    Progress.check();
    auto Image = load(Path);
    if (!Image)
      return Image.takeError();
    Progress.check();
    return Image;
  } catch (const LoadCancelled &) {
    return llvm::make_error<llvm::StringError>(
        LoadCancelled::Message,
        std::make_error_code(std::errc::operation_canceled));
  }
}

llvm::Expected<BinaryImage>
Loader::loadBufferWithProgress(llvm::MemoryBufferRef Buffer,
                               const LoadProgress &Control) {
  llvm::SaveAndRestore<LoadProgress> Scope(Progress, Control);
  try {
    Progress.check();
    auto Image = loadBuffer(Buffer);
    if (!Image)
      return Image.takeError();
    Progress.check();
    return Image;
  } catch (const LoadCancelled &) {
    return llvm::make_error<llvm::StringError>(
        LoadCancelled::Message,
        std::make_error_code(std::errc::operation_canceled));
  }
}

llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
Loader::readFileBuffer(const std::filesystem::path &Path, BinaryFormat Fmt,
                       const LoadProgress &Control) {
  const auto Name = pathToUTF8(Path);
  Control.report("read", 0, 1, Name.c_str());
  // Binary parsers consume bounded bytes. Requiring a trailing NUL would
  // force a whole-file copy for page-aligned inputs instead of mapping them.
  auto Buffer = llvm::MemoryBuffer::getFile(Name, /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return llvm::make_error<llvm::StringError>(std::string(getFormatTag(Fmt)) +
                                                   ": cannot open " + Name,
                                               llvm::inconvertibleErrorCode());
  Control.report("read", 1, 1, Name.c_str());
  return std::move(*Buffer);
}

void Loader::copyImageBytes(llvm::ArrayRef<uint8_t> Bytes,
                            std::vector<uint8_t> &Destination,
                            const LoadProgress &Control) {
  Control.report("copy", 0, Bytes.size());
  if (!Control) {
    Destination.assign(Bytes.begin(), Bytes.end());
    return;
  }
  Destination.clear();
  Destination.reserve(Bytes.size());
  for (size_t Done = 0; Done < Bytes.size();) {
    Control.check();
    const size_t Count = std::min(limits::support::kLoadByteCheckpointBytes,
                                  Bytes.size() - Done);
    Destination.insert(Destination.end(), Bytes.begin() + Done,
                       Bytes.begin() + Done + Count);
    Done += Count;
    Control.report("copy", Done, Bytes.size());
  }
}

void Loader::initializeImage(llvm::MemoryBufferRef Buffer, BinaryImage &Img,
                             BinaryFormat Fmt, bool CopyRaw,
                             const LoadProgress &Control) const {
  Img.Format = Fmt;
  const llvm::ArrayRef<uint8_t> Bytes(
      reinterpret_cast<const uint8_t *>(Buffer.getBufferStart()),
      Buffer.getBufferSize());
  if (DigestsInput)
    Img.InputFileSHA256 = sha256(Bytes, Control);
  if (CopyRaw)
    copyImageBytes(Bytes, Img.Raw, Control);
}

llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>>
Loader::readFileInto(const std::filesystem::path &Path, BinaryImage &Img,
                     BinaryFormat Fmt, bool CopyRaw,
                     const LoadProgress &Control) const {
  auto Buffer = readFileBuffer(Path, Fmt, Control);
  if (!Buffer)
    return Buffer.takeError();
  initializeImage((*Buffer)->getMemBufferRef(), Img, Fmt, CopyRaw, Control);
  return std::move(*Buffer);
}

llvm::StringRef getLoadRowLoader(LoadRow Row) {
  switch (Row) {
#define NEVERD_LOAD_ROW(Id, Loader, Text)                                      \
  case LoadRow::Id:                                                            \
    return Loader;
#include "neverd/loader/LoadRows.def"
  }
  llvm_unreachable("unknown load row");
}

llvm::StringRef getLoadRowText(LoadRow Row) {
  switch (Row) {
#define NEVERD_LOAD_ROW(Id, Loader, Text)                                      \
  case LoadRow::Id:                                                            \
    return Text;
#include "neverd/loader/LoadRows.def"
  }
  llvm_unreachable("unknown load row");
}

llvm::StringRef getLoadReasonText(LoadReason Reason) {
  switch (Reason) {
#define NEVERD_LOAD_REASON(Id, Text)                                           \
  case LoadReason::Id:                                                         \
    return Text;
#include "neverd/loader/LoadRows.def"
  }
  llvm_unreachable("unknown load reason");
}

std::vector<LoadCandidate> identifyFile(const std::filesystem::path &Path) {
  std::vector<LoadCandidate> Rows;
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Path), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  // Whether no header names the file's format.
  bool Headerless = false;
  bool SharedCache = false;
  bool BootImage = false;
  // An NE header states 16-bit x86 code, which no other mode's reading of
  // the bytes describes.
  bool SixteenBit = false;
  if (Buffer) {
    // The loaders Loader::create picks for the file, in its order.
    const llvm::MemoryBufferRef Ref = (*Buffer)->getMemBufferRef();
    SharedCache = macho_loader::DyldSharedCache::hasMagic(Ref.getBuffer());
    if (SharedCache) {
      LoadCandidate Row;
      Row.Row = LoadRow::DyldCache;
      Row.Format = BinaryFormat::MachO;
      Row.TheArch = Arch::AArch64;
      Row.Bits = sizeof(uint64_t) * CHAR_BIT;
      Row.Description = getLoadRowText(Row.Row).str();
      Row.Reason = macho_loader::cache_load::kSelectionRequired;
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               LinuxBootLoader::recognizes(Bytes)) {
      Rows.push_back(LinuxBootLoader::identify(Bytes));
    } else if (linux_arm64::flatBootEntry(
                   llvm::arrayRefFromStringRef(Ref.getBuffer()))) {
      BootImage = true;
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               ne::hasNEHeader(Bytes)) {
      // Its header names its format, which no loader of NeverD lifts: the
      // bytes of its 16-bit code would read as some other mode's.
      SixteenBit = true;
      LoadCandidate Row;
      Row.Row = LoadRow::NE;
      Row.TheArch = Arch::X86;
      Row.Bits = 16;
      Row.First = true;
      // The header names the system; identifying the file reads the rest
      // of the module no further.
      auto System = ne::readTargetSystem(Bytes);
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::NE).data(),
                        System ? ne::targetSystemName(*System)
                               : llvm::StringRef("an unknown system"))
              .str();
      Row.Reason =
          System
              ? getLoadReasonText(LoadReason::SixteenBit).str()
              : llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                              llvm::toString(System.takeError()))
                    .str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               xbe::hasXBEHeader(Bytes)) {
      // Its header names its format and its processor; the title its
      // certificate names says which program it is.
      LoadCandidate Row;
      Row.Row = LoadRow::XBE;
      Row.Format = BinaryFormat::Raw;
      Row.TheArch = Arch::X86;
      Row.Bits = 32;
      Row.First = true;
      llvm::Expected<xbe::Module> Module = xbe::readXBE(Bytes);
      Row.Loadable = static_cast<bool>(Module);
      Row.Description = llvm::formatv(getLoadRowText(LoadRow::XBE).data(),
                                      Module && !Module->TitleName.empty()
                                          ? (" of " + Module->TitleName).c_str()
                                          : "")
                            .str();
      if (!Module)
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Module.takeError()))
                .str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               xbe::hasXboxDisc(Bytes)) {
      // The game partition's volume holds the game the console starts, an
      // XBE image, which its own row reads.
      LoadCandidate Row;
      Row.Row = LoadRow::XboxDisc;
      Row.Format = BinaryFormat::Raw;
      Row.TheArch = Arch::X86;
      Row.Bits = 32;
      Row.First = true;
      std::string Game;
      llvm::Expected<xbe::XboxDisc> Disc = xbe::readXboxDisc(Bytes);
      llvm::Expected<xbe::Module> Module =
          Disc ? xbe::readXBE(Disc->Game) : Disc.takeError();
      Row.Loadable = static_cast<bool>(Module);
      if (Module)
        Game = llvm::formatv(getLoadRowText(LoadRow::XBE).data(),
                             Module->TitleName.empty()
                                 ? std::string()
                                 : " of " + Module->TitleName)
                   .str();
      else
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Module.takeError()))
                .str();
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::XboxDisc).data(), Game).str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               psx::hasPlayStationDisc(Bytes)) {
      // The volume's system names the console; the boot file its
      // SYSTEM.CNF names is the program, a PS-X EXE on a PlayStation disc
      // and an ELF file on a PlayStation 2 disc, which its own row reads.
      LoadCandidate Row;
      Row.Row = LoadRow::PlayStationDisc;
      Row.Format = BinaryFormat::Raw;
      Row.Bits = 32;
      Row.First = true;
      llvm::Expected<psx::DiscBoot> Boot = psx::readDiscBoot(Bytes);
      std::string Program, Volume;
      unsigned Console = 1;
      if (Boot) {
        Console = Boot->Console;
        Volume = Boot->Volume;
        std::vector<LoadCandidate> Inner;
        const std::string Name = Ref.getBufferIdentifier().str();
        const llvm::MemoryBufferRef File(llvm::toStringRef(Boot->Bytes), Name);
        if (psx::hasPSXHeader(Boot->Bytes)) {
          LoadCandidate Executable;
          Executable.TheArch = Arch::MIPS32EL;
          Executable.Bits = 32;
          llvm::Expected<psx::Executable> Exe = psx::readPSX(Boot->Bytes);
          Executable.Loadable = static_cast<bool>(Exe);
          Executable.Description =
              llvm::formatv(getLoadRowText(LoadRow::PSX).data(), "").str();
          if (!Exe)
            Executable.Reason =
                llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                              llvm::toString(Exe.takeError()))
                    .str();
          Inner.push_back(std::move(Executable));
        } else if (magicToFormat(llvm::identify_magic(File.getBuffer())) ==
                   BinaryFormat::ELF) {
          ELFLoader::identify(File, Inner);
        }
        if (!Inner.empty()) {
          Row.TheArch = Inner.front().TheArch;
          Row.Bits = Inner.front().Bits;
          Row.Loadable = Inner.front().Loadable;
          Row.Reason = Inner.front().Reason;
          Program = Boot->Path + ", " + Inner.front().Description;
        } else {
          Row.Reason =
              llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                            "the boot file " + Boot->Path +
                                " is no executable NeverD reads")
                  .str();
          Program = Boot->Path;
        }
      } else {
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Boot.takeError()))
                .str();
      }
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::PlayStationDisc).data(),
                        Console == 2 ? " 2" : "", Volume, Program)
              .str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               psx::hasPSXHeader(Bytes)) {
      // Its header names its format, which holds code of one processor;
      // the text after its fields says which region it is for.
      LoadCandidate Row;
      Row.Row = LoadRow::PSX;
      Row.Format = BinaryFormat::Raw;
      Row.TheArch = Arch::MIPS32EL;
      Row.Bits = 32;
      Row.First = true;
      llvm::Expected<psx::Executable> Exe = psx::readPSX(Bytes);
      Row.Loadable = static_cast<bool>(Exe);
      Row.Description = llvm::formatv(getLoadRowText(LoadRow::PSX).data(),
                                      Exe && !Exe->Marker.empty()
                                          ? (": " + Exe->Marker).c_str()
                                          : "")
                            .str();
      if (!Exe)
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Exe.takeError()))
                .str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               rpx::hasRPXHeader(Bytes)) {
      // An ELF file of the console's own ABI and type; its own record says
      // whether it is a program or a library.
      LoadCandidate Row;
      Row.Row = LoadRow::RPX;
      Row.Format = BinaryFormat::Raw;
      Row.TheArch = Arch::PPC32;
      Row.Bits = 32;
      Row.BigEndian = true;
      Row.First = true;
      llvm::Expected<rpx::Information> Info = rpx::readRPXInformation(Bytes);
      Row.Loadable = static_cast<bool>(Info);
      const char *Kind = "module", *Name = "RPX, RPL";
      if (Info) {
        Kind = Info->IsProgram ? "program" : "library";
        Name = Info->IsProgram ? "RPX" : "RPL";
      } else {
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(Info.takeError()))
                .str();
      }
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::RPX).data(), Kind, Name).str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               vita::hasVitaHeader(Bytes)) {
      // An ELF file of the console's own types, or a signed file around one.
      // Its headers are in plain where the rest of it is encrypted.
      LoadCandidate Row;
      Row.Row = LoadRow::Vita;
      Row.Format = BinaryFormat::Raw;
      Row.TheArch = Arch::ARM;
      Row.Bits = 32;
      Row.First = true;
      llvm::Expected<vita::Headers> File = vita::readVitaHeaders(Bytes);
      const LoadReason Kind =
          File ? LoadReason::Unreadable : LoadReason::Malformed;
      const std::optional<std::string> Reason =
          File ? vita::unreadableReason(*File)
               : llvm::toString(File.takeError());
      Row.Loadable = !Reason;
      if (Reason)
        Row.Reason =
            llvm::formatv(getLoadReasonText(Kind).data(), *Reason).str();
      const bool IsPlain = Bytes.front() == llvm::ELF::ElfMagic[0];
      Row.Description = llvm::formatv(getLoadRowText(LoadRow::Vita).data(),
                                      IsPlain ? "ELF" : "SELF")
                            .str();
      Rows.push_back(std::move(Row));
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               img4::isImg4(Bytes)) {
      // An Image4 container's payload, decoded: a row for each row its own
      // loader gives it, as each image of a kernel collection's file set.
      LoadCandidate Row;
      Row.Row = LoadRow::Img4;
      Row.Format = BinaryFormat::Raw;
      Row.First = true;
      std::string Type = "IM4M or IM4R", Inner = "no payload";
      std::vector<LoadCandidate> Payload;
      llvm::Expected<img4::Container> C = img4::read(Bytes);
      if (!C) {
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          llvm::toString(C.takeError()))
                .str();
      } else if (C->Image) {
        Type = C->Image->Type;
        llvm::Expected<std::vector<uint8_t>> Decoded =
            img4::decode(*C->Image, limits::loader::kMaxImg4PayloadBytes);
        if (!Decoded) {
          Inner = "a payload NeverD does not decode";
          Row.Reason =
              llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                            llvm::toString(Decoded.takeError()))
                  .str();
        } else if (const llvm::MemoryBufferRef File(llvm::toStringRef(*Decoded),
                                                    Ref.getBufferIdentifier());
                   magicToFormat(llvm::identify_magic(File.getBuffer())) ==
                   BinaryFormat::MachO) {
          MachOLoader::identify(File, Payload);
        } else {
          Inner = "no Mach-O image";
          Row.Reason =
              llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                            "the " + Type +
                                " payload is no Mach-O image; the object "
                                "inspector extracts it")
                  .str();
        }
      } else {
        Row.Reason =
            llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                          "the container holds no payload")
                .str();
      }
      if (Payload.empty()) {
        Row.Description =
            llvm::formatv(getLoadRowText(LoadRow::Img4).data(), Type, Inner)
                .str();
        Rows.push_back(std::move(Row));
      }
      for (LoadCandidate &Inside : Payload) {
        LoadCandidate Each = Row;
        Each.TheArch = Inside.TheArch;
        Each.Bits = Inside.Bits;
        Each.BigEndian = Inside.BigEndian;
        Each.Loadable = Inside.Loadable;
        Each.Reason = Inside.Reason;
        Each.ArchiveMember = Inside.ArchiveMember;
        Each.First = &Inside == &Payload.front();
        Each.Description = llvm::formatv(getLoadRowText(LoadRow::Img4).data(),
                                         Type, Inside.Description)
                               .str();
        Rows.push_back(std::move(Each));
      }
    } else if (const auto Bytes = llvm::arrayRefFromStringRef(Ref.getBuffer());
               esp::isAppImage(Bytes)) {
      // Its header names the chip, whose cores run Xtensa or RISC-V code;
      // the app's description says which program it is. Only an image whose
      // segments, checksum and digest all hold reads as one, as an x86 jump
      // at the start of a raw file can look like its header.
      const esp::AppImage App = llvm::cantFail(esp::readAppImage(Bytes));
      LoadCandidate Row;
      Row.Row = LoadRow::ESP;
      Row.Format = BinaryFormat::Raw;
      Row.TheArch = esp::coresOf(App.Chip) == esp::Cores::Xtensa
                        ? Arch::XTENSA
                        : Arch::RISCV32;
      Row.Bits = 32;
      Row.First = true;
      Row.Loadable = true;
      std::string Program;
      if (!App.Project.empty())
        Program =
            ": " + App.Project + (App.Version.empty() ? "" : " " + App.Version);
      Row.Description = llvm::formatv(getLoadRowText(LoadRow::ESP).data(),
                                      esp::chipName(App.Chip), Program)
                            .str();
      Rows.push_back(std::move(Row));
    } else if (archive::hasArchiveMagic(Ref.getBuffer())) {
      // A static library: a row for each member, which its own format's
      // loader reads.
      archive::StaticLibraryLoader::identify(Ref, Rows);
    } else
      switch (magicToFormat(llvm::identify_magic(Ref.getBuffer()))) {
      case BinaryFormat::ELF:
        ELFLoader::identify(Ref, Rows);
        break;
      case BinaryFormat::COFF:
        COFFLoader::identify(Ref, Rows);
        break;
      case BinaryFormat::MachO:
        MachOLoader::identify(Ref, Rows);
        break;
      case BinaryFormat::EVM:
      case BinaryFormat::Unknown:
      case BinaryFormat::Raw:
        Headerless = true;
        // Binary data under a name other tools share reads as bytecode only
        // when the user chooses so.
        switch (evm::matchEVMInput(Path)) {
        case evm::EVMInputMatch::Bytecode:
          EVMLoader::identify(Rows, /*ByName=*/false);
          break;
        case evm::EVMInputMatch::Name:
          EVMLoader::identify(Rows, /*ByName=*/true);
          break;
        case evm::EVMInputMatch::None:
          break;
        }
        break;
      }
  }
  std::stable_partition(Rows.begin(), Rows.end(),
                        [](const LoadCandidate &Row) { return Row.First; });
  // Any file can be read as a binary file of the processor the user names.
  LoadCandidate Binary;
  Binary.Row = LoadRow::Binary;
  Binary.Format = BinaryFormat::Raw;
  Binary.Description = getLoadRowText(LoadRow::Binary).str();
  Binary.Loadable = true;
  if (BootImage) {
    Binary.TheArch = Arch::AArch64;
    Binary.Bits = 64;
  }
  // When no header names a processor NeverD reads, only the bytes can.
  if (Buffer && !SharedCache && !SixteenBit &&
      (Headerless || llvm::none_of(Rows, [](const LoadCandidate &Row) {
         return Row.Loadable;
       })))
    Binary.ISA =
        identifyISA(llvm::arrayRefFromStringRef((*Buffer)->getBuffer()));
  Rows.push_back(std::move(Binary));
  return Rows;
}

llvm::Expected<BinaryImage> Loader::loadBuffer(llvm::MemoryBufferRef) {
  return llvm::make_error<llvm::StringError>(
      "buffer loading is unavailable for this format",
      llvm::inconvertibleErrorCode());
}

std::unique_ptr<Loader> Loader::create(BinaryFormat Format) {
  switch (Format) {
  case BinaryFormat::ELF:
    return std::make_unique<ELFLoader>();
  case BinaryFormat::COFF:
    return std::make_unique<COFFLoader>();
  case BinaryFormat::MachO:
    return std::make_unique<MachOLoader>();
  case BinaryFormat::EVM:
    return std::make_unique<EVMLoader>();
  case BinaryFormat::Raw:
    // A binary file's loader needs the processor and placement the user
    // chose; loadBinary makes it from them.
    return nullptr;
  default:
    return nullptr;
  }
}

std::unique_ptr<Loader> Loader::create(const std::filesystem::path &Path) {
  const BinaryFormat Fmt = detectFormat(Path);
  // A module of the Wii U or the PlayStation Vita starts as an ELF file does.
  // Only its header is read here, and any other ELF file goes to the loader
  // it always did.
  if (Fmt == BinaryFormat::ELF) {
    auto Header = llvm::MemoryBuffer::getFileSlice(
        pathToUTF8(Path), sizeof(llvm::ELF::Elf32_Ehdr), /*Offset=*/0);
    if (Header) {
      const auto Bytes = llvm::arrayRefFromStringRef((*Header)->getBuffer());
      if (rpx::hasRPXHeader(Bytes))
        return std::make_unique<RPXLoader>();
      if (vita::hasVitaHeader(Bytes))
        return std::make_unique<VitaLoader>();
    }
  }
  if (Fmt != BinaryFormat::Unknown && Fmt != BinaryFormat::COFF)
    return create(Fmt);
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Path), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (Buffer) {
    const auto Bytes = (*Buffer)->getBuffer();
    if (LinuxBootLoader::recognizes(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<LinuxBootLoader>();
    // A header LLVM's readers do not know names an XBE image.
    if (xbe::hasXBEHeader(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<XBELoader>();
    if (psx::hasPSXHeader(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<PSXLoader>();
    if (psx::hasPlayStationDisc(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<psx::PSXDiscLoader>();
    if (xbe::hasXboxDisc(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<xbe::XboxDiscLoader>();
    if (vita::hasVitaHeader(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<VitaLoader>();
    if (esp::isAppImage(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<ESPImageLoader>();
    if (img4::isImg4(llvm::arrayRefFromStringRef(Bytes)))
      return std::make_unique<img4::Img4Loader>();
    if (archive::hasArchiveMagic(Bytes))
      return std::make_unique<archive::StaticLibraryLoader>();
    if (auto Boot = RawLoader::detect(llvm::arrayRefFromStringRef(Bytes)))
      return Boot;
    if (Fmt == BinaryFormat::Unknown &&
        macho_loader::DyldSharedCache::hasMagic(Bytes))
      return create(BinaryFormat::MachO);
  }
  if (Fmt == BinaryFormat::COFF)
    return create(Fmt);
  if (evm::matchEVMInput(Path) == evm::EVMInputMatch::Bytecode)
    return create(BinaryFormat::EVM);
  return nullptr;
}

std::string Loader::describeRefusal(const std::filesystem::path &Path) {
  if (auto Buffer = llvm::MemoryBuffer::getFile(
          pathToUTF8(Path), /*IsText=*/false, /*RequiresNullTerminator=*/false);
      Buffer &&
      ne::hasNEHeader(llvm::arrayRefFromStringRef((*Buffer)->getBuffer())))
    return pathToUTF8(Path) +
           ": a segmented (NE) module for 16-bit Windows or OS/2; NeverD "
           "lists its structure and its 16-bit x86 code (neverd ne --code) "
           "but does not lift that code";
  if (evm::matchEVMInput(Path) == evm::EVMInputMatch::Name)
    return pathToUTF8(Path) +
           ": only its name ties it to EVM bytecode, a name other tools give "
           "their files too; choose its loader: evm reads it as bytecode, "
           "binary as a processor's code";
  return "unknown binary format: " + pathToUTF8(Path);
}

} // namespace neverd
