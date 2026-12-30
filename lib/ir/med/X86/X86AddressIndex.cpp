//===- X86AddressIndex.cpp - Index words of x86 addresses ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86AddressIndex.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/X86/X86NativeMemory.h"

#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace neverd {
namespace {

using Key = std::tuple<int, int, uint64_t>;

Key keyOf(const MedVar &Value) {
  return {static_cast<int>(Value.Kind), Value.Id, Value.RegOff};
}

/// A word the function is entered with.
bool incoming(const MedVar &Value) {
  return (Value.Kind == MedVar::Param || Value.Kind == MedVar::Reg) &&
         Value.Id >= 0 && Value.SSAVer == 0;
}

bool x86(const MedVar &Value) {
  return Value.TheArch == Arch::X86 || Value.TheArch == Arch::X64;
}

/// The ordinary process address \p Op reads or writes memory at, as both
/// parameter-inference layers take it.
const MedVar *memoryAddress(const MedOp &Op) {
  if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE ||
       Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
       Op.Opcode == NdOp::ATOMIC_CMPXCHG) &&
      Op.NumInputs >= 1)
    return Op.MemoryAddressSpace == NdMemoryAddressSpace::Default
               ? &Op.Inputs[0]
               : nullptr;
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs >= 2 &&
      Op.Inputs[0].isConst() &&
      intrinsicSupportsMemoryAddressSpace(
          static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
      !isX86StringIntrinsic(static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
      Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
      !x86NativeMemoryHasSegmentOffset(Op))
    return &Op.Inputs[1];
  return nullptr;
}

// An index is an incoming x86 word in a sum. Check the terms themselves
// so mixed or standalone IR needs no architecture tag on the function.
bool hasIndexCandidate(const MedFunc &Func) {
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
          ((x86(Op.Inputs[0]) && incoming(Op.Inputs[0])) ||
           (x86(Op.Inputs[1]) && incoming(Op.Inputs[1]))))
        return true;
  return false;
}

} // namespace

std::vector<MedVar> x86AddressIndexValues(const MedFunc &Func) {
  if (!hasIndexCandidate(Func))
    return {};
  std::map<std::pair<int, int>, const MedOp *> Definitions;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Output.Id >= 0 && Op.Output.Size)
        Definitions[{Op.Output.Id, Op.Output.SSAVer}] = &Op;
  std::map<Key, MedVar> Words;
  // Words used as pointers on their own, the bases of the pairs, and the
  // words added to an address the code holds as a constant.
  std::set<Key> Pointers, Bases, Offsets;
  std::vector<std::pair<Key, Key>> Pairs;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if ((Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::INDIR_CALL) &&
          Op.NumInputs >= 1 && incoming(Op.Inputs[0]))
        Pointers.insert(keyOf(Op.Inputs[0]));
      const MedVar *Address = memoryAddress(Op);
      if (!Address)
        continue;
      if (incoming(*Address)) {
        Pointers.insert(keyOf(*Address));
        continue;
      }
      if (Address->Kind != MedVar::Temp || Address->Id < 0)
        continue;
      // The sum the access reads through, past the copies of it.
      auto It = Definitions.find({Address->Id, Address->SSAVer});
      for (size_t Copies = 0;
           Copies < Definitions.size() && It != Definitions.end() &&
           It->second->Opcode == NdOp::COPY && It->second->NumInputs == 1 &&
           It->second->Inputs[0].Kind == MedVar::Temp;
           ++Copies)
        It = Definitions.find(
            {It->second->Inputs[0].Id, It->second->Inputs[0].SSAVer});
      if (It == Definitions.end() || It->second->Opcode != NdOp::INT_ADD ||
          It->second->NumInputs != 2)
        continue;
      const MedOp &Add = *It->second;
      const MedVar &Base = Add.Inputs[0], &Index = Add.Inputs[1];
      // The constant a term is, written out or copied into the register or
      // temporary the instruction adds.
      const auto Constant = [&](const MedVar &Term) -> const MedVar * {
        if (Term.isConst())
          return &Term;
        const auto Def = Definitions.find({Term.Id, Term.SSAVer});
        return Def != Definitions.end() && Def->second->Output == Term &&
                       Def->second->Opcode == NdOp::COPY &&
                       Def->second->NumInputs == 1 &&
                       Def->second->Inputs[0].isConst()
                   ? &Def->second->Inputs[0]
                   : nullptr;
      };
      // A constant address is what the access is based on, and the word
      // added to it the offset into that object. A number is a displacement
      // from what the word points to.
      const auto WithConstant = [&](const MedVar &Word, const MedVar &Fixed) {
        if (!isAddressProvenance(Fixed.Provenance)) {
          Pointers.insert(keyOf(Word));
        } else if (x86(Word)) {
          Words.emplace(keyOf(Word), Word);
          Offsets.insert(keyOf(Word));
        }
      };
      if (const MedVar *Fixed = Constant(Index); Fixed && incoming(Base)) {
        WithConstant(Base, *Fixed);
        continue;
      }
      if (const MedVar *Fixed = Constant(Base); Fixed && incoming(Index)) {
        WithConstant(Index, *Fixed);
        continue;
      }
      // The access's own sum: the instruction computes it where it reads
      // or writes, its base first.
      if (Add.Addr != Op.Addr || !incoming(Base) || !incoming(Index) ||
          !x86(Base) || keyOf(Base) == keyOf(Index))
        continue;
      Words.emplace(keyOf(Base), Base);
      Words.emplace(keyOf(Index), Index);
      Bases.insert(keyOf(Base));
      Pairs.emplace_back(keyOf(Base), keyOf(Index));
    }
  std::vector<MedVar> Indices;
  std::set<Key> Listed;
  for (const auto &[Base, Index] : Pairs) {
    // Where only the index is a pointer on its own, the base is its offset.
    const Key &Offset =
        Pointers.count(Index) && !Pointers.count(Base) ? Base : Index;
    if (Pointers.count(Offset) || (Offset == Index && Bases.count(Offset)) ||
        !Listed.insert(Offset).second)
      continue;
    Indices.push_back(Words.at(Offset));
  }
  for (const Key &Offset : Offsets)
    if (!Pointers.count(Offset) && Listed.insert(Offset).second)
      Indices.push_back(Words.at(Offset));
  return Indices;
}

} // namespace neverd
