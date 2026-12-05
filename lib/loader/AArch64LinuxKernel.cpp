//===- AArch64LinuxKernel.cpp - arm64 Linux patchable branches -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resolves linked arm64 Linux alternatives and the ABI of named cache
/// routines.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/AArch64LinuxKernel.h"

#include "AArch64LinuxKallsyms.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>

namespace neverd {
namespace {

constexpr size_t MagicOffset = 0x38;
constexpr uint32_t ImageMagic = 0x644d5241;
constexpr unsigned RecordSize = 12;

bool hasImageMagic(const BinaryImage &Image, va_t Header) {
  if (Header > InvalidVA - MagicOffset)
    return false;
  const uint8_t *Word = Image.readVA(Header + MagicOffset, 4);
  return Word && readLE<uint32_t>(Word) == ImageMagic;
}

const uint8_t *fileBytes(const BinaryImage &Image, va_t Address, uint64_t Size,
                         bool Code = false) {
  const Segment *Segment = Image.getSegmentFor(Address);
  if (!Segment || (Code && !Segment->isExecutable()))
    return nullptr;
  const uint64_t Offset = Address - Segment->VA;
  if (!rangeInBounds(Offset, Size,
                     std::min<uint64_t>(Segment->FileSz, Segment->Data.size())))
    return nullptr;
  return Segment->Data.data() + Offset;
}

std::optional<va_t> relativeAddress(va_t Field, int32_t Offset) {
  if (Offset < 0 ? Field < uint64_t(-int64_t(Offset))
                 : Field > InvalidVA - uint32_t(Offset))
    return std::nullopt;
  return Field + Offset;
}

void readBranches(BinaryImage &Image, va_t Start, uint64_t Size,
                  AArch64LinuxKernelMetadata &Metadata) {
  auto &Branches = Metadata.Branches;
  const uint8_t *Records = fileBytes(Image, Start, Size);
  if ((Start & 3) || Size % RecordSize || Size > InvalidVA - Start ||
      !Records) {
    Image.addLoadDiagnostic(
        "linux.arm64.invalid_alternatives",
        "The alternatives range does not hold complete file-backed records");
    return;
  }
  Metadata.TableStart = Start;
  Metadata.TableSize = Size;
  for (size_t I = 0; I < Size; I += RecordSize) {
    const uint8_t *Record = Records + I;
    // Callback alternatives have no replacement bytes. A multi-instruction
    // patch must be lifted as a unit, never as independent conditional edges.
    const uint16_t Cap = readLE<uint16_t>(Record + 8);
    if (Record[10] != 4 || Record[11] != 4 ||
        !isAArch64LinuxAlternativeCapability(Cap))
      continue;
    const auto Site = relativeAddress(Start + I, readLE<int32_t>(Record));
    const auto Replacement =
        relativeAddress(Start + I + 4, readLE<int32_t>(Record + 4));
    if (!Site || !Replacement || ((*Site | *Replacement) & 3))
      continue;
    const uint8_t *Old = fileBytes(Image, *Site, 4, true);
    const uint8_t *New = fileBytes(Image, *Replacement, 4);
    if (!Old || !New)
      continue;
    const bool PatchedJump = readLE<uint32_t>(Old) == aarch64::kNop;
    if (readLE<uint32_t>(PatchedJump ? Old : New) != aarch64::kNop)
      continue;
    // The kernel relocates a replacement branch to an external label when
    // copying it; a branch back to its own instruction remains a self-loop.
    const va_t BranchVA = PatchedJump ? *Replacement : *Site;
    const auto Jump = decodeDirectBranch(
        Arch::AArch64, InstructionMode::Default, PatchedJump ? New : Old, 4,
        BranchVA, {.Jumps = true});
    const auto Destination = Jump ? Jump->target() : std::nullopt;
    if (!Destination)
      continue;
    const va_t Target = PatchedJump && *Destination - BranchVA <= 4
                            ? *Site + (*Destination - BranchVA)
                            : *Destination;
    if (Target == *Site + 4)
      continue;
    if (!fileBytes(Image, Target, 4, true))
      continue;
    Branches.push_back({*Site, Target, *Replacement, Cap, PatchedJump});
  }
  llvm::sort(Branches,
             [](const auto &L, const auto &R) { return L.Site < R.Site; });
  // Competing alternatives over one site do not have one Boolean selector.
  // Only revisit the records when at least one direct edge was found.
  if (Branches.empty())
    return;
  std::vector<unsigned> Owners(Branches.size());
  for (size_t I = 0; I < Size; I += RecordSize) {
    const auto Site = relativeAddress(Start + I, readLE<int32_t>(Records + I));
    const unsigned Length = Records[I + 10];
    if (!Site || !Length)
      continue;
    auto It = std::lower_bound(
        Branches.begin(), Branches.end(), *Site,
        [](const auto &B, va_t Address) { return B.Site < Address; });
    for (; It != Branches.end() && It->Site - *Site < Length; ++It)
      ++Owners[It - Branches.begin()];
  }
  size_t I = 0;
  llvm::erase_if(Branches, [&](const auto &) { return Owners[I++] != 1; });
}

void publishAlternativeEntries(BinaryImage &Image,
                               const linux_arm64::KernelSymbols &Symbols,
                               const AArch64LinuxKernelMetadata &Metadata) {
  std::set<va_t> Published;
  const auto publish = [&](const Symbol &Sym) {
    if (Metadata.RoutineABIs.contains(Sym.Addr) || Published.contains(Sym.Addr))
      return;
    const auto *Bytes = fileBytes(Image, Sym.Addr, 4, true);
    if (!Bytes)
      return;
    const uint32_t Word = readLE<uint32_t>(Bytes);
    if (!isFunctionEntryMarkerWordAArch64(Word) && Word != aarch64::kBTI_JC)
      return;
    Published.insert(Sym.Addr);
    const auto Size = fileBytes(Image, Sym.Addr, Sym.Size, true) ? Sym.Size : 0;
    Image.addSymbol(Sym.Name, Sym.Addr, Size, true);
  };
  for (const auto &Branch : Metadata.Branches) {
    if (auto Owner = Symbols.textSymbolAtOrBefore(Branch.Site)) {
      publish(*Owner);
      if (Branch.Target >= Owner->Addr &&
          Branch.Target - Owner->Addr < Owner->Size)
        continue;
    }
    if (auto Target = Symbols.textSymbolAtOrBefore(Branch.Target);
        Target && Target->Addr == Branch.Target)
      publish(*Target);
  }
}

} // namespace

bool isAArch64LinuxKernelImage(const BinaryImage &Image) {
  return Image.Arch == Arch::AArch64 &&
         (Image.Format == BinaryFormat::Raw ||
          Image.Format == BinaryFormat::COFF) &&
         hasImageMagic(Image, Image.Base);
}

void readAArch64LinuxKernelMetadata(BinaryImage &Image,
                                    llvm::ArrayRef<uint8_t> ImageBytes) {
  if (Image.Arch != Arch::AArch64 || Image.IsRelocatable)
    return;
  AArch64LinuxKernelMetadata Metadata;
  if (Image.Format == BinaryFormat::ELF) {
    const Section *Alt = Image.getSectionByName(".altinstructions");
    // vmlinux linker scripts may collect the records into a larger output
    // section. In that case the linker symbols bound them inside that section.
    const auto headerIn = [&](llvm::StringRef Name) {
      const Section *Section = Image.getSectionByName(Name);
      return Section && hasImageMagic(Image, Section->VA);
    };
    bool BootImage = headerIn(".head.text") || headerIn(".text");
    if (!Alt && !BootImage)
      return;
    std::optional<va_t> Start, End;
    for (const Symbol &Sym : Image.Symbols) {
      if (Sym.Origin != NameOrigin::Stated)
        continue;
      if (Sym.Name == "_text")
        BootImage |= hasImageMagic(Image, Sym.Addr);
      else if (Sym.Name == "__alt_instructions")
        Start = Sym.Addr;
      else if (Sym.Name == "__alt_instructions_end")
        End = Sym.Addr;
    }
    if (BootImage && Start && End && *Start <= *End) {
      if (*Start != *End)
        readBranches(Image, *Start, *End - *Start, Metadata);
    } else if (Alt)
      readBranches(Image, Alt->VA, Alt->Size, Metadata);
    if (BootImage)
      for (const Symbol &Sym : Image.Symbols)
        if (Sym.IsFunc && Sym.Origin == NameOrigin::Stated)
          if (const auto ABI = linux_arm64::routineABI(Sym.Name))
            Metadata.RoutineABIs.emplace(Sym.Addr, *ABI);
  } else {
    if (!isAArch64LinuxKernelImage(Image))
      return;
    const auto Symbols = linux_arm64::readKallsyms(ImageBytes, Image.Base);
    if (!Symbols)
      return;
    if (Symbols->Alternatives && Symbols->AlternativesEnd &&
        *Symbols->Alternatives < *Symbols->AlternativesEnd)
      readBranches(Image, *Symbols->Alternatives,
                   *Symbols->AlternativesEnd - *Symbols->Alternatives,
                   Metadata);
    for (const auto &Routine : Symbols->Routines) {
      if (!fileBytes(Image, Routine.Entry, 4, true))
        continue;
      Metadata.RoutineABIs.emplace(Routine.Entry, Routine.ABI);
      Image.addSymbol(Routine.Name, Routine.Entry, Routine.Size, true);
    }
    publishAlternativeEntries(Image, *Symbols, Metadata);
  }
  if (!Metadata.Branches.empty() || !Metadata.RoutineABIs.empty())
    Image.AArch64LinuxKernel =
        std::make_shared<const AArch64LinuxKernelMetadata>(std::move(Metadata));
}

} // namespace neverd
