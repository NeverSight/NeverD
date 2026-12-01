//===- FastAArch64Intrinsics.cpp - AArch64 intrinsics as operations ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The AArch64 lifter writes some instructions as intrinsics that carry the
/// instruction word, because their exact meaning depends on features of the
/// machine. Two kinds are plain operations for reading: a load or store
/// whose address is a base plus a register or an offset from the word, and
/// the signing, authenticating and stripping of a pointer, which leave the
/// pointer what it was wherever the program goes on.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/AArch64/AArch64AddressMemory.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include <optional>

using namespace neverd;
using namespace neverd::fast;

IntrinsicMeaning neverd::fast::readAArch64Intrinsic(ValueGraph &Values,
                                                    const IntrinsicUse &Use) {
  IntrinsicMeaning Meaning;
  const auto Id = static_cast<Intrinsic>(Use.Which);
  if (isAArch64PAuthIntrinsic(Id)) {
    // The pointer, then what it is signed against.
    if (Use.Operands.empty() ||
        Values.node(Use.Operands.front()).Size != Use.OutputBytes)
      return Meaning;
    Meaning.Kind = IntrinsicMeaning::IsValue;
    Meaning.V = Use.Operands.front();
    Meaning.LeavesOutSigning = true;
    return Meaning;
  }
  if (!isAArch64AddressMemoryIntrinsic(Id) ||
      isAArch64AddressVectorIntrinsic(Id))
    return Meaning;
  // The base, the index register, the word and, for a store, the value.
  const bool Store = isAArch64AddressStoreIntrinsic(Id);
  if (Use.Operands.size() != aarch64AddressMemoryOperandCount(Id))
    return Meaning;
  const std::optional<uint64_t> Word =
      Values.asConstant(Use.Operands[kAddressMemoryWordOperand]);
  if (!Word)
    return Meaning;
  const std::optional<AArch64AddressMemoryInstruction> Instruction =
      aarch64AddressMemoryInstruction(*Word);
  if (!Instruction || Instruction->isVector() || Instruction->isLoad() == Store)
    return Meaning;
  const AArch64AddressMemoryOperation Operation = Instruction->operation();
  const Value Base = Use.Operands[kAddressMemoryBaseOperand];
  if (Values.node(Base).Size != kAddressMemoryPointerBytes)
    return Meaning;
  Value Offset;
  if (Instruction->hasRegisterIndex()) {
    // A narrow index widens with zeros or with its sign, as the word says.
    Value Index = Use.Operands[kAddressMemoryIndexOperand];
    const unsigned IndexBytes = Values.node(Index).Size;
    if (IndexBytes != Instruction->indexBytes())
      return Meaning;
    if (IndexBytes < kAddressMemoryPointerBytes)
      Index = Values.operation((*Word & kAddressMemorySignedIndexBit)
                                   ? NdOp::INT_SEXT
                                   : NdOp::INT_ZEXT,
                               kAddressMemoryPointerBytes, Index);
    Offset = Instruction->indexShift()
                 ? Values.operation(NdOp::INT_LEFT, kAddressMemoryPointerBytes,
                                    Index,
                                    Values.constant(Instruction->indexShift(),
                                                    kAddressMemoryPointerBytes))
                 : Index;
  } else {
    Offset = Values.constant(Instruction->addressOffset(0),
                             kAddressMemoryPointerBytes);
  }
  Meaning.Address =
      Values.operation(NdOp::INT_ADD, kAddressMemoryPointerBytes, Base, Offset);
  Meaning.AccessBytes = static_cast<uint8_t>(Operation.AccessBytes);
  if (Store) {
    const Value Stored = Use.Operands[kAddressMemoryDataOperand];
    if (Values.node(Stored).Size < Operation.AccessBytes)
      return IntrinsicMeaning();
    Meaning.Kind = IntrinsicMeaning::IsStore;
    Meaning.V = Values.bytes(Stored, 0, Operation.AccessBytes);
    return Meaning;
  }
  Meaning.Kind = IntrinsicMeaning::IsLoad;
  Meaning.Signed = Operation.Signed;
  return Meaning;
}
