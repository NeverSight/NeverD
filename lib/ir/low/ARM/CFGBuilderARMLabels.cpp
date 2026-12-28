//===- CFGBuilderARMLabels.cpp - Labels an ARM function's data names ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The state of a label that only a table of the image names, and the number a
/// jump goes there with.
///
/// `&&label` is the address of the code alone.  `goto *table[i]` keeps the
/// state (`mov pc, rN` in Thumb code) or sets bit 0 itself (`orr rN, rN, #1;
/// bx rN`), so the table of a Thumb function holds even numbers, as a table of
/// pointers to ARM functions does.
///
//===----------------------------------------------------------------------===//

#include "neverd/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {
namespace {

/// The word at \p Place, which a relocation makes a pointer to code.
std::optional<uint32_t> codePointerAt(const BinaryImage &Img, va_t Place) {
  const uint8_t *Bytes = Img.CodePtrRelocSlots.count(Place)
                             ? Img.readVA(Place, sizeof(uint32_t))
                             : nullptr;
  return Bytes ? std::optional(readLE<uint32_t>(Bytes)) : std::nullopt;
}

/// Whether \p Pointer can only name Thumb code: it says so in bit 0, or no ARM
/// instruction stands there.
bool namesThumbCode(uint32_t Pointer) { return Pointer % arm::kInsnSize != 0; }

/// Whether the word at \p Place reads as an ARM instruction that every
/// condition executes, as most are.
bool readsAsARMCode(const BinaryImage &Img, va_t Place) {
  constexpr unsigned ConditionShift = 28;
  constexpr uint32_t Always = 0xE;
  const uint8_t *Bytes = Img.readVA(Place, arm::kInsnSize);
  return Bytes && readLE<uint32_t>(Bytes) >> ConditionShift == Always;
}

} // namespace

std::optional<InstructionMode> CFGBuilder::armLabelMode(const BinaryImage &Img,
                                                        va_t Label) const {
  const auto Entry = Insns.find(CurrentFuncEntry);
  const auto Slots = RelocationCFGRootSources.find(Label);
  if (Img.Arch != Arch::ARM || Entry == Insns.end() ||
      Slots == RelocationCFGRootSources.end() || Img.instructionModeAt(Label))
    return std::nullopt;
  const bool IsThumb = Entry->second.Mode == InstructionMode::Thumb;
  bool NamesThumb = Label % arm::kInsnSize != 0;
  for (va_t Slot : Slots->second)
    if (const auto Pointer = codePointerAt(Img, Slot))
      NamesThumb |= namesThumbCode(*Pointer);
  // An ARM function has no Thumb code of its own.
  if (!IsThumb)
    return NamesThumb ? std::nullopt : std::optional(InstructionMode::ARM);
  if (NamesThumb || !readsAsARMCode(Img, Label))
    return InstructionMode::Thumb;
  // An ARM function behind this one that nothing else names looks the same.
  // The other words of a table tell the two apart.
  const auto BesideThumb = [&](va_t Slot, bool Behind) {
    for (uint32_t Step = 1; Step < limits::kMaxJumpTableEntries; ++Step) {
      const va_t Distance = va_t{sizeof(uint32_t)} * Step;
      if (!Behind && Distance > Slot)
        return false;
      const auto Pointer =
          codePointerAt(Img, Behind ? Slot + Distance : Slot - Distance);
      if (!Pointer || !CurrentFuncRange ||
          *Pointer <= CurrentFuncRange->first ||
          *Pointer >= CurrentFuncRange->second)
        return false;
      if (namesThumbCode(*Pointer))
        return true;
    }
    return false;
  };
  const bool IsLabel =
      std::any_of(Slots->second.begin(), Slots->second.end(), [&](va_t Slot) {
        return BesideThumb(Slot, true) || BesideThumb(Slot, false);
      });
  return IsLabel ? std::optional(InstructionMode::Thumb) : std::nullopt;
}

std::vector<va_t> CFGBuilder::valuesNaming(const InsnRecord &Jump,
                                           va_t Label) const {
  if (!CurrentImg || CurrentImg->Arch != Arch::ARM)
    return {Label};
  // BX goes to the state bit 0 says.
  if (Jump.TargetMode == LowInstructionTargetMode::FromTargetBit0) {
    const auto Code = Insns.find(Label);
    const bool IsThumb =
        Code != Insns.end() && Code->second.Mode == InstructionMode::Thumb;
    return {IsThumb ? Label | 1 : Label};
  }
  // A jump that keeps its state ignores the bit, and the number is what the
  // table holds.
  std::vector<va_t> Values;
  if (const auto Slots = RelocationCFGRootSources.find(Label);
      Slots != RelocationCFGRootSources.end())
    for (va_t Slot : Slots->second)
      if (const auto Pointer = codePointerAt(*CurrentImg, Slot);
          Pointer &&
          std::find(Values.begin(), Values.end(), *Pointer) == Values.end())
        Values.push_back(*Pointer);
  if (Values.empty())
    Values.push_back(Label);
  return Values;
}

} // namespace neverd
