//===- AArch64LinuxEFI.cpp - EFI to relocated arm64 Image transfer --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxEntry.h"
#include "AArch64LinuxVectors.h"

#include "neverd/object/PELayout.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/ISAEncoding.h"

namespace neverd::linux_arm64 {
namespace {

struct Handoff {
  va_t Entry;
  uint64_t Size;
  AArch64LinuxRoutineABI ABI;
  va_t OffsetHelper = InvalidVA;

  void bindHelper(AArch64LinuxKernelMetadata &Metadata) const {
    if (OffsetHelper != InvalidVA)
      Metadata.RoutineABIs.try_emplace(
          OffsetHelper, AArch64LinuxRoutineABI::EFIPrimaryOffset);
  }
};

bool matches(const uint8_t *Code, llvm::ArrayRef<uint32_t> Words) {
  for (auto W : Words) {
    if (readLE<uint32_t>(Code) != W)
      return false;
    Code += 4;
  }
  return true;
}

// primary_entry_offset() returns the difference of two linker addresses.
// Either address can have been relaxed by LLD to NOP + ADR. Work in
// Image coordinates, independent of the analysis load address.
bool primaryOffset(const BinaryImage &Image, va_t Entry, uint64_t Primary,
                   const AArch64LinuxKernelMetadata &Metadata,
                   const PatchRanges &Patches) {
  if (Entry < Image.Base || Entry > InvalidVA - 28)
    return false;
  const auto *Code = fileBytes(Image, Entry, 24, true);
  if (!Code)
    return false;
  const auto Start = Entry + (readLE<uint32_t>(Code) == 0xd503245f ? 4 : 0);
  Code = fileBytes(Image, Start, 24, true);
  if (!Code || !matches(Code + 16, {0xcb080120, 0xd65f03c0}) ||
      hasPatch(Patches, Entry, Start + 24) ||
      hasForeignSite(Metadata, Entry, Start + 24))
    return false;
  const auto address = [&](unsigned I, unsigned Reg) -> std::optional<va_t> {
    const auto Page = readLE<uint32_t>(Code + I);
    const auto Add = readLE<uint32_t>(Code + I + 4);
    const va_t PC = Start - Image.Base + I;
    if (Page == aarch64::kNop && (Add & 0x9f00001f) == (0x10000000 | Reg))
      return aarch64::decodePCRelativeAddress(Add, PC + 4);
    return bootDataAddress(Page, Add, PC, Reg);
  };
  return address(0, 8) == 0 && address(8, 9) == Primary;
}

std::optional<Handoff> handoff(const BinaryImage &Image, va_t Entry,
                               const AArch64LinuxKernelMetadata &Metadata,
                               const PatchRanges &Patches) {
  const auto *Header = Image.readVA(Image.Base, 8);
  if (!Header || Header[0] != 'M' || Header[1] != 'Z' || Entry < Image.Base ||
      Entry % 4 || Entry > InvalidVA - 132)
    return std::nullopt;
  const auto B = readLE<uint32_t>(Header + 4);
  const auto Primary = branch::a64BranchTarget(B, 4);
  if (!branch::A64Branch.matches(B) || !Primary || *Primary < 64 ||
      *Primary > InvalidVA - Image.Base ||
      !fileBytes(Image, Image.Base + *Primary, 4, true))
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, 52, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + I); };
  const auto call = [&](unsigned I) -> std::optional<va_t> {
    if (!branch::A64BranchLink.matches(word(I)))
      return std::nullopt;
    return branch::a64BranchTarget(word(I), Entry + I);
  };
  if (word(0) == 0xd503233f) {
    // libstub/arm64.c: BLR to image + primary_entry_offset() with the
    // FDT in X0 and X1-X3 cleared. This BLR has no normal continuation.
    const auto Helper = call(24);
    if (!Helper ||
        !matches(Code + 4, {0xa9be7bfd, 0xa9014ff4, 0x910003fd, 0xaa0103f3,
                            0xaa0003f4}) ||
        !matches(Code + 28, {0x8b000288, 0xaa1303e0, 0xaa1f03e1, 0xaa1f03e2,
                             0xaa1f03e3, 0xd63f0100}) ||
        hasPatch(Patches, Entry, Entry + 52) ||
        hasForeignSite(Metadata, Entry, Entry + 52) ||
        !primaryOffset(Image, *Helper, *Primary, Metadata, Patches))
      return std::nullopt;
    return Handoff{Entry, 52, AArch64LinuxRoutineABI::EFIEnterKernel, *Helper};
  }
  // efi-entry.S: the PC-relative literal contains the same entry offset.
  // Cache maintenance takes either a length or an end pointer. The literal
  // pool following BR X19 is data, not part of the executable extent.
  if (!matches(Code, {0x180003e2, 0x8b020013, 0xaa0103f4, 0x180003a1}))
    return std::nullopt;
  Code = fileBytes(Image, Entry, 132, true);
  if (!Code || word(124) != *Primary || hasPatch(Patches, Entry, Entry + 132) ||
      hasForeignSite(Metadata, Entry, Entry + 132))
    return std::nullopt;
  const bool Range = word(16) == 0x8b010001;
  const unsigned Flush = Range ? 20 : 16;
  const auto Cache = call(Flush);
  if (!Cache || call(Flush + 16) != Cache || *Cache - Entry < 132 ||
      !fileBytes(Image, *Cache, 4, true) || word(Flush + 4) != 0xd508711f ||
      word(Flush + 8) != 0x10000060 ||
      word(Flush + 12) != (Range ? 0x100002e1 : 0x180002e1) ||
      (!Range && word(120) != 84))
    return std::nullopt;
  // Verify both CurrentEL arms and their common handoff. In particular a
  // RET, even in just one arm, invalidates the non-returning contract.
  constexpr uint32_t Disable[] = {
      0xd5384240, 0xf100201f, 0x54000101, 0xd53c1000, 0x927ff800, 0x927df800,
      0xd5033fdf, 0xd51c1000, 0xd5033fdf, 0x14000007, 0xd5381000, 0x927ff800,
      0x927df800, 0xd5033fdf, 0xd5181000, 0xd5033fdf, 0xaa1403e0, 0xaa1f03e1,
      0xaa1f03e2, 0xaa1f03e3, 0xd61f0260};
  if (!matches(Code + Flush + 20, Disable))
    return std::nullopt;
  return Handoff{Entry, Flush + 20 + sizeof(Disable),
                 AArch64LinuxRoutineABI::EFIEnterKernelMMU};
}

} // namespace

std::optional<AArch64LinuxRoutineABI>
efiHandoffABI(const BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
              const PatchRanges &Patches, va_t Entry, uint64_t Size) {
  if (auto H = handoff(Image, Entry, Metadata, Patches); H && H->Size == Size) {
    H->bindHelper(Metadata);
    return H->ABI;
  }
  return std::nullopt;
}

void publishEFIHandoff(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                       const KernelSymbols &Symbols,
                       const PatchRanges &Patches) {
  const auto PE = locatePEHeaders(Image.Raw.data(), Image.Raw.size());
  const auto *Opt = getPE32PlusOptionalHeader(PE);
  if (!Opt || PE.PeOffset < 64 ||
      PE.FileHeader->Machine != llvm::COFF::IMAGE_FILE_MACHINE_ARM64 ||
      Opt->Subsystem != llvm::COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION ||
      !Opt->AddressOfEntryPoint || Opt->AddressOfEntryPoint % 4 ||
      Opt->AddressOfEntryPoint > InvalidVA - Image.Base)
    return;
  const va_t Start = Image.Base + Opt->AddressOfEntryPoint;
  const auto Region = Symbols.textSymbolAtOrBefore(Start);
  if (!Region || Region->Size > InvalidVA - Region->Addr ||
      Start - Region->Addr >= Region->Size)
    return;
  const auto Size = Region->Size - (Start - Region->Addr);
  const auto *Code = fileBytes(Image, Start, Size, true);
  if (!Code)
    return;
  // The PE entry and the unlabelled libstub routines occupy the same
  // gap in kallsyms. Only follow BLs passing the FDT size from W0 to W2.
  std::optional<Handoff> Found;
  for (uint64_t I = 12; I + 4 <= Size; I += 4) {
    if (readLE<uint32_t>(Code + I - 12) != 0x2a0003e2)
      continue;
    const auto B = readLE<uint32_t>(Code + I);
    if (!branch::A64BranchLink.matches(B))
      continue;
    const auto Target = branch::a64BranchTarget(B, Start + I);
    if (!Target)
      continue;
    auto H = handoff(Image, *Target, Metadata, Patches);
    if (!H)
      continue;
    if (Found && Found->Entry != *Target)
      return;
    Found = H;
  }
  if (!Found)
    return;
  const auto Entry = Found->Entry;
  const auto Owner = Symbols.textSymbolAtOrBefore(Entry);
  if (!Owner || Owner->Addr == Entry || Entry - Owner->Addr > Owner->Size ||
      Owner->Size - (Entry - Owner->Addr) < Found->Size)
    return;
  Image.Symbols.push_back(Symbol::makeFunc(Entry, Found->Size));
  Metadata.RoutineABIs.emplace(Entry, Found->ABI);
  Metadata.EFIStubGap = {Start, Start + Size};
  Found->bindHelper(Metadata);
  publishEFICallbacks(Image, Metadata, Patches, Entry);
}

} // namespace neverd::linux_arm64
