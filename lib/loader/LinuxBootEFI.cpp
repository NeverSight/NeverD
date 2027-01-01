//===- LinuxBootEFI.cpp - Linux EFI storage wrappers ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the kernel from its on-disk EFI section without mapping a boot
/// manager or executing a stub. Report a separate on-disk initrd extent
/// for offline module preparation without interpreting it as kernel data.
//===----------------------------------------------------------------------===//

#include "LinuxBootEFI.h"

#include "LinuxBootCompression.h"

#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"

#include <algorithm>

namespace neverd::linux_boot {
namespace {

using Bytes = llvm::ArrayRef<uint8_t>;
constexpr size_t SectionSize = 40;

struct EFIHeader {
  Arch Machine;
  uint32_t HeaderSize;
  Bytes Sections;
};

// Restrict recognition to EFI applications. In particular an ordinary
// Windows binary with a section named .linux must keep its normal loader.
std::optional<EFIHeader> header(Bytes File) {
  if (File.size() < 64 || !llvm::toStringRef(File).starts_with("MZ"))
    return {};
  const size_t At = readLE<uint32_t>(File.data() + 60);
  if (At < 64 || !rangeInBounds(At, 24, File.size()))
    return {};
  const auto *H = File.data() + At;
  if (readLE<uint32_t>(H) != 0x4550)
    return {};
  const size_t Count = readLE<uint16_t>(H + 6);
  const size_t OptionalSize = readLE<uint16_t>(H + 20);
  if (!Count || OptionalSize < 70 ||
      !rangeInBounds(At + 24, OptionalSize + Count * SectionSize, File.size()))
    return {};
  const auto *O = H + 24;
  if (readLE<uint16_t>(O + 68) != llvm::COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION)
    return {};
  Arch Machine;
  switch (readLE<uint16_t>(H + 4)) {
  case llvm::COFF::IMAGE_FILE_MACHINE_ARM64:
    Machine = Arch::AArch64;
    break;
  case llvm::COFF::IMAGE_FILE_MACHINE_AMD64:
    Machine = Arch::X64;
    break;
  case llvm::COFF::IMAGE_FILE_MACHINE_I386:
    Machine = Arch::X86;
    break;
  default:
    return {};
  }
  const auto Magic = Machine == Arch::X86 ? llvm::COFF::PE32Header::PE32
                                          : llvm::COFF::PE32Header::PE32_PLUS;
  if (readLE<uint16_t>(O) != Magic)
    return {};
  return EFIHeader{Machine, readLE<uint32_t>(O + 60),
                   File.slice(At + 24 + OptionalSize, Count * SectionSize)};
}

llvm::StringRef sectionName(Bytes Section) {
  return llvm::toStringRef(Section.take_front(8)).rtrim('\0');
}

bool zboot(Bytes File) {
  return llvm::toStringRef(File).starts_with(llvm::StringRef("MZ\0\0zimg", 8));
}

// Validate the entire selected span against the raw and virtual extents.
// Avoid accepting a payload in padding, an overlay or two aliased sections.
bool backedByOneSection(Bytes File, const EFIHeader &H, size_t Start,
                        size_t Length) {
  const auto TableEnd = size_t(H.Sections.end() - File.begin());
  if (H.HeaderSize < TableEnd || Start < H.HeaderSize || !Length ||
      !rangeInBounds(Start, Length, File.size()))
    return false;
  bool Found = false;
  for (auto T = H.Sections; !T.empty(); T = T.drop_front(SectionSize)) {
    const auto *S = T.data();
    const size_t VABytes = readLE<uint32_t>(S + 8);
    const size_t Size = readLE<uint32_t>(S + 16);
    const size_t At = readLE<uint32_t>(S + 20);
    if (!Size || At >= Start + Length || (At <= Start && Start - At >= Size))
      continue;
    if (Found || At < H.HeaderSize || At > Start ||
        !rangeInBounds(At, Size, File.size()) ||
        !rangeInBounds(Start - At, Length, std::min(Size, VABytes)))
      return false;
    Found = true;
  }
  return Found;
}

llvm::Expected<Bytes> ukiSection(Bytes File, const EFIHeader &H, Bytes S) {
  const size_t At = readLE<uint32_t>(S.data() + 20);
  const size_t Length = readLE<uint32_t>(S.data() + 8);
  if (Length > readLE<uint32_t>(S.data() + 16) ||
      !backedByOneSection(File, H, At, Length))
    return llvm::createStringError("UKI: invalid %s section range",
                                   sectionName(S).str().c_str());
  return File.slice(At, Length);
}

// Linux drivers/firmware/efi/libstub/Makefile.zboot used the Kbuild
// compression method spelling on early kernels.
bool matchesCodec(Bytes File, Codec Kind) {
  const auto Field = llvm::toStringRef(File.slice(24, 32));
  const auto End = Field.find('\0');
  if (End == llvm::StringRef::npos || Kind == Codec::None)
    return false;
  const auto Tag = Field.take_front(End);
  if (Kind == Codec::LegacyLZ4)
    return Tag == "lz4";
  return Tag == codecName(Kind) || (Kind == Codec::Zstd && Tag == "zstd22") ||
         (Kind == Codec::XZ && Tag == "xzkern");
}

} // namespace

bool isEFIWrapper(Bytes Input) {
  if (zboot(Input))
    return true;
  if (auto H = header(Input))
    for (auto T = H->Sections; !T.empty(); T = T.drop_front(SectionSize))
      if (sectionName(T) == ".linux")
        return true;
  return false;
}

llvm::Expected<EFIPayload> efiPayload(Bytes Input, LinuxKernelContainer &Info) {
  auto H = header(Input);
  if (!H)
    return llvm::createStringError("Linux EFI: invalid application header");
  const auto Machine = H->Machine;
  if (!zboot(Input)) {
    Bytes Linux, Initrd;
    bool Profiles = false, MultipleInitrds = false;
    for (auto T = H->Sections; !T.empty(); T = T.drop_front(SectionSize)) {
      auto Section = T.take_front(SectionSize);
      const auto Name = sectionName(Section);
      if (Name == ".linux") {
        if (!Linux.empty())
          return llvm::createStringError("UKI: multiple .linux sections");
        Linux = Section;
      } else if (Name == ".initrd") {
        MultipleInitrds = !Initrd.empty();
        Initrd = Section;
      } else if (Name == ".profile") {
        Profiles = true;
      }
    }
    if (Linux.empty())
      return llvm::createStringError("UKI: missing .linux section");
    auto Kernel = ukiSection(Input, *H, Linux);
    if (!Kernel)
      return Kernel.takeError();
    // A profile can replace the base initrd. Without a profile selector
    // the shared kernel is still useful, but no ramdisk can be assumed.
    if (!Profiles && !Initrd.empty()) {
      if (MultipleInitrds)
        return llvm::createStringError("UKI: multiple .initrd sections");
      auto Ramdisk = ukiSection(Input, *H, Initrd);
      if (!Ramdisk)
        return Ramdisk.takeError();
      Info.InitrdOffset =
          Info.PayloadOffset + (Ramdisk->begin() - Input.begin());
      Info.InitrdSize = Ramdisk->size();
    }
    Info.UnifiedKernelImage = true;
    Info.PayloadOffset += Kernel->begin() - Input.begin();
    Input = *Kernel;
    if (!zboot(Input))
      return EFIPayload{Input, Machine};
    H = header(Input);
  }

  // zboot-header.S excludes the extra Kbuild size word from the payload.
  if (!H || H->Machine != Arch::AArch64 || Machine != H->Machine)
    return llvm::createStringError("EFI zboot: expected an arm64 application");
  const size_t At = readLE<uint32_t>(Input.data() + 8);
  const size_t Length = readLE<uint32_t>(Input.data() + 12);
  if (!Length || !rangeInBounds(At, Length, Input.size()))
    return llvm::createStringError("EFI zboot: invalid payload range");
  const auto Compression = codec(Input.slice(At, Length));
  if (!matchesCodec(Input, Compression))
    return llvm::createStringError("EFI zboot: invalid compression type");
  const size_t Extra = Compression == Codec::Gzip ? 0 : 4;
  if (Extra > Input.size() - At - Length ||
      !backedByOneSection(Input, *H, At, Length + Extra))
    return llvm::createStringError("EFI zboot: invalid payload section");
  Info.EFIZboot = true;
  Info.PayloadOffset += At;
  Info.PayloadSize = Length;
  return EFIPayload{Input.slice(At, Length + Extra), Machine};
}

} // namespace neverd::linux_boot
