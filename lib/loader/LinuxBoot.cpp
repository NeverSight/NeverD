//===- LinuxBoot.cpp - Linux and Android boot image loading --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Locate the kernel only from its enclosing boot protocol, then reuse the
/// ordinary ELF, EFI or flat Image reader for all analysis.
//===----------------------------------------------------------------------===//

#include "neverd/loader/LinuxBoot.h"

#include "AArch64LinuxKallsyms.h"
#include "LinuxBootCompression.h"
#include "LinuxBootEFI.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/ImageProfile.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"

#include <bit>
#include <memory>

namespace neverd {
namespace {

using Bytes = llvm::ArrayRef<uint8_t>;
using linux_boot::Codec;

bool android(Bytes Input) {
  return llvm::toStringRef(Input).starts_with("ANDROID!");
}

bool bzImage(Bytes Input) {
  return Input.size() >= 0x206 &&
         readLE<uint16_t>(Input.data() + 0x1fe) == 0xaa55 &&
         readLE<uint32_t>(Input.data() + 0x202) == 0x53726448; // HdrS
}

// https://source.android.com/docs/core/architecture/bootloader/boot-image-header
// Versions 3 and 4 fix the page size and move header_size. Kernel size and
// the version word are common to all versions, including legacy v0.
llvm::Expected<Bytes> androidKernel(Bytes Input, LinuxKernelContainer &Info) {
  if (Input.size() < 44)
    return llvm::createStringError("Android boot: truncated header");
  const uint8_t *H = Input.data();
  const uint32_t Version = readLE<uint32_t>(H + 40);
  constexpr uint32_t HeaderSizes[] = {1632, 1648, 1660, 1580, 1584};
  if (Version >= std::size(HeaderSizes))
    return llvm::createStringError(
        "Android boot: unsupported header version %u", Version);
  const uint32_t Size = HeaderSizes[Version];
  const uint32_t Page = Version >= 3 ? 4096 : readLE<uint32_t>(H + 36);
  if (Input.size() < Size || !std::has_single_bit(Page) || Page < Size ||
      (Version && readLE<uint32_t>(H + (Version >= 3 ? 20 : 1644)) != Size))
    return llvm::createStringError("Android boot: invalid header or page size");
  const uint32_t Length = readLE<uint32_t>(H + 8);
  if (!Length)
    return llvm::createStringError("Android boot: no kernel in this image");
  if (!rangeInBounds(Page, Length, Input.size()))
    return llvm::createStringError("Android boot: truncated kernel");
  Info.AndroidHeaderVersion = Version;
  Info.PayloadOffset = Page;
  return Input.slice(Page, Length);
}

// https://docs.kernel.org/arch/x86/boot.html
// payload_offset is relative to the protected-mode code. syssize counts
// paragraphs, not bytes. Never scan a setup stub or an appended initrd.
llvm::Expected<Bytes> x86Kernel(Bytes Input, LinuxKernelContainer &Info) {
  if (Input.size() < 0x250)
    return llvm::createStringError("bzImage: truncated setup header");
  const uint8_t *H = Input.data();
  const auto Protocol = readLE<uint16_t>(H + 0x206);
  if (Protocol < 0x208 || !(H[0x211] & 1))
    return llvm::createStringError("bzImage: unsupported x86 boot protocol");
  const size_t Setup = (1 + (H[0x1f1] ? H[0x1f1] : 4)) * 512;
  const uint64_t Protected = uint64_t(readLE<uint32_t>(H + 0x1f4)) * 16;
  const uint32_t Offset = readLE<uint32_t>(H + 0x248);
  const uint32_t Length = readLE<uint32_t>(H + 0x24c);
  if (!Offset || !Length || !rangeInBounds(Setup, Protected, Input.size()) ||
      !rangeInBounds(Offset, Length, Protected))
    return llvm::createStringError("bzImage: invalid protected kernel range");
  Info.X86Protocol = Protocol;
  Info.PayloadOffset += Setup + Offset;
  return Input.slice(Setup + Offset, Length);
}

// Older Android boot images store one or more complete FDTs immediately
// after the compressed kernel. Only a decoder-supplied boundary is eligible.
// https://source.android.com/docs/core/architecture/bootloader/dtb-images
// https://devicetree-specification.readthedocs.io/en/stable/flattened-format.html
bool framedTree(Bytes Tree) {
  using llvm::support::endian::read32be;
  auto Get = [&](size_t At) { return read32be(Tree.data() + At); };
  const size_t Struct = Get(8), Strings = Get(12), Reserved = Get(16);
  const size_t Names = Get(32), Size = Get(36);
  if (Get(20) != 17 || Get(24) != 16 || Reserved < 40 || Reserved % 8 ||
      Struct % 4 || Size % 4 || !Size || Reserved >= Struct ||
      !rangeInBounds(Struct, Size, Strings) ||
      !rangeInBounds(Strings, Names, Tree.size()))
    return false;

  // Require the terminating zero address/size pair before the first token.
  size_t At = Reserved;
  for (unsigned I = 0;; ++I, At += 16) {
    if (I == 4096 || !rangeInBounds(At, 16, Struct))
      return false;
    if (!llvm::support::endian::read64be(Tree.data() + At) &&
        !llvm::support::endian::read64be(Tree.data() + At + 8))
      break;
  }

  const size_t End = Struct + Size;
  unsigned Depth = 0, Entries = 0, Tokens = 0;
  bool Root = false, Properties = false;
  At = Struct;
  while (At < End) {
    if (++Tokens > 3 * 262144)
      return false;
    const auto Token = Get(At);
    At += 4;
    if (Token == 4) // FDT_NOP
      continue;
    if (Token == 9) // FDT_END
      return Root && !Depth && At == End;
    if (Token == 2) { // FDT_END_NODE
      if (!Depth)
        return false;
      --Depth;
      Properties = false;
      continue;
    }
    if (++Entries > 262144)
      return false;
    if (Token == 1) { // FDT_BEGIN_NODE
      if (Depth == 128 || (!Depth && Root))
        return false;
      const auto Name =
          llvm::toStringRef(Tree.slice(At, End - At)).take_front(256);
      const auto Length = Name.find('\0');
      if (Length == llvm::StringRef::npos || (Depth == 0) != (Length == 0))
        return false;
      ++Depth;
      Root = true;
      Properties = true;
      At += llvm::alignTo(Length + 1, 4);
      continue;
    }
    if (Token != 3 || !Properties || End - At < 8) // FDT_PROP
      return false;
    const auto Length = Get(At), Name = Get(At + 4);
    At += 8;
    if (Length > End - At || Name >= Names)
      return false;
    auto Key = llvm::toStringRef(Tree.slice(Strings + Name, Names - Name))
                   .take_front(256);
    if (Key.front() == '\0' || !Key.contains('\0'))
      return false;
    At += llvm::alignTo(Length, 4);
  }
  return false;
}

bool appendedTrees(Bytes Tail) {
  using llvm::support::endian::read32be;
  unsigned Count = 0;
  while (!Tail.empty()) {
    if (++Count > 256 || Tail.size() < 40 ||
        read32be(Tail.data()) != 0xd00dfeed)
      return false;
    const size_t Size = read32be(Tail.data() + 4);
    if (Size < 40 || Size > (16u << 20) || Size > Tail.size() ||
        !framedTree(Tail.take_front(Size)))
      return false;
    Tail = Tail.drop_front(Size);
  }
  return Count != 0;
}

struct Kernel {
  LinuxKernelContainer Info;
  Arch Processor = Arch::Unknown;
  BinaryFormat Format = BinaryFormat::Unknown;
  std::vector<uint8_t> Decoded;
  Bytes bytes(Bytes File) const {
    if (!Decoded.empty())
      return Decoded;
    return File.slice(Info.PayloadOffset, Info.PayloadSize);
  }
};

llvm::Expected<Kernel> readKernel(Bytes Input, const LoadProgress &Progress) {
  Kernel Result;
  auto &Info = Result.Info;
  Bytes Payload = Input;
  if (android(Payload)) {
    auto K = androidKernel(Payload, Info);
    if (!K)
      return K.takeError();
    Payload = *K;
  }
  std::optional<Arch> EFIMachine;
  if (linux_boot::isEFIWrapper(Payload)) {
    auto EFI = linux_boot::efiPayload(Payload, Info);
    if (!EFI)
      return EFI.takeError();
    EFIMachine = EFI->Machine;
    Payload = EFI->Bytes;
  }
  std::optional<bool> X64;
  if (!Info.EFIZboot && bzImage(Payload)) {
    auto K = x86Kernel(Payload, Info);
    if (!K)
      return K.takeError();
    if (*Info.X86Protocol >= 0x20c)
      X64 = bool(Payload[0x236] & 1);
    Payload = *K;
  }
  if (Payload.size() > limits::loader::kMaxLinuxBootKernelBytes)
    return llvm::createStringError("Linux boot: oversized kernel payload");
  if (!Info.EFIZboot)
    Info.PayloadSize = Payload.size();
  const auto Compression = linux_boot::codec(Payload);
  Info.Compression = linux_boot::codecName(Compression);
  if (Compression != Codec::None) {
    const bool MayHaveTrees =
        (Compression == Codec::Gzip || Compression == Codec::LZ4Frame ||
         Compression == Codec::LegacyLZ4) &&
        !Info.X86Protocol && !EFIMachine &&
        Info.AndroidHeaderVersion.value_or(0) <= 1;
    size_t Member = Payload.size();
    auto Out = linux_boot::expand(Payload, Compression,
                                  Info.X86Protocol.has_value() || Info.EFIZboot,
                                  Progress, MayHaveTrees ? &Member : nullptr);
    if (!Out)
      return Out.takeError();
    if (Member != Payload.size()) {
      if (!linux_arm64::hasImageHeader(*Out) ||
          !appendedTrees(Payload.drop_front(Member)))
        return llvm::createStringError(
            "Linux boot: invalid appended DTBs after %s kernel",
            linux_boot::codecName(Compression));
      Info.PayloadSize = Member;
    }
    Result.Decoded = std::move(*Out);
    Payload = Result.Decoded;
  }
  Info.KernelSize = Payload.size();
  const auto *H = Payload.data();
  if (!Info.AndroidHeaderVersion && !Info.X86Protocol && !EFIMachine &&
      Compression != Codec::None && linux_boot::hasModuleHeader(Payload)) {
    const auto Machine = readLE<uint16_t>(H + llvm::ELF::EI_NIDENT + 2);
    Info.IsModule = true;
    Result.Processor = Machine == llvm::ELF::EM_386      ? Arch::X86
                       : Machine == llvm::ELF::EM_X86_64 ? Arch::X64
                                                         : Arch::AArch64;
    Result.Format = BinaryFormat::ELF;
  } else if (Info.X86Protocol) {
    using namespace llvm::ELF;
    if (Payload.size() < EI_NIDENT + 4 ||
        !llvm::toStringRef(Payload).starts_with(ElfMagic) ||
        H[EI_DATA] != ELFDATA2LSB || readLE<uint16_t>(H + EI_NIDENT) != ET_EXEC)
      return llvm::createStringError("bzImage: expected an x86 ELF kernel or a "
                                     "supported compression format");
    const uint16_t Machine = readLE<uint16_t>(H + EI_NIDENT + 2);
    const bool Wide = Machine == EM_X86_64 && H[EI_CLASS] == ELFCLASS64;
    if ((!Wide && (Machine != EM_386 || H[EI_CLASS] != ELFCLASS32)) ||
        (X64 && *X64 != Wide))
      return llvm::createStringError(
          "bzImage: incompatible kernel architecture");
    Result.Processor = Wide ? Arch::X64 : Arch::X86;
    Result.Format = BinaryFormat::ELF;
  } else {
    Result.Processor = Arch::AArch64;
    if (linux_arm64::flatBootEntry(Payload)) {
      Result.Format = BinaryFormat::Raw;
    } else if (linux_arm64::hasImageHeader(Payload) &&
               llvm::toStringRef(Payload).starts_with("MZ")) {
      const uint32_t At = readLE<uint32_t>(H + 60);
      if (At < 64 || !rangeInBounds(At, 24, Payload.size()) ||
          readLE<uint32_t>(H + At) != 0x4550 ||
          readLE<uint16_t>(H + At + 4) != llvm::COFF::IMAGE_FILE_MACHINE_ARM64)
        return llvm::createStringError("Linux boot: invalid arm64 EFI header");
      Result.Format = BinaryFormat::COFF;
    } else {
      return llvm::createStringError(
          "Linux boot: expected an arm64 Image or x86 bzImage");
    }
  }
  if (EFIMachine && *EFIMachine != Result.Processor)
    return llvm::createStringError(
        "Linux EFI: incompatible kernel architecture");
  return Result;
}

bool isLinuxModule(const BinaryImage &Image) {
  const auto Profile = identifyImageProfile(Image);
  return Image.IsRelocatable && Profile.System == ImageSystem::Linux &&
         Profile.Domain == ImageDomain::Kernel;
}

llvm::Error validateModule(Bytes Payload) {
  auto Image =
      Loader::create(BinaryFormat::ELF)
          ->loadBuffer({llvm::toStringRef(Payload), "compressed-module"});
  if (!Image)
    return Image.takeError();
  if (!isLinuxModule(*Image))
    return llvm::createStringError("missing Linux module metadata");
  return llvm::Error::success();
}

} // namespace

std::optional<LinuxArm64ImageHeader>
linuxArm64ImageHeader(const BinaryImage &Image) {
  if (Image.IsRelocatable || !isAArch64LinuxKernelImage(Image))
    return std::nullopt;
  const auto Size = aarch64LinuxImageSize(Image.Raw);
  if (!Size)
    return std::nullopt;
  // Documentation/arch/arm64/booting.rst. Code zero is unspecified.
  const auto *H = Image.Raw.data();
  const auto Flags = readLE<uint64_t>(H + 24);
  constexpr uint32_t Pages[] = {0, 4096, 16384, 65536};
  LinuxArm64ImageHeader Result{readLE<uint64_t>(H + 8), Size, Flags, {}};
  if (auto Bytes = Pages[(Flags >> 1) & 3])
    Result.PageSize = Bytes;
  return Result;
}

bool LinuxBootLoader::recognizes(Bytes Input) {
  return android(Input) || bzImage(Input) || linux_boot::isEFIWrapper(Input) ||
         linux_boot::hasCompressedImageHeader(Input);
}

std::vector<uint8_t> LinuxBootLoader::elfPayload(Bytes Input) {
  auto K = readKernel(Input, {});
  if (!K) {
    llvm::consumeError(K.takeError());
    return {};
  }
  if (K->Format != BinaryFormat::ELF)
    return {};
  const auto Body = K->bytes(Input);
  if (K->Info.IsModule) {
    if (auto E = validateModule(Body)) {
      llvm::consumeError(std::move(E));
      return {};
    }
  }
  if (!K->Decoded.empty())
    return std::move(K->Decoded);
  return {Body.begin(), Body.end()};
}

LoadCandidate LinuxBootLoader::identify(Bytes Input) {
  LoadCandidate Row;
  Row.Row = LoadRow::LinuxBoot;
  Row.First = true;
  auto K = readKernel(Input, {});
  if (!K) {
    Row.Description =
        android(Input) ? "Android boot image" : "Linux boot image";
    Row.Reason = llvm::toString(K.takeError());
    return Row;
  }
  Row.Format = K->Format;
  if (K->Info.IsModule) {
    Row.Row = LoadRow::LinuxModule;
    if (auto E = validateModule(K->bytes(Input))) {
      Row.Description = "Compressed ELF object";
      Row.Reason = llvm::toString(std::move(E));
      return Row;
    }
  }
  Row.TheArch = K->Processor;
  Row.Bits = K->Processor == Arch::X86 ? 32 : 64;
  Row.Description = llvm::formatv(getLoadRowText(Row.Row).data(),
                                  getArchName(Row.TheArch), K->Info.Compression)
                        .str();
  if (K->Info.EFIZboot)
    Row.Description += " in EFI zboot";
  if (K->Info.UnifiedKernelImage)
    Row.Description += " in a Unified Kernel Image";
  if (K->Info.AndroidHeaderVersion)
    Row.Description +=
        llvm::formatv(" in Android boot v{0}", *K->Info.AndroidHeaderVersion)
            .str();
  Row.Loadable = true;
  return Row;
}

llvm::Expected<BinaryImage>
LinuxBootLoader::load(const std::filesystem::path &Path) {
  auto File = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!File)
    return File.takeError();
  return loadBuffer((*File)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
LinuxBootLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  const auto Input = llvm::arrayRefFromStringRef(Buffer.getBuffer());
  auto K = readKernel(Input, Progress);
  if (!K)
    return K.takeError();
  const auto Body = K->bytes(Input);
  std::unique_ptr<Loader> Inner;
  if (K->Format == BinaryFormat::Raw)
    Inner = RawLoader::detect(Body);
  else
    Inner = Loader::create(K->Format);
  Inner->setReadsStaticSymbols(ReadsStaticSymbols);
  Inner->restrictFunctions(RestrictFunctionEntries);
  auto Image = Inner->loadBufferWithProgress(
      llvm::MemoryBufferRef(llvm::toStringRef(Body),
                            Buffer.getBufferIdentifier()),
      Progress);
  if (!Image)
    return Image.takeError();
  if (K->Info.IsModule && !isLinuxModule(*Image))
    return llvm::createStringError(
        "compressed ELF: missing Linux module metadata");
  if (Image->IsRelocatable != K->Info.IsModule || Image->Arch != K->Processor ||
      (Image->ELFMetadata && (!Image->ELFMetadata->Interpreter.empty() ||
                              !Image->DynInfo.NeededLibs.empty())))
    return llvm::createStringError("Linux boot: invalid linked kernel payload");
  K->Info.KernelSHA256 = *Image->InputFileSHA256;
  Image->InputFileSHA256 = sha256(Input, Progress);
  Image->LinuxContainer =
      std::make_shared<LinuxKernelContainer>(std::move(K->Info));
  return Image;
}

} // namespace neverd
