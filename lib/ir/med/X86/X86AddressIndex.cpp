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

} // namespace

std::vector<MedVar> x86AddressIndexValues(const MedFunc &Func) {
  std::map<std::pair<int, int>, const MedOp *> Definitions;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Output.Id >= 0 && Op.Output.Size)
        Definitions[{Op.Output.Id, Op.Output.SSAVer}] = &Op;
  std::map<Key, MedVar> Words;
  // Words used as pointers on their own, and the bases of the pairs.
  std::set<Key> Pointers, Bases;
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
      const auto It = Definitions.find({Address->Id, Address->SSAVer});
      if (It == Definitions.end() || It->second->Opcode != NdOp::INT_ADD ||
          It->second->NumInputs != 2)
        continue;
      const MedOp &Add = *It->second;
      const MedVar &Base = Add.Inputs[0], &Index = Add.Inputs[1];
      if (incoming(Base) && Index.isConst()) {
        Pointers.insert(keyOf(Base));
        continue;
      }
      if (incoming(Index) && Base.isConst()) {
        Pointers.insert(keyOf(Index));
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
  return Indices;
}

} // namespace neverd
