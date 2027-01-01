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

#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::gba {

std::optional<uint32_t> resetTarget(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.size() < kHeaderBytes || Bytes.size() > kROMBytes ||
      Bytes[kFixed] != kFixedValue || Bytes[kUnitCode] != 0)
    return std::nullopt;

  // Execution starts in ARM state. BL changes LR, and a conditional B
  // could fall through into the logo. Require B with condition AL.
  const uint32_t Word = readLE<uint32_t>(Bytes.data());
  if (!branch::ArmBranch.matches(Word) ||
      branch::ArmCondition.extract(Word) != branch::ArmConditionAlways ||
      branch::ArmLinkOrHalfword.extract(Word))
    return std::nullopt;
  const int64_t Target =
      branch::ArmPCOffset +
      llvm::SignExtend64(branch::ArmBranchOffset.extract(Word),
                         branch::ArmBranchOffset.Width) *
          branch::ArmInstructionBytes;
  if (Target < kHeaderBytes ||
      !rangeInBounds(Target, branch::ArmInstructionBytes, Bytes.size()))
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
  return kBase + static_cast<uint32_t>(Target);
}

std::array<Region, 3> regions(size_t Size) {
#define NEVERD_GBA_TEXT(Id, Text) constexpr llvm::StringLiteral k##Id(Text);
#include "neverd/loader/Raw/RawLoader.def"

  constexpr size_t Reset = branch::ArmInstructionBytes;
  return {{{kResetName, 0, Reset, true},
           {kHeaderName, Reset, kHeaderBytes - Reset, false},
           {kROMName, kHeaderBytes, Size - kHeaderBytes, true}}};
}

} // namespace neverd::gba
