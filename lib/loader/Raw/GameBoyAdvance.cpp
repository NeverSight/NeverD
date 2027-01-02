//===- GameBoyAdvance.cpp - Game Boy Advance cartridges ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize the cartridge header and validate its ARM reset transfer.
///
//===----------------------------------------------------------------------===//

#include "GameBoyAdvance.h"

#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::gba {

namespace {

#define NEVERD_GBA_TEXT(Id, Text) constexpr llvm::StringLiteral k##Id(Text);
#include "neverd/loader/Raw/RawLoader.def"

// Preserve a recognized branch's signed destination until its caller has
// checked it against the executable portion of the selected file window.
std::optional<int64_t> armBranch(llvm::ArrayRef<uint8_t> Bytes, uint32_t At) {
  if (!rangeInBounds(At, branch::ArmInstructionBytes, Bytes.size()))
    return std::nullopt;
  const uint32_t Word = readLE<uint32_t>(Bytes.data() + At);
  if (!branch::ArmBranch.matches(Word) ||
      branch::ArmCondition.extract(Word) != branch::ArmConditionAlways ||
      branch::ArmLinkOrHalfword.extract(Word))
    return std::nullopt;
  return int64_t(At) + branch::ArmPCOffset +
         llvm::SignExtend64(branch::ArmBranchOffset.extract(Word),
                            branch::ArmBranchOffset.Width) *
             branch::ArmInstructionBytes;
}

} // namespace

std::optional<uint32_t> resetTarget(llvm::ArrayRef<uint8_t> Bytes) {
  return resetTarget(Bytes, Bytes.size());
}

std::optional<uint32_t> resetTarget(llvm::ArrayRef<uint8_t> Bytes,
                                    uint64_t FileBytes) {
  if (Bytes.size() < kHeaderBytes || Bytes.size() > FileBytes ||
      FileBytes > kROMBytes || Bytes[kFixed] != kFixedValue ||
      Bytes[kUnitCode] != 0)
    return std::nullopt;
  const auto Target = armBranch(Bytes, 0);
  if (!Target || *Target < kHeaderBytes ||
      !rangeInBounds(*Target, branch::ArmInstructionBytes, FileBytes))
    return std::nullopt;

  // The complement covers the title through the version, including any
  // zero padding. Only the title, game code and maker code are text.
  uint8_t Sum = kCheckBias;
  for (unsigned I = kTitle; I <= kComplement; ++I) {
    if (I < kFixed && Bytes[I] && !llvm::isPrint(Bytes[I]))
      return std::nullopt;
    Sum += Bytes[I];
  }
  if (Sum)
    return std::nullopt;
  return kBase + static_cast<uint32_t>(*Target);
}

std::array<Region, 3> regions(size_t Size) {
  constexpr size_t Reset = branch::ArmInstructionBytes;
  return {{{kResetName, 0, Reset, true},
           {kHeaderName, Reset, kHeaderBytes - Reset, false},
           {kROMName, kHeaderBytes, Size - kHeaderBytes, true}}};
}

std::optional<Multiboot> readMultiboot(llvm::ArrayRef<uint8_t> Bytes,
                                       uint64_t EntryOffset) {
  if (!resetTarget(Bytes))
    return std::nullopt;
  // Normal and multiplay transfers enter at 0xc0. A Joybus transfer can
  // use 0xe0 instead, but the header alone cannot select this boot mode.
  const auto Joybus = EntryOffset == kJoybusEntry
                          ? armBranch(Bytes, kJoybusEntry)
                          : std::nullopt;
  const auto Branch = Joybus ? Joybus : armBranch(Bytes, kHeaderBytes);
  if (!Branch)
    return std::nullopt;
  if (Bytes.size() > kEWRAMBytes)
    return Multiboot{0, "Game Boy Advance multiboot image exceeds work RAM"};
  if (*Branch < kJoybusEntry ||
      !rangeInBounds(*Branch, branch::ArmInstructionBytes, Bytes.size()))
    return Multiboot{0, "Game Boy Advance multiboot branch leaves the program"};
  if ((EntryOffset != kHeaderBytes && EntryOffset < kJoybusEntry) ||
      EntryOffset % branch::ArmInstructionBytes ||
      !rangeInBounds(EntryOffset, branch::ArmInstructionBytes, Bytes.size()))
    return Multiboot{0, "Game Boy Advance multiboot entry does not name a "
                        "complete ARM instruction"};
  return Multiboot{Joybus ? kJoybusEntry : kHeaderBytes, {}};
}

std::array<Region, 4> multibootRegions(size_t Size, size_t CodeOffset) {
  constexpr size_t Info = kHeaderBytes + branch::ArmInstructionBytes;
  return {{{kHeaderName, 0, kHeaderBytes, false},
           {kRAMEntryName, kHeaderBytes, branch::ArmInstructionBytes,
            CodeOffset == kHeaderBytes},
           {kBootInfoName, Info, kJoybusEntry - Info, false},
           {kEWRAMName, kJoybusEntry, Size - kJoybusEntry, true}}};
}

} // namespace neverd::gba
