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
/// A relative table can also select elements of a separate array. Recover
/// that array when every reachable offset has the same progression.
///
//===----------------------------------------------------------------------===//

#include "IndexedMemory.h"

#include "../pass/MedScalarBounds.h"
#include "InsertPending.h"

#include "neverd/Limits.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFIndexedData.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/CheckedArithmetic.h"
#include "llvm/Support/MathExtras.h"

#include <functional>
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

enum class AccessKind { Section, ReadOnly, Relative, Indirect };

struct NativeOffset {
  AArch64AddressMemoryInstruction Instruction;
  unsigned Operand;
};

struct Selection {
  MedVar Condition;
  va_t Alternative;
};

struct AccessPath {
  va_t Anchor;
  va_t Bias;
  va_t Owner;
  const MedVar *Index;
  AccessKind Kind;
  std::optional<NativeOffset> Native = std::nullopt;
  std::optional<Selection> Choice = std::nullopt;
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

  bool isPointerSum(const MedOp &Op) const {
    return Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
           Op.Output.Size == Width && Op.Inputs[0].Size == Width &&
           Op.Inputs[1].Size == Width && plain(Op);
  }

  const MedOp *sumOf(const MedVar &V) const {
    const MedOp *Sum = V.isConst() ? nullptr : Def(V);
    return Sum && isPointerSum(*Sum) ? Sum : nullptr;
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
          return AccessPath{*Word, Bias, InvalidVA, &Index,
                            AccessKind::Section};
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
                          ReadOnly ? AccessKind::ReadOnly
                                   : AccessKind::Section};
    }
    return std::nullopt;
  }

  // Table + sext32(load32(Table + 4 * Index)). Both addresses must
  // identify the same table, including its address space and owner.
  std::optional<AccessPath> relative(const MedBlock &Block,
                                     const MedOp &Op) const {
    if (Op.NumInputs != 2 || Op.Output.Size != Width ||
        Op.Inputs[0].Size != Width || Op.Inputs[1].Size != Width || !plain(Op))
      return std::nullopt;
    const unsigned Side = copied(Op.Inputs[0]).isConst() ? 0 : 1;
    const auto &Table = copied(Op.Inputs[Side]);
    if (!Table.isConst() || Op.Inputs[1 - Side].isConst() ||
        (Table.Provenance != ConstantAddressProvenance::Address &&
         !isDataAddressProvenance(Table.Provenance)))
      return std::nullopt;
    const auto *Extend = Def(Op.Inputs[1 - Side]);
    constexpr unsigned Word = sizeof(int32_t);
    if (!Extend || Extend->Opcode != NdOp::INT_SEXT ||
        Extend->Output.Size != Width || Extend->NumInputs != 1 ||
        Extend->Inputs[0].Size != Word || Extend->Inputs[0].isConst() ||
        !plain(*Extend))
      return std::nullopt;
    const auto *Load = Def(Extend->Inputs[0]);
    const std::less<const MedOp *> Before;
    if (!Load || Load->Output.Size != Word || !plain(*Load) ||
        Before(Load, Block.Ops.data()) || !Before(Load, &Op))
      return std::nullopt;
    if (Image.Arch == Arch::AArch64 && Load->Opcode == NdOp::INTRINSIC &&
        aarch64AddressMemoryMedShapeIsValid(*Load)) {
      const auto Insn = aarch64AddressMemoryInstruction(
          Load->Inputs[kAddressMemoryWordOperand + 1].ConstVal);
      const auto &Base = copied(Load->Inputs[kAddressMemoryBaseOperand + 1]);
      const auto &Index = Load->Inputs[kAddressMemoryIndexOperand + 1];
      if (!Insn || !Insn->isLoad() || !Insn->hasRegisterIndex() ||
          Insn->isVector() || Insn->stackBase() ||
          Insn->accessBytes() != Word ||
          Insn->indexShift() != llvm::Log2_32(Word) || !(Base == Table) ||
          Index.isConst() || Index.Id < 0)
        return std::nullopt;
      return AccessPath{Table.ConstVal,       0,
                        Table.AddressOwnerVA, &Index,
                        AccessKind::Relative, NativeOffset{*Insn, 1 - Side}};
    }
    if (Load->Opcode != NdOp::LOAD || Load->NumInputs != 1 ||
        Load->Inputs[0].Size != Width)
      return std::nullopt;
    const auto *Sum = sumOf(Load->Inputs[0]);
    if (!Sum)
      return std::nullopt;
    const unsigned Base = copied(Sum->Inputs[0]).isConst() ? 0 : 1;
    const auto &Offset = Sum->Inputs[1 - Base];
    if (!(copied(Sum->Inputs[Base]) == Table) || Offset.isConst())
      return std::nullopt;
    const auto *Scale = Def(Offset);
    if (!Scale || Scale->Output.Size != Width || Scale->NumInputs != 2 ||
        !plain(*Scale))
      return std::nullopt;
    const auto &Index = Scale->Inputs[0];
    const auto &Amount = Scale->Inputs[1];
    if (Index.Size != Width || Index.isConst() || Index.Id < 0 ||
        !Amount.isConst() || isAddressProvenance(Amount.Provenance) ||
        !((Scale->Opcode == NdOp::INT_MULT && Amount.Size == Width &&
           Amount.ConstVal == Word) ||
          (Scale->Opcode == NdOp::INT_LEFT &&
           Amount.ConstVal == llvm::Log2_32(Word))))
      return std::nullopt;
    return AccessPath{Table.ConstVal, 0, Table.AddressOwnerVA, &Index,
                      AccessKind::Relative};
  }

  bool wideMIPSWord(const MedVar &V) const {
    return V.Size == 8 && hasMIPS32BitAddressIn64BitGPR(Image.Arch);
  }

  // A wide GPR can name an ELF32 object only through a full signed
  // word. In particular, matching just its low 32 bits is insufficient.
  std::optional<va_t> scalarAddress(const MedVar &Input, unsigned Size) const {
    const auto &V = copied(Input);
    if (!V.isConst() || V.Size != Size ||
        V.Provenance != ConstantAddressProvenance::Scalar)
      return std::nullopt;
    if (Size == Width)
      return V.ConstVal <= MaxVA ? std::optional<va_t>(V.ConstVal)
                                 : std::nullopt;
    if (!wideMIPSWord(V) ||
        uint64_t(llvm::SignExtend64<32>(V.ConstVal)) != V.ConstVal)
      return std::nullopt;
    return uint32_t(V.ConstVal);
  }

  // Change only the memory operand. Other users can observe the integer
  // from the same sum or loaded word. On n32 the incoming address still
  // has to be the sign extension of a word.
  std::optional<AccessPath> fixedAddress(const MedVar &Address) const {
    const bool Extended = Address.Size != Width;
    if (!Image.numbersAreAddresses() || (Extended && !wideMIPSWord(Address)))
      return std::nullopt;
    if (Extended) {
      if (const auto Word = scalarAddress(Address, Address.Size))
        return AccessPath{*Word, 0, InvalidVA, nullptr, AccessKind::Section};
      if (!isMIPSN32(Image.Arch))
        return std::nullopt;
    }
    const auto SourceOf = [&](const MedVar &Input) -> const MedOp * {
      const auto &V = copied(Input);
      if (V.isConst() || V.Id < 0)
        return nullptr;
      const auto *Op = Def(V);
      return Op && plain(*Op) && Op->Output == V ? Op : nullptr;
    };
    const auto *Source = SourceOf(Address);
    // A zero displacement can still be explicit at this point.
    if (Source && Source->Opcode == NdOp::INT_ADD && Source->NumInputs == 2 &&
        Source->Inputs[0].Size == Address.Size &&
        Source->Inputs[1].Size == Address.Size && Source->Inputs[1].isConst() &&
        !Source->Inputs[1].ConstVal &&
        !isAddressProvenance(Source->Inputs[1].Provenance))
      Source = SourceOf(Source->Inputs[0]);
    if (isMIPS(Image.Arch) && Source && Source->Opcode == NdOp::SELECT &&
        Source->Output.Size == Address.Size && Source->NumInputs == 3 &&
        Source->Inputs[0].Size == 1) {
      const auto Left = scalarAddress(Source->Inputs[1], Address.Size);
      const auto Right = scalarAddress(Source->Inputs[2], Address.Size);
      if (!Left || !Right)
        return std::nullopt;
      AccessPath Path{*Left, 0, InvalidVA, nullptr, AccessKind::Section};
      Path.Choice = Selection{Source->Inputs[0], *Right};
      return Path;
    }
    if (Extended) {
      if (!Source || Source->Opcode != NdOp::INT_SEXT ||
          Source->NumInputs != 1 || Source->Inputs[0].Size != Width)
        return std::nullopt;
      Source = SourceOf(Source->Inputs[0]);
    }
    // A linked MIPS load or store can encode a zero displacement after
    // forming the whole array base with LUI and ADDIU. The address use,
    // the index bound and the storage extent together identify the array.
    if (isMIPS(Image.Arch) && Source && isPointerSum(*Source))
      for (unsigned Side : {0U, 1U}) {
        const auto Base = scalarAddress(Source->Inputs[Side], Width);
        const auto &Index = copied(Source->Inputs[1 - Side]);
        if (Base && *Base && !Index.isConst() && Index.Id >= 0 &&
            Image.getSectionFor(*Base))
          return AccessPath{*Base, 0, InvalidVA, &Index, AccessKind::Section};
      }
    // Do not follow a narrower read or an index that could change
    // which word supplies an indirect address.
    if (!Source || Source->Opcode != NdOp::LOAD || Source->NumInputs != 1 ||
        Source->Output.Size != Width || Source->Inputs[0].Size != Address.Size)
      return std::nullopt;
    const auto &Slot = copied(Source->Inputs[0]);
    if (!Slot.isConst() ||
        Slot.Provenance == ConstantAddressProvenance::CodeAddress ||
        Slot.Provenance == ConstantAddressProvenance::AddressFragment)
      return std::nullopt;
    return AccessPath{Slot.ConstVal, 0, Slot.AddressOwnerVA, nullptr,
                      AccessKind::Indirect};
  }

  std::optional<AccessPath> match(const MedVar &V, bool Load) const {
    const auto &Ptr = copied(V);
    const MedOp *Sum = sumOf(Ptr);
    if (!Sum) {
      if (const auto Word = literal(Ptr))
        return AccessPath{*Word, 0, InvalidVA, nullptr, AccessKind::Section};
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
        return AccessPath{*Word, Bias.ConstVal, InvalidVA, nullptr,
                          AccessKind::Section};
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
  AccessKind Kind;
  std::optional<NativeOffset> Native = std::nullopt;
  std::optional<Selection> Choice = std::nullopt;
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
  llvm::SmallVector<const MedBlock *, 4> At;
  const bool CanReadOffsets = Width == sizeof(uint64_t) && !Func.SkippedSSA &&
                              supportsImmutableImageReads(Image);
  for (MedBlock &Block : Func.Blocks) {
    bool HasOffset = false;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      const bool Load = Op.Opcode == NdOp::LOAD && Op.NumInputs == 1;
      const bool Store = Op.Opcode == NdOp::STORE && Op.NumInputs == 2;
      if (CanReadOffsets && Op.Opcode == NdOp::INT_SEXT && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == sizeof(int32_t) && Op.Output.Size == Width)
        HasOffset = true;
      const bool Relative = HasOffset && Op.Opcode == NdOp::INT_ADD;
      if (!Relative &&
          ((!Load && !Store) || !plain(Op) ||
           (Op.Inputs[0].isConst() && !Matcher.wideMIPSWord(Op.Inputs[0]))))
        continue;
      std::optional<AccessPath> A;
      if (Relative)
        A = Matcher.relative(Block, Op);
      else {
        if (Op.Inputs[0].Size == Width)
          A = Matcher.match(Op.Inputs[0], Load);
        if (!A && !Func.SkippedSSA)
          A = Matcher.fixedAddress(Op.Inputs[0]);
      }
      if (!A || A->Anchor > Matcher.MaxVA - A->Bias)
        continue;
      std::optional<size_t> Index;
      if (A->Index) {
        Index = Indices.size();
        Indices.push_back(*A->Index);
        At.push_back(A->Kind == AccessKind::Relative ? &Block : nullptr);
      }
      Uses.push_back({&Block, I, A->Anchor, A->Anchor + A->Bias, A->Owner,
                      Index, A->Kind, A->Native, A->Choice});
    }
  }
  if (Uses.empty())
    return;

  const ELFIndexedData LocalData(Image);
  const auto &Data = SharedData ? *SharedData : LocalData;
  std::vector<std::optional<uint64_t>> Bounds;
  if (!Indices.empty())
    Bounds = unsignedScalarUpperBounds(Func, Image, Indices, At);
  // Finish SSA queries before moving definitions. Keep other uses of
  // the original anchor, index and loaded distance intact.
  uint64_t Remaining = limits::kMaxRelativeTableSpanBytes;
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
      if (R.Index && !Bounds[*R.Index])
        continue;
      const uint64_t Last = R.Index ? *Bounds[*R.Index] : 0;
      const auto Insert = [&](NdOp Opcode, unsigned Bytes,
                              llvm::ArrayRef<MedVar> Inputs) {
        auto &New = Pending.emplace_back(AddressOp{R.Position, {}}).Op;
        New.Opcode = Opcode;
        New.Addr = Op.Addr;
        New.Output.Kind = MedVar::Temp;
        New.Output.TheArch = Image.Arch;
        New.Output.Size = Bytes;
        New.Output.Id = NextVarId++;
        for (const auto &Input : Inputs)
          New.addInput(Input);
        return New.Output;
      };
      if (R.Kind == AccessKind::Relative) {
        const auto Count = llvm::checkedAddUnsigned(Last, uint64_t(1));
        if (!Count || *Count > Remaining / sizeof(int32_t) ||
            (R.Native && !R.Native->Instruction.controlIndependentAddressRange(
                             R.Address, Last)))
          continue;
        Remaining -= *Count * sizeof(int32_t);
        const auto Rows = Data.relativeArray(R.Address, *Count, R.Owner);
        if (!Rows || InDispatchTable(R.Address, *Count * sizeof(int32_t)) ||
            InDispatchTable(Rows->Base, *Count * Rows->Stride))
          continue;
        // Preserve the native register-offset read and its control and
        // fault behavior. Only remove the distance between the two image
        // objects from the sign-extended value it returned.
        const auto Scalar = [&](uint64_t V) {
          return MedVar::makeConst(V, Width, ConstantAddressProvenance::Scalar);
        };
        const auto Offset =
            R.Native ? Insert(NdOp::INT_SUB, Width,
                              {Op.Inputs[R.Native->Operand],
                               Scalar(Rows->Base - R.Address)})
                     : Insert(NdOp::INT_MULT, Width,
                              {Indices[*R.Index], Scalar(Rows->Stride)});
        Op.Inputs[0] = MedVar::makeConst(Rows->Base, Width,
                                         ConstantAddressProvenance::DataAddress,
                                         Rows->Owner);
        Op.Inputs[1] = Offset;
        continue;
      }
      const unsigned Size =
          Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
      if (!Size)
        continue;
      if (R.Kind == AccessKind::Indirect) {
        const auto Target = Data.initialDataTarget(R.Address, Size, R.Owner);
        if (!Target || InDispatchTable(R.Address, Width) ||
            InDispatchTable(Target->Address, Size))
          continue;
        // Keep the original load and all integer users. Only translate
        // the initial address at the dereference, and only when the word
        // still holds it. A runtime store can have supplied another value.
        const auto Raw = Op.Inputs[0];
        const auto Bits =
            Raw.Size == Width
                ? Target->Address
                : uint64_t(llvm::SignExtend64<32>(Target->Address));
        const auto Number = MedVar::makeConst(
            Bits, Raw.Size, ConstantAddressProvenance::Scalar);
        auto Pointer = MedVar::makeConst(Target->Address, Width,
                                         ConstantAddressProvenance::DataAddress,
                                         Target->Owner);
        if (Raw.Size != Width)
          Pointer = Insert(NdOp::INT_SEXT, Raw.Size, {Pointer});
        const auto Same = Insert(NdOp::INT_EQUAL, 1, {Raw, Number});
        Op.Inputs[0] = Insert(NdOp::SELECT, Raw.Size, {Same, Pointer, Raw});
        continue;
      }
      const auto Span = llvm::checkedAddUnsigned(Last, uint64_t(Size));
      if (!Span || *Span - 1 > Matcher.MaxVA - R.Address)
        continue;
      const auto Owner =
          R.Kind == AccessKind::ReadOnly
              ? Data.readOnlyOwner(R.Address, *Span)
              : Data.sectionAnchorOwner(R.Anchor, R.Address, *Span, R.Owner);
      if (!Owner || InDispatchTable(R.Anchor, 1) ||
          InDispatchTable(R.Address, *Span))
        continue;
      const auto Base = MedVar::makeConst(
          R.Address, Width, ConstantAddressProvenance::DataAddress, *Owner);
      // Rebuild the choice at the access only when both complete ranges
      // identify storage. Neither integer arm changes for other users.
      auto Pointer = Base;
      if (R.Choice) {
        const auto Other = R.Choice->Alternative;
        const auto AlternativeOwner =
            Data.sectionAnchorOwner(Other, Other, Size, InvalidVA);
        if (!AlternativeOwner || InDispatchTable(Other, Size))
          continue;
        const auto Alternative = MedVar::makeConst(
            Other, Width, ConstantAddressProvenance::DataAddress,
            *AlternativeOwner);
        Pointer = Insert(NdOp::SELECT, Width,
                         {R.Choice->Condition, Base, Alternative});
      } else if (R.Index)
        Pointer = Insert(NdOp::INT_ADD, Width, {Base, Indices[*R.Index]});
      if ((R.Index || R.Choice) && Op.Inputs[0].Size != Width)
        Pointer = Insert(NdOp::INT_SEXT, Op.Inputs[0].Size, {Pointer});
      Op.Inputs[0] = Pointer;
    }
    insertPending(Block.Ops, Pending, &AddressOp::Position);
  }
}

} // namespace neverd
