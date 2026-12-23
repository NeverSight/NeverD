//===- MedAVRDataAddress.cpp - AVR data addresses -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Image addresses of the AVR's data addresses moved by constants.
///
//===----------------------------------------------------------------------===//

#include "MedAVRDataAddress.h"

#include "neverd/ir/Limits.h"
#include "neverd/lift/AVR/AVRRegisters.h"

#include <algorithm>
#include <map>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using Lookup = llvm::function_ref<const MedOp *(const MedVar &)>;

bool plain(const MedOp &Op) {
  return !Op.Dead && Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
         !Op.SourceCallHint && Op.IntrinsicOutputs.empty() &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
}

/// The signed value of the constant \p V, of its own width.
int64_t signedConstant(const MedVar &V) {
  const unsigned Bits = 8u * V.Size;
  const uint64_t Value = V.ConstVal;
  if (Bits >= 64)
    return static_cast<int64_t>(Value);
  const uint64_t Sign = uint64_t(1) << (Bits - 1);
  const uint64_t Masked = Value & ((Sign << 1) - 1);
  return static_cast<int64_t>(Masked ^ Sign) - static_cast<int64_t>(Sign);
}

/// \p V, of width \p Bytes, as a value moved by a constant from what
/// \p Base accepts: that value and the constant.
template <typename BaseFn>
std::optional<std::pair<MedVar, int64_t>>
moved(const MedVar &V, Lookup Def, BaseFn Base,
      unsigned Depth = limits::ir::kMedAVRDataAddressDepth) {
  if (std::optional<MedVar> Found = Base(V))
    return std::make_pair(*Found, int64_t(0));
  if (!Depth)
    return std::nullopt;
  const MedOp *Op = Def(V);
  if (!Op || !plain(*Op) || Op->Output.Size != V.Size)
    return std::nullopt;
  if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
      Op->Inputs[0].Size == V.Size)
    return moved(Op->Inputs[0], Def, Base, Depth - 1);
  if ((Op->Opcode != NdOp::INT_ADD && Op->Opcode != NdOp::INT_SUB) ||
      Op->NumInputs != 2)
    return std::nullopt;
  for (unsigned ConstantAt : {1u, 0u}) {
    const MedVar &Step = Op->Inputs[ConstantAt];
    if (!Step.isConst() || (ConstantAt == 0 && Op->Opcode == NdOp::INT_SUB))
      continue;
    auto Inner = moved(Op->Inputs[1 - ConstantAt], Def, Base, Depth - 1);
    if (!Inner)
      return std::nullopt;
    const int64_t By = signedConstant(Step);
    Inner->second += Op->Opcode == NdOp::INT_SUB ? -By : By;
    return Inner;
  }
  return std::nullopt;
}

/// The largest value \p V can hold, from what it is made of.
uint64_t largest(const MedVar &V, Lookup Def,
                 unsigned Depth = limits::ir::kMedAVRDataAddressDepth) {
  const uint64_t Full =
      V.Size >= 8 ? ~uint64_t(0) : (uint64_t(1) << (8u * V.Size)) - 1;
  if (V.isConst())
    return V.ConstVal & Full;
  const MedOp *Op = Depth ? Def(V) : nullptr;
  if (!Op || !plain(*Op) || Op->Output.Size != V.Size)
    return Full;
  const auto Constant = [&](unsigned I) -> std::optional<uint64_t> {
    if (I >= Op->NumInputs || !Op->Inputs[I].isConst())
      return std::nullopt;
    return Op->Inputs[I].ConstVal;
  };
  switch (Op->Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
    return std::min(Full, largest(Op->Inputs[0], Def, Depth - 1));
  case NdOp::INT_AND: {
    uint64_t Bound = Full;
    for (unsigned I : {0u, 1u})
      Bound = std::min(Bound, largest(Op->Inputs[I], Def, Depth - 1));
    return Bound;
  }
  case NdOp::INT_RIGHT:
    if (const auto By = Constant(1); By && *By < 64)
      return largest(Op->Inputs[0], Def, Depth - 1) >> *By;
    return Full;
  case NdOp::INT_LEFT:
    if (const auto By = Constant(1); By && *By < 64) {
      const uint64_t Inner = largest(Op->Inputs[0], Def, Depth - 1);
      if (Inner <= (Full >> *By))
        return Inner << *By;
    }
    return Full;
  case NdOp::INT_ADD: {
    const uint64_t A = largest(Op->Inputs[0], Def, Depth - 1);
    const uint64_t B = largest(Op->Inputs[1], Def, Depth - 1);
    return A <= Full - B ? A + B : Full;
  }
  case NdOp::SUBBYTES:
    if (const auto At = Constant(1); At && *At == 0)
      return std::min(Full, largest(Op->Inputs[0], Def, Depth - 1));
    return Full;
  default:
    return Full;
  }
}

} // namespace

bool foldAVRStackAddress(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::INT_ADD || Op.NumInputs != 2 || Op.Output.Size != 4 ||
      !plain(Op))
    return false;
  const uint64_t StackPointer = avr::reg::SP;
  for (unsigned ConstantAt : {1u, 0u}) {
    const MedVar &Space = Op.Inputs[ConstantAt];
    if (!Space.isConst() || Space.Size != 4 ||
        Space.ConstVal < avr::reg::DataSpace ||
        Space.ConstVal - avr::reg::DataSpace >= 0x10000)
      continue;
    const MedOp *Widen = Def(Op.Inputs[1 - ConstantAt]);
    if (!Widen || !plain(*Widen) || Widen->Opcode != NdOp::INT_ZEXT ||
        Widen->NumInputs != 1 || Widen->Inputs[0].Size != 2)
      continue;
    // The 16-bit value, the stack pointer's low half moved by a constant.
    const auto LowHalf = [&](const MedVar &V) -> std::optional<MedVar> {
      const MedOp *Take = Def(V);
      if (!Take || !plain(*Take) || Take->Opcode != NdOp::SUBBYTES ||
          Take->NumInputs != 2 || !Take->Inputs[1].isConst() ||
          Take->Inputs[1].ConstVal != 0 || Take->Inputs[0].Size != 4)
        return std::nullopt;
      return Take->Inputs[0];
    };
    const auto Half = moved(Widen->Inputs[0], Def, LowHalf);
    if (!Half)
      continue;
    // The stack pointer, itself moved by a constant.
    const auto Pointer = [&](const MedVar &V) -> std::optional<MedVar> {
      if (V.Kind == MedVar::Reg && V.RegOff == StackPointer && V.Size == 4)
        return V;
      return std::nullopt;
    };
    const auto Stack = moved(Half->first, Def, Pointer);
    if (!Stack)
      continue;
    // The 16-bit value's own move wraps at 16 bits; the stack does not.
    const int64_t By =
        Stack->second +
        static_cast<int16_t>(static_cast<uint16_t>(Half->second)) +
        static_cast<int64_t>(Space.ConstVal - avr::reg::DataSpace);
    const MedVar Base = Stack->first;
    if (!By) {
      Op.Opcode = NdOp::COPY;
      Op.NumInputs = 1;
      Op.Inputs[0] = Base;
      return true;
    }
    Op.Inputs[0] = Base;
    Op.Inputs[1] = MedVar::makeConst(static_cast<uint64_t>(By) & 0xFFFFFFFF, 4,
                                     ConstantAddressProvenance::Scalar);
    return true;
  }
  return false;
}

void foldAVRIndexedDataAddresses(MedFunc &Func, Arch TheArch, int &NextVarId) {
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) -> Key {
    return {static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  std::map<Key, const MedOp *> Defs;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Output.isConst() && Op.Output.Size)
        Defs[KeyOf(Op.Output)] = &Op;
  const auto Def = [&](const MedVar &V) -> const MedOp * {
    if (V.isConst())
      return nullptr;
    const auto At = Defs.find(KeyOf(V));
    return At == Defs.end() ? nullptr : At->second;
  };
  struct Rewrite {
    size_t Block;
    size_t Op;
    MedVar Index;
    uint64_t Address;
  };
  // Every rewrite is found first: an insertion moves the operations the
  // definitions point to.
  std::vector<Rewrite> Rewrites;
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    const MedBlock &Block = Func.Blocks[B];
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode != NdOp::INT_ADD || Op.NumInputs != 2 ||
          Op.Output.Size != 4 || !plain(Op))
        continue;
      for (unsigned ConstantAt : {1u, 0u}) {
        const MedVar &Space = Op.Inputs[ConstantAt];
        if (!Space.isConst() || Space.ConstVal < avr::reg::DataSpace ||
            Space.ConstVal - avr::reg::DataSpace >= 0x10000)
          continue;
        const MedOp *Widen = Def(Op.Inputs[1 - ConstantAt]);
        if (!Widen || !plain(*Widen) || Widen->Opcode != NdOp::INT_ZEXT ||
            Widen->NumInputs != 1 || Widen->Inputs[0].Size != 2)
          continue;
        const MedOp *Sum = Def(Widen->Inputs[0]);
        if (!Sum || !plain(*Sum) ||
            (Sum->Opcode != NdOp::INT_ADD && Sum->Opcode != NdOp::INT_SUB) ||
            Sum->NumInputs != 2 || Sum->Output.Size != 2)
          continue;
        const bool Subtracts = Sum->Opcode == NdOp::INT_SUB;
        for (unsigned At : {1u, 0u}) {
          const MedVar &By = Sum->Inputs[At];
          const MedVar &Index = Sum->Inputs[1 - At];
          if (!By.isConst() || Index.isConst() || (Subtracts && At == 0))
            continue;
          // The 16-bit sum of the index and the constant, a subtracted one
          // added as its 16-bit negation, cannot wrap, and the address stays
          // in the data space.
          const uint64_t Step =
              (Subtracts ? 0x10000 - (By.ConstVal & 0xFFFF) : By.ConstVal) &
              0xFFFF;
          const uint64_t Address = Space.ConstVal + Step;
          if (largest(Index, Def) > 0xFFFF - Step ||
              Address - avr::reg::DataSpace >= 0x10000)
            continue;
          Rewrites.push_back({B, I, Index, Address});
          break;
        }
        break;
      }
    }
  }
  // From the last, so that each earlier position stays where it was.
  for (auto It = Rewrites.rbegin(); It != Rewrites.rend(); ++It) {
    MedBlock &Block = Func.Blocks[It->Block];
    MedOp &Op = Block.Ops[It->Op];
    MedVar Widened;
    Widened.Kind = MedVar::Temp;
    Widened.TheArch = TheArch;
    Widened.Id = NextVarId++;
    Widened.Size = 4;
    MedOp Widen;
    Widen.Opcode = NdOp::INT_ZEXT;
    Widen.Addr = Op.Addr;
    Widen.Output = Widened;
    Widen.addInput(It->Index);
    Op.NumInputs = 0;
    Op.addInput(Widened);
    Op.addInput(
        MedVar::makeConst(It->Address, 4, ConstantAddressProvenance::Address));
    Block.Ops.insert(Block.Ops.begin() + It->Op, std::move(Widen));
  }
}

} // namespace neverd
