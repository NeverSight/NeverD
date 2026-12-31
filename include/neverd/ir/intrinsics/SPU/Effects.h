//===- Effects.h - Cell SPU instruction effects ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Channels transfer a whole register in one operation. The device can
/// implement a narrower channel using only its preferred word.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_SPU_EFFECTS_H
#define NEVERD_IR_INTRINSICS_SPU_EFFECTS_H

#include "neverd/Common.h"
#include "neverd/decode/SPU/Instruction.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include <cstdint>
#include <optional>

namespace neverd::spu {

struct Effect {
  Intrinsic Id;
  unsigned ResultBytes;
  bool Selector;
  unsigned Quadwords;
  unsigned LaneBytes = 0;

  constexpr bool terminates() const {
    return Id == Intrinsic::SPUInterruptReturn || Id == Intrinsic::SPUStop ||
           Id == Intrinsic::SPUStopD;
  }

  constexpr bool accessesLocalStore() const {
    return Id == Intrinsic::SPULoadQuadword ||
           Id == Intrinsic::SPUStoreQuadword;
  }

  // These effects keep forwarded register arguments. Local-store
  // accesses can still overlap outgoing memory arguments.
  constexpr bool preservesCallSetup(bool RegistersOnly) const {
    return Id == Intrinsic::SPUExternalEvent ||
           Id == Intrinsic::SPUSetInterrupts ||
           Id == Intrinsic::SPUStackPointer ||
           Id == Intrinsic::SPUEntryRegister ||
           Id == Intrinsic::SPUEnterFrame || Id == Intrinsic::SPULeaveFrame ||
           (RegistersOnly && accessesLocalStore());
  }

  // Halt predicates and local-store offsets can be computed words.
  constexpr bool takesWord() const {
    return Selector || Id == Intrinsic::SPUHaltIf || accessesLocalStore() ||
           Id == Intrinsic::SPUCallIndirect;
  }

  constexpr unsigned wordInputs() const {
    return Id == Intrinsic::SPUCallWord ? 2 : unsigned(takesWord());
  }

  // STOP has a 14-bit signal. Channel and special register numbers
  // occupy the 7-bit RA field instead.
  constexpr bool acceptsSelector(uint64_t Value) const {
    // A staged argument identifies a physical word, preferred lane first.
    if (Id == Intrinsic::SPUCallWord)
      return Value >= kFirstArgumentWord &&
             Value < kFirstArgumentWord + kArgumentWords;
    // The link is a local byte offset, including zero after wrapping.
    if (Id == Intrinsic::SPUEnterFrame)
      return validPC(Value);
    // The D:E field is applied only on a taken branch. Zero leaves
    // the state unchanged and setting both bits is reserved.
    if (Id == Intrinsic::SPUInterruptReturn)
      return Value <= 2;
    if (Id == Intrinsic::SPUSetInterrupts)
      return Value == 1 || Value == 2;
    return Selector && Value <= (Id == Intrinsic::SPUStop ? 0x3fff : 0x7f);
  }

  // Low and Med variables use different fields for constant bits.
  template <typename Operation, typename ReadConstant>
  bool matches(Arch A, const Operation &Op, ReadConstant Bits) const {
    auto Scalar = [](const auto &V) {
      return V.isConst() && !isAddressProvenance(V.Provenance) &&
             V.AddressOwnerVA == InvalidVA;
    };
    if (A != Arch::SPU || Op.Opcode != NdOp::INTRINSIC ||
        Op.NumInputs != 1u + wordInputs() + Quadwords ||
        Op.Output.Size != ResultBytes ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None || !Scalar(Op.Inputs[0]) ||
        Op.Inputs[0].Size != sizeof(Intrinsic) ||
        Bits(Op.Inputs[0]) != static_cast<uint64_t>(Id))
      return false;
    for (unsigned I = 0; I < wordInputs(); ++I)
      if (Op.Inputs[1 + I].Size != kWordBytes)
        return false;
    if (Id == Intrinsic::SPUCallIndirect && Op.Inputs[1].isConst() &&
        (!Scalar(Op.Inputs[1]) || !validPC(Bits(Op.Inputs[1]))))
      return false;
    if (accessesLocalStore() && Op.Inputs[1].isConst() &&
        (!Scalar(Op.Inputs[1]) ||
         (Bits(Op.Inputs[1]) & ~uint64_t{kQuadwordMask})))
      return false;
    if (Selector &&
        (!Scalar(Op.Inputs[1]) || !acceptsSelector(Bits(Op.Inputs[1]))))
      return false;
    for (unsigned I = 0; I < Quadwords; ++I)
      if (Op.Inputs[1 + wordInputs() + I].Size != kQuadwordBytes)
        return false;
    return true;
  }
};

constexpr std::optional<Effect> effect(Intrinsic Id) {
  switch (Id) {
#define NEVERD_SPU_EFFECT(Name, Value, Text, ...)                              \
  case Intrinsic::Name:                                                        \
    return Effect{Id, __VA_ARGS__};
#include "neverd/ir/intrinsics/SPU/Effects.def"
  default:
    return std::nullopt;
  }
}

} // namespace neverd::spu

#endif // NEVERD_IR_INTRINSICS_SPU_EFFECTS_H
