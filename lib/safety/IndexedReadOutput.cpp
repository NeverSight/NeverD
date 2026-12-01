//===- IndexedReadOutput.cpp - Byte coverage at an indexed load -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "IndexedReadOutput.h"

#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

using namespace neverd;
using namespace neverd::safety::detail;

namespace {

std::optional<Intrinsic> intrinsicID(const MedOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
      Op.NumInputs > Op.Inputs.size() || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != sizeof(Intrinsic) ||
      Op.Inputs[0].ConstVal >= uint64_t(Intrinsic::_Count))
    return std::nullopt;
  return static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
}

std::optional<mips::MergeTransfer> partialStore(const MedOp &Op, Arch Target) {
  if (!isMIPS(Target))
    return std::nullopt;
  const auto Id = intrinsicID(Op);
  const auto Part = Id ? mips::mergeStore(*Id) : std::nullopt;
  return Part && mipsScalarMedShapeIsValid(Op, Target) ? Part : std::nullopt;
}

using Range = IndexedReadBlock::Range;

// Inclusive byte intervals. Only uncovered bytes are retained. A store can
// cover the middle of a hole before earlier stores cover its two ends.
void cover(llvm::SmallVectorImpl<Range> &Holes, Range Store) {
  for (size_t I = Holes.size(); I-- > 0;) {
    const Range Hole = Holes[I];
    if (Store.Max < Hole.Min || Hole.Max < Store.Min)
      continue;
    if (Hole.Min < Store.Min) {
      Holes[I].Max = Store.Min - 1;
      if (Store.Max < Hole.Max)
        Holes.push_back({Store.Max + 1, Hole.Max});
    } else if (Store.Max < Hole.Max) {
      Holes[I].Min = Store.Max + 1;
    } else {
      Holes.erase(Holes.begin() + I);
    }
  }
}

struct Write {
  int64_t Offset;
  uint16_t Bytes;
  std::optional<mips::MergeTransfer> Part;
};

bool covers(llvm::ArrayRef<Write> Writes, Range Read, unsigned Alignments,
            bool LittleEndian) {
  // The base alignment is unknown. Each merge store changes exactly the
  // lanes specified by the ISA at this alignment. All alignments must pass.
  for (unsigned Align = 0; Align < Alignments; ++Align) {
    llvm::SmallVector<Range, 4> Holes{Read};
    for (const Write &W : Writes) {
      auto First = std::optional<int64_t>(W.Offset);
      unsigned Count = W.Bytes;
      if (W.Part) {
        const uint64_t Address = Align + uint64_t(W.Offset);
        const auto Access = mips::mergeAccess(*W.Part, Address, LittleEndian);
        First = checkedStackOffset(W.Offset, Address - Access.First, true);
        Count = Access.Count;
      }
      if (!First)
        return false;
      auto Last = checkedStackOffset(*First, Count - 1, false);
      if (!Last)
        return false;
      cover(Holes, {*First, *Last});
      if (Holes.empty())
        break;
    }
    if (!Holes.empty())
      return false;
  }
  return true;
}

} // namespace

bool neverd::safety::detail::hasN32UserAddresses(const BinaryImage *Img) {
  if (!Img || !isMIPSN32(Img->Arch) || !runsUnderLinux(*Img))
    return false;
  const auto &M = *Img->ELFMetadata;
  if ((M.Type != llvm::ELF::ET_EXEC && M.Type != llvm::ELF::ET_DYN) ||
      M.ConflictingGNUABISystems ||
      (M.GNUABISystem && *M.GNUABISystem != uint32_t(GNUABISystem::Linux)))
    return false;
  bool UserStack = false, Load = false;
  for (const auto &P : M.ProgramHeaders) {
    UserStack |= P.Type == llvm::ELF::PT_GNU_STACK;
    if (P.Type == llvm::ELF::PT_LOAD) {
      constexpr uint64_t Limit = uint64_t{1} << 31;
      if (P.VirtualAddress >= Limit || P.MemorySize > Limit - P.VirtualAddress)
        return false;
      Load = true;
    }
  }
  return UserStack && Load;
}

bool neverd::safety::detail::indexedFaultGuard(const MedOp &Op, Arch Target) {
  const auto Id = intrinsicID(Op);
  if (Id == Intrinsic::MIPSRequireWord)
    return isMIPS64(Target) && mipsScalarMedShapeIsValid(Op, Target);
  if (Id != Intrinsic::RequireAligned || !Op.IntrinsicOutputs.empty() ||
      (Op.NumInputs != 3 && Op.NumInputs != 4) ||
      !intrinsicMemoryAddressSpaceShapeIsValid(
          *Id, Op.NumInputs, Op.Output.Size, Op.Inputs[1].Size,
          Op.Inputs[2].Size, Op.NumInputs == 4 ? Op.Inputs[3].Size : 0))
    return false;
  for (unsigned J = 1; J < Op.NumInputs; ++J) {
    const auto &V = Op.Inputs[J];
    if (!V.isConst() && V.Kind != MedVar::Reg && V.Kind != MedVar::Temp &&
        V.Kind != MedVar::Param)
      return false;
  }
  const auto Alignment = unsignedConstant(Op.Inputs[2]);
  return Alignment && llvm::isPowerOf2_64(*Alignment);
}

bool neverd::safety::detail::indexedPartialStore(const MedOp &Op, Arch Target) {
  return partialStore(Op, Target).has_value();
}

std::optional<uint64_t> IndexedReadBlock::literal(MedVar V, int Before) const {
  if (!V.Size || V.Size > 8)
    return std::nullopt;
  // Copies and low-byte extracts agree on every bit sampled at the end.
  const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(8 * V.Size);
  for (unsigned I = 0; I < limits::safety::kIndexedReadMaxValueSteps; ++I) {
    if (const auto C = unsignedConstant(V))
      return *C & Mask;
    const MedOp *D = definition(V, Before);
    if (!D ||
        (!lowBytes(*D) && !(D->Opcode == NdOp::COPY && D->NumInputs == 1 &&
                            V.Size == D->Inputs[0].Size)))
      break;
    V = D->Inputs[0];
  }
  return std::nullopt;
}

std::optional<Range> IndexedReadBlock::indexRange(MedVar V, int Before) const {
  unsigned Width = V.Size;
  bool Signed = true;
  for (unsigned I = 0; I < limits::safety::kIndexedReadMaxValueSteps; ++I) {
    if (!Width || Width > 8)
      break;
    const MedOp *D = definition(V, Before);
    if (!D)
      break;
    if ((D->Opcode == NdOp::INT_AND || D->Opcode == NdOp::INT_OR) &&
        D->NumInputs == 2 && D->Inputs[0].Size == V.Size &&
        D->Inputs[1].Size == V.Size) {
      for (unsigned J : {1u, 0u}) {
        const auto C = literal(D->Inputs[J], Before);
        if (!C)
          continue;
        const uint64_t Bits = *C & llvm::maskTrailingOnes<uint64_t>(8 * Width);
        if (D->Opcode == NdOp::INT_AND && Bits <= INT64_MAX)
          return Range{0, static_cast<int64_t>(Bits)};
        const int64_t Mask = llvm::SignExtend64(Bits, 8 * Width);
        if (D->Opcode == NdOp::INT_OR && Signed && Mask < 0)
          return Range{Mask, -1};
      }
      break;
    }
    if (!copyOrExtend(*D) && !lowBytes(*D))
      break;
    if (D->Inputs[0].Size < Width) {
      Signed = false; // The outer zero extension cleared the observed sign bit.
      Width = D->Inputs[0].Size;
    }
    V = D->Inputs[0];
  }
  return std::nullopt;
}

std::optional<IndexedReadBlock::IndexedRange>
IndexedReadBlock::sourceRange(const Address &Read, unsigned J,
                              uint16_t Bytes) const {
  if (!Read.Exact || !Read.Index || !Bytes)
    return std::nullopt;
  const MedOp &D = *Read.Index;
  const bool Sub = D.Opcode == NdOp::INT_SUB;
  if (J > (Sub ? 0u : 1u))
    return std::nullopt;
  const MedVar &Index = D.Inputs[1 - J];
  if (Index.Size != D.Output.Size || D.Inputs[J].Size != Index.Size)
    return std::nullopt;
  const auto R = indexRange(Index, Read.Before);
  if (!R)
    return std::nullopt;
  const auto Base = address(D.Inputs[J], Read.Before);
  if (!Base || !Base->Exact || Ambiguous.count(keyOf(Base->Base)))
    return std::nullopt;
  const auto Bias = checkedStackOffset(Base->Offset, Read.Offset, false);
  if (!Bias)
    return std::nullopt;
  const auto First = checkedStackOffset(*Bias, Sub ? R->Max : R->Min, Sub);
  auto Last = checkedStackOffset(*Bias, Sub ? R->Min : R->Max, Sub);
  if (Last)
    Last = checkedStackOffset(*Last, Bytes - 1, false);
  if (!First || !Last)
    return std::nullopt;
  return IndexedRange{Base->Base, {*First, *Last}};
}

bool IndexedReadBlock::written(
    const Address &Read, uint16_t Bytes, int LastWrite,
    llvm::function_ref<bool(int)> PrivateStore) const {
  if (LastWrite < 0 || !Read.Exact || !Read.Index || !Bytes)
    return false;
  for (unsigned J = 0; J < (Read.Index->Opcode == NdOp::INT_SUB ? 1u : 2u);
       ++J) {
    const auto Range = sourceRange(Read, J, Bytes);
    if (!Range)
      continue;
    const auto [First, Last] = Range->Offsets;
    llvm::SmallVector<Write, 4> Writes;
    unsigned Alignments = 1;
    const int Stop = std::max(
        0, LastWrite - int(limits::safety::kIndexedReadMaxValueSteps) + 1);
    for (int At = LastWrite; At >= Stop; --At) {
      const MedOp &Op = Block.Ops[At];
      const auto Part = partialStore(Op, Target);
      if (Op.Opcode != NdOp::STORE && !Part) {
        if (!preservesIndexedWrite(Op, Target))
          break;
        continue;
      }
      const MedVar *Dest = Part ? &Op.Inputs[1] : memoryAddress(Op);
      const MedVar *Value = Part ? &Op.Inputs[2] : storedValue(Op);
      if (!Dest || !Value || Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        break;
      const auto Origin =
          literal(*Value, At) ? address(*Dest, At) : std::nullopt;
      if (!Origin || !Origin->Exact ||
          !sameReadValue(Range->Base, Origin->Base)) {
        if (!Part && PrivateStore && PrivateStore(At))
          continue;
        break;
      }
      if (Part)
        Alignments = std::max<unsigned>(Alignments, Part->Bytes);
      Writes.push_back({Origin->Offset, Value->Size, Part});
      // Most native word initializers need just the most recent store.
      if (!Part && Writes.size() == 1 && Origin->Offset <= First &&
          Last >= First &&
          uint64_t(Last) - uint64_t(Origin->Offset) < Value->Size)
        return true;
    }
    if (!Writes.empty() &&
        covers(Writes, Range->Offsets, Alignments, archLittleEndian(Target)))
      return true;
  }
  return false;
}

bool IndexedReadBlock::sameReturnedAddress(const MedVar &Dest, int Store,
                                           MedVar Result, int Return) const {
  if (!N32UserAddresses || Result.Size != 8)
    return sameAddress(Dest, Store, Result, Return);
  // A successful user store is in Linux n32's signed-word address range.
  // Equal low words identify that address only if the full returned GPR is
  // also a sign-extended word. A user-controlled high half cannot qualify.
  return signExtendedWord(Result, Return) &&
         sameAddress(Dest, Store, Result, Return);
}

bool IndexedReadBlock::signExtendedWord(MedVar Result, int Before) const {
  if (Result.Size != 8)
    return false;
  for (unsigned I = 0; I < limits::safety::kIndexedReadMaxValueSteps; ++I) {
    const MedOp *D = definition(Result, Before);
    if (!D)
      break;
    if (D->Opcode == NdOp::INT_SEXT && D->NumInputs == 1 &&
        D->Inputs[0].Size == 4)
      return true;
    if (D->Opcode != NdOp::COPY || D->NumInputs != 1 || D->Inputs[0].Size != 8)
      break;
    Result = D->Inputs[0];
  }
  return false;
}
