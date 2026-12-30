//===- IndexedMemory.cpp - Indexed ELF memory addresses ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A compiler can address several objects from one section anchor. The
/// address of an access is (anchor + index) + displacement, even when
/// the first addition is shared with another use of the anchor.
///
//===----------------------------------------------------------------------===//

#include "IndexedMemory.h"

#include "../pass/MedScalarBounds.h"
#include "InsertPending.h"

#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFIndexedData.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/CheckedArithmetic.h"
#include "llvm/Support/MathExtras.h"

#include <optional>
#include <vector>

namespace neverd {
namespace {
bool plain(const MedOp &Op) {
  return !Op.Dead && Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
         !Op.SourceCallHint && Op.IntrinsicOutputs.empty() &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
}

struct AccessPath {
  va_t Anchor;
  va_t Bias;
  va_t Owner;
  const MedVar *Index;
  bool ReadOnly;
};

struct AddressMatcher {
  const BinaryImage &Image;
  llvm::function_ref<const MedOp *(const MedVar &)> Def;
  const unsigned Width = Image.getPointerSize();
  const uint64_t MaxVA = llvm::maskTrailingOnes<uint64_t>(Width * 8);
  const bool FixedARM = Image.Arch == Arch::ARM && Image.numbersAreAddresses();
  const bool RISCV = isRISCV(Image.Arch) && !Image.IsRelocatable;
  const MedVar &copied(const MedVar &V) const {
    if (!V.isConst())
      if (const MedOp *D = Def(V); D && D->Opcode == NdOp::COPY &&
                                   D->NumInputs == 1 &&
                                   D->Inputs[0].Size == V.Size && plain(*D))
        return D->Inputs[0];
    return V;
  }

  const MedOp *sumOf(const MedVar &V) const {
    const MedOp *Sum = V.isConst() ? nullptr : Def(V);
    if (!Sum || Sum->Opcode != NdOp::INT_ADD || Sum->NumInputs != 2 ||
        Sum->Output.Size != Width || Sum->Inputs[0].Size != Width ||
        Sum->Inputs[1].Size != Width || !plain(*Sum))
      return nullptr;
    return Sum;
  }

  // An ARM absolute address may still be a load from a literal island.
  // Authenticate the pool entry without changing the load's numeric users.
  std::optional<va_t> literal(const MedVar &V) const {
    const MedOp *Load = FixedARM && !V.isConst() ? Def(V) : nullptr;
    if (!Load || Load->Opcode != NdOp::LOAD || Load->NumInputs != 1 ||
        Load->Output.Size != Width || Load->Inputs[0].Size != Width ||
        !plain(*Load))
      return std::nullopt;
    const auto &Place = copied(Load->Inputs[0]);
    return Place.isConst()
               ? Image.readImmutableARMLiteral(Place.ConstVal, Width)
               : std::nullopt;
  }

  // A linked RISC-V LUI/ADDI can denote a number or an absolute table.
  // For other sums, integer constants can name storage only where the
  // image loads at its link address. The memory access must still fit.

  std::optional<AccessPath> indexed(const MedOp &Sum, uint64_t Bias,
                                    bool Load) const {
    if (!Bias && !FixedARM && !(RISCV && Load))
      return std::nullopt;
    for (unsigned Side : {0U, 1U}) {
      const auto &Base = copied(Sum.Inputs[Side]);
      const auto &Index = copied(Sum.Inputs[1 - Side]);
      if (Index.isConst() || Index.Id < 0)
        continue;
      if (!Base.isConst()) {
        if (const auto Word = literal(Base))
          return AccessPath{*Word, Bias, InvalidVA, &Index, false};
        continue;
      }
      const bool Scalar = Base.Provenance == ConstantAddressProvenance::Scalar;
      const bool ReadOnly = !Bias && RISCV && Load && Scalar &&
                            Image.hasObjectDataProvenance(Base.ConstVal);
      const bool Exact =
          Base.Provenance == ConstantAddressProvenance::Address ||
          isDataAddressProvenance(Base.Provenance);
      if (ReadOnly ||
          (Bias && (Exact || (Scalar && Image.numbersAreAddresses()))))
        return AccessPath{Base.ConstVal, Bias, Base.AddressOwnerVA, &Index,
                          ReadOnly};
    }
    return std::nullopt;
  }

  std::optional<AccessPath> match(const MedVar &V, bool Load) const {
    const auto &Ptr = copied(V);
    const MedOp *Sum = sumOf(Ptr);
    if (!Sum) {
      if (const auto Word = literal(Ptr))
        return AccessPath{*Word, 0, InvalidVA, nullptr, false};
      return std::nullopt;
    }
    for (unsigned Side : {0U, 1U}) {
      const auto &Bias = copied(Sum->Inputs[Side]);
      if (!Bias.isConst() ||
          Bias.Provenance != ConstantAddressProvenance::Scalar ||
          !Bias.ConstVal || Bias.ConstVal > MaxVA)
        continue;
      const auto &Inner = copied(Sum->Inputs[1 - Side]);
      if (const auto *Nested = sumOf(Inner)) {
        if (const auto Address = indexed(*Nested, Bias.ConstVal, Load))
          return Address;
      } else if (const auto Word = literal(Inner)) {
        return AccessPath{*Word, Bias.ConstVal, InvalidVA, nullptr, false};
      }
    }
    return indexed(*Sum, 0, Load);
  }
};

struct Access {
  MedBlock *Block;
  size_t Position;
  va_t Anchor;
  va_t Address;
  va_t Owner;
  std::optional<size_t> Index;
  bool ReadOnly;
};
} // namespace

void recoverIndexedMemory(
    MedFunc &Func, const BinaryImage &Image, const ELFIndexedData *SharedData,
    int &NextVarId, llvm::function_ref<const MedOp *(const MedVar &)> Def,
    llvm::function_ref<bool(va_t, uint64_t)> InDispatchTable) {
  AddressMatcher Matcher{Image, Def};
  const unsigned Width = Matcher.Width;
  llvm::SmallVector<Access, 4> Uses;
  llvm::SmallVector<MedVar, 4> Indices;
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      const bool Load = Op.Opcode == NdOp::LOAD && Op.NumInputs == 1;
      const bool Store = Op.Opcode == NdOp::STORE && Op.NumInputs == 2;
      if ((!Load && !Store) || !plain(Op) || Op.Inputs[0].Size != Width ||
          Op.Inputs[0].isConst())
        continue;
      const auto A = Matcher.match(Op.Inputs[0], Load);
      if (!A || A->Anchor > Matcher.MaxVA - A->Bias)
        continue;
      std::optional<size_t> Index;
      if (A->Index) {
        Index = Indices.size();
        Indices.push_back(*A->Index);
      }
      Uses.push_back({&Block, I, A->Anchor, A->Anchor + A->Bias, A->Owner,
                      Index, A->ReadOnly});
    }
  if (Uses.empty())
    return;

  const ELFIndexedData LocalData(Image);
  const auto &Data = SharedData ? *SharedData : LocalData;
  std::vector<std::optional<uint64_t>> Bounds;
  if (!Indices.empty())
    Bounds = unsignedScalarUpperBounds(Func, Image, Indices);
  // Rebase only the memory operand. Numeric uses of the original sums
  // retain the machine bits. Finish SSA queries before moving definitions.
  struct AddressOp {
    size_t Position;
    MedOp Op;
  };
  std::vector<AddressOp> Pending;
  for (size_t I = 0; I < Uses.size();) {
    MedBlock &Block = *Uses[I].Block;
    Pending.clear();
    for (; I < Uses.size() && Uses[I].Block == &Block; ++I) {
      const auto &R = Uses[I];
      MedOp &Op = Block.Ops[R.Position];
      const unsigned Size =
          Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
      if (!Size || (R.Index && !Bounds[*R.Index]))
        continue;
      const uint64_t Last = R.Index ? *Bounds[*R.Index] : 0;
      const auto Span = llvm::checkedAddUnsigned(Last, uint64_t(Size));
      if (!Span || *Span - 1 > Matcher.MaxVA - R.Address)
        continue;
      const auto Owner =
          R.ReadOnly
              ? Data.readOnlyOwner(R.Address, *Span)
              : Data.sectionAnchorOwner(R.Anchor, R.Address, *Span, R.Owner);
      if (!Owner || InDispatchTable(R.Anchor, 1) ||
          InDispatchTable(R.Address, *Span))
        continue;
      const auto Base = MedVar::makeConst(
          R.Address, Width, ConstantAddressProvenance::DataAddress, *Owner);
      if (!R.Index) {
        Op.Inputs[0] = Base;
        continue;
      }
      auto &Address = Pending.emplace_back(AddressOp{R.Position, {}}).Op;
      Address.Opcode = NdOp::INT_ADD;
      Address.Addr = Op.Addr;
      Address.Output.Kind = MedVar::Temp;
      Address.Output.TheArch = Image.Arch;
      Address.Output.Size = Width;
      Address.Output.Id = NextVarId++;
      Address.addInput(Base);
      Address.addInput(Indices[*R.Index]);
      Op.Inputs[0] = Address.Output;
    }
    insertPending(Block.Ops, Pending, &AddressOp::Position);
  }
}

} // namespace neverd
