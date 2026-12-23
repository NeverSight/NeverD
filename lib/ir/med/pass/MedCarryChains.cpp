//===- MedCarryChains.cpp - Byte chains as one wider operation ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A machine of narrow registers adds, subtracts and compares a wide value a
/// piece at a time: the low pieces, then the high ones with the carry or
/// borrow of the low ones. Where the pieces of each operand are the low and
/// high halves of one value, or two constants, the chain is that value's own
/// operation, and each fold below says so exactly:
///
///   concat(a1 + b1 + carry(a0, b0), a0 + b0)  = concat(a1, a0) + concat(b1,
///   b0) concat(a1 - b1 - (a0 < b0), a0 - b0)      = concat(a1, a0) -
///   concat(b1, b0) a1 < b1 || (a1 == b1 && a0 < b0)          = concat(a1, a0)
///   < concat(b1, b0) (a0 == b0) && (a1 - b1 - (a0 < b0)) == 0  = concat(a1,
///   a0) == concat(b1, b0) concat(a1 >> 1, (a0 >> 1) | ((a1 & 1) << 7)) =
///   concat(a1, a0) >> 1
///
/// and as the pieces simplify, concat(0, a) = zext(a), the bytes of zext(a)
/// past a are zero, a shift of a shift by constants is one shift, and
/// a ^ a = a - a = 0.
/// the second line's comparisons unsigned, and the third's high comparison
/// signed or unsigned, giving the wide comparison of the same kind. A fold
/// rewrites the operation in place and creates no value.
///
//===----------------------------------------------------------------------===//

#include "MedCarryChains.h"

#include "neverd/ir/Limits.h"

#include <optional>

namespace neverd {
namespace {

using Lookup = llvm::function_ref<const MedOp *(const MedVar &)>;

bool plain(const MedOp &Op) {
  return !Op.Dead && Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
         !Op.SourceCallHint && Op.IntrinsicOutputs.empty() &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
}

/// The operation \p V is the value of, through plain copies.
const MedOp *source(const MedVar &V, Lookup Def) {
  const MedOp *Op = V.isConst() ? nullptr : Def(V);
  for (unsigned Hops = 0; Op && Hops < limits::ir::kMedCarryChainCopyHops;
       ++Hops) {
    if (!plain(*Op))
      return nullptr;
    if (Op->Opcode != NdOp::COPY || Op->NumInputs != 1 ||
        Op->Inputs[0].Size != Op->Output.Size || Op->Inputs[0].isConst())
      return Op;
    const MedOp *Next = Def(Op->Inputs[0]);
    if (!Next)
      return Op;
    Op = Next;
  }
  return Op;
}

/// \p V with its plain copies looked through to their source value.
MedVar valueOf(const MedVar &V, Lookup Def) {
  MedVar Current = V;
  for (unsigned Hops = 0; Hops < 8; ++Hops) {
    if (Current.isConst())
      return Current;
    const MedOp *Op = Def(Current);
    if (!Op || !plain(*Op) || Op->Opcode != NdOp::COPY || Op->NumInputs != 1 ||
        Op->Inputs[0].Size != Op->Output.Size)
      return Current;
    Current = Op->Inputs[0];
  }
  return Current;
}

/// Whether \p Opcode computes its result from its operands alone.
bool pure(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_MULT:
  case NdOp::INT_NOT:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::SUBBYTES:
  case NdOp::CONCAT:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
    return true;
  default:
    return false;
  }
}

/// Whether \p A and \p B hold one value: the same value, equal constants,
/// or the same pure operation of such operands, as two reads of a register
/// pair each build their own copy of its bytes.
bool equivalent(const MedVar &A, const MedVar &B, Lookup Def,
                unsigned Depth = limits::ir::kMedCarryChainEquivalenceDepth) {
  const MedVar X = valueOf(A, Def), Y = valueOf(B, Def);
  if (X == Y)
    return true;
  if (X.isConst() || Y.isConst())
    return X.isConst() && Y.isConst() && X.Size == Y.Size &&
           X.ConstVal == Y.ConstVal;
  if (!Depth || X.Size != Y.Size)
    return false;
  const MedOp *P = Def(X), *Q = Def(Y);
  if (!P || !Q || !plain(*P) || !plain(*Q) || P->Opcode != Q->Opcode ||
      !pure(P->Opcode) || P->NumInputs != Q->NumInputs ||
      P->Output.Size != Q->Output.Size)
    return false;
  for (uint8_t I = 0; I < P->NumInputs; ++I)
    if (!equivalent(P->Inputs[I], Q->Inputs[I], Def, Depth - 1))
      return false;
  return true;
}

bool same(const MedVar &A, const MedVar &B, Lookup Def) {
  return equivalent(A, B, Def);
}

/// The operation \p V is, with its opcode and two operands, or none.
const MedOp *binary(const MedVar &V, NdOp Opcode, Lookup Def) {
  const MedOp *Op = source(V, Def);
  return Op && Op->Opcode == Opcode && Op->NumInputs == 2 ? Op : nullptr;
}

/// The value whose high half is \p High and low half \p Low, where one is
/// there already: two constants, or the halves of one value.
std::optional<MedVar> join(const MedVar &High, const MedVar &Low, Lookup Def) {
  const uint16_t Half = Low.Size;
  if (High.Size != Half || Half == 0 || Half > 4)
    return std::nullopt;
  const MedVar H = valueOf(High, Def), L = valueOf(Low, Def);
  if (H.isConst() && L.isConst()) {
    const uint64_t Mask =
        Half == 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * Half)) - 1;
    return MedVar::makeConst(((H.ConstVal & Mask) << (8 * Half)) |
                                 (L.ConstVal & Mask),
                             2 * Half, ConstantAddressProvenance::Scalar);
  }
  const MedOp *HighPart = binary(H, NdOp::SUBBYTES, Def);
  const MedOp *LowPart = binary(L, NdOp::SUBBYTES, Def);
  if (!HighPart || !LowPart || !HighPart->Inputs[1].isConst() ||
      !LowPart->Inputs[1].isConst() || HighPart->Inputs[1].ConstVal != Half ||
      LowPart->Inputs[1].ConstVal != 0)
    return std::nullopt;
  const MedVar Whole = valueOf(HighPart->Inputs[0], Def);
  if (Whole.Size != 2 * Half || !same(Whole, LowPart->Inputs[0], Def))
    return std::nullopt;
  return Whole;
}

/// Whether \p Carry is the carry \p Opcode gives the low operands \p A0
/// and \p B0, possibly zero-extended to \p Size: an addition's carry
/// (either order) or a subtraction's borrow.
bool carryOf(const MedVar &Carry, NdOp Opcode, const MedVar &A0,
             const MedVar &B0, Lookup Def) {
  const MedOp *Op = source(Carry, Def);
  if (Op && Op->Opcode == NdOp::INT_ZEXT && Op->NumInputs == 1)
    Op = source(Op->Inputs[0], Def);
  if (!Op || Op->Opcode != Opcode || Op->NumInputs != 2)
    return false;
  const bool Straight =
      same(Op->Inputs[0], A0, Def) && same(Op->Inputs[1], B0, Def);
  const bool Swapped = Opcode == NdOp::INT_CARRY &&
                       same(Op->Inputs[0], B0, Def) &&
                       same(Op->Inputs[1], A0, Def);
  return Straight || Swapped;
}

void rewrite(MedOp &Op, NdOp Opcode, const MedVar &A, const MedVar &B) {
  Op.Opcode = Opcode;
  Op.NumInputs = 0;
  Op.addInput(A);
  Op.addInput(B);
}

/// concat(High, Low) of an addition's or a subtraction's pieces.
bool foldArithmetic(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::CONCAT || Op.NumInputs != 2)
    return false;
  const MedVar &High = Op.Inputs[0], &Low = Op.Inputs[1];
  if (High.Size != Low.Size || Op.Output.Size != 2 * Low.Size)
    return false;
  for (const NdOp Opcode : {NdOp::INT_ADD, NdOp::INT_SUB}) {
    const MedOp *LowOp = binary(Low, Opcode, Def);
    const MedOp *HighOp = binary(High, Opcode, Def);
    if (!LowOp || !HighOp)
      continue;
    const MedVar &A0 = LowOp->Inputs[0], &B0 = LowOp->Inputs[1];
    const NdOp CarryKind =
        Opcode == NdOp::INT_ADD ? NdOp::INT_CARRY : NdOp::INT_LESS;
    // The high piece: its operands' sum or difference, then the carry or
    // borrow, which an addition may also take first.
    for (unsigned CarryAt : {1u, 0u}) {
      if (Opcode == NdOp::INT_SUB && CarryAt == 0)
        continue;
      if (!carryOf(HighOp->Inputs[CarryAt], CarryKind, A0, B0, Def))
        continue;
      const MedOp *Pieces = binary(HighOp->Inputs[1 - CarryAt], Opcode, Def);
      if (!Pieces)
        continue;
      const MedVar &A1 = Pieces->Inputs[0], &B1 = Pieces->Inputs[1];
      std::optional<MedVar> A = join(A1, A0, Def), B = join(B1, B0, Def);
      if ((!A || !B) && Opcode == NdOp::INT_ADD) {
        A = join(B1, A0, Def);
        B = join(A1, B0, Def);
      }
      if (!A || !B)
        continue;
      rewrite(Op, Opcode, *A, *B);
      return true;
    }
  }
  return false;
}

/// High < High' || (High == High' && Low < Low'): a wide comparison.
bool foldLess(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::BOOL_OR || Op.NumInputs != 2)
    return false;
  for (unsigned Strict : {0u, 1u}) {
    const MedOp *Less = source(Op.Inputs[Strict], Def);
    const MedOp *Tie = binary(Op.Inputs[1 - Strict], NdOp::BOOL_AND, Def);
    if (!Less || !Tie || Less->NumInputs != 2 ||
        (Less->Opcode != NdOp::INT_LESS && Less->Opcode != NdOp::INT_SLESS))
      continue;
    const MedVar &A1 = Less->Inputs[0], &B1 = Less->Inputs[1];
    for (unsigned EqualAt : {0u, 1u}) {
      const MedOp *Equal = binary(Tie->Inputs[EqualAt], NdOp::INT_EQUAL, Def);
      const MedOp *Borrow =
          binary(Tie->Inputs[1 - EqualAt], NdOp::INT_LESS, Def);
      if (!Equal || !Borrow)
        continue;
      const bool Ties =
          (same(Equal->Inputs[0], A1, Def) &&
           same(Equal->Inputs[1], B1, Def)) ||
          (same(Equal->Inputs[0], B1, Def) && same(Equal->Inputs[1], A1, Def));
      if (!Ties)
        continue;
      const std::optional<MedVar> A = join(A1, Borrow->Inputs[0], Def);
      const std::optional<MedVar> B = join(B1, Borrow->Inputs[1], Def);
      if (!A || !B)
        continue;
      rewrite(Op, Less->Opcode, *A, *B);
      return true;
    }
  }
  return false;
}

/// (Low == Low') && (High - High' - (Low < Low')) == 0: a wide equality.
bool foldEqual(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::BOOL_AND || Op.NumInputs != 2)
    return false;
  for (unsigned LowAt : {0u, 1u}) {
    const MedOp *LowEqual = binary(Op.Inputs[LowAt], NdOp::INT_EQUAL, Def);
    const MedOp *Zero = binary(Op.Inputs[1 - LowAt], NdOp::INT_EQUAL, Def);
    if (!LowEqual || !Zero)
      continue;
    const MedVar Rest = valueOf(Zero->Inputs[1], Def);
    if (!Rest.isConst() || Rest.ConstVal != 0)
      continue;
    const MedOp *Difference = binary(Zero->Inputs[0], NdOp::INT_SUB, Def);
    if (!Difference)
      continue;
    const MedVar &A0 = LowEqual->Inputs[0], &B0 = LowEqual->Inputs[1];
    if (!carryOf(Difference->Inputs[1], NdOp::INT_LESS, A0, B0, Def))
      continue;
    const MedOp *Pieces = binary(Difference->Inputs[0], NdOp::INT_SUB, Def);
    if (!Pieces)
      continue;
    const std::optional<MedVar> A = join(Pieces->Inputs[0], A0, Def);
    const std::optional<MedVar> B = join(Pieces->Inputs[1], B0, Def);
    if (!A || !B)
      continue;
    rewrite(Op, NdOp::INT_EQUAL, *A, *B);
    return true;
  }
  return false;
}

/// concat(High >> 1, (Low >> 1) | ((High & 1) << 7)): a wide right shift,
/// logical or arithmetic as the high piece's.
bool foldShift(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::CONCAT || Op.NumInputs != 2)
    return false;
  const MedVar &High = Op.Inputs[0], &Low = Op.Inputs[1];
  const uint16_t Half = Low.Size;
  if (High.Size != Half || Op.Output.Size != 2 * Half)
    return false;
  const MedOp *HighOp = source(High, Def);
  if (!HighOp || HighOp->NumInputs != 2 ||
      (HighOp->Opcode != NdOp::INT_RIGHT && HighOp->Opcode != NdOp::INT_ASHR))
    return false;
  const MedVar Amount = valueOf(HighOp->Inputs[1], Def);
  if (!Amount.isConst() || Amount.ConstVal != 1)
    return false;
  const MedVar &A1 = HighOp->Inputs[0];
  const MedOp *Merge = binary(Low, NdOp::INT_OR, Def);
  if (!Merge)
    return false;
  for (unsigned ShiftAt : {0u, 1u}) {
    const MedOp *Down = binary(Merge->Inputs[ShiftAt], NdOp::INT_RIGHT, Def);
    const MedOp *Up = binary(Merge->Inputs[1 - ShiftAt], NdOp::INT_LEFT, Def);
    if (!Down || !Up)
      continue;
    const MedVar DownBy = valueOf(Down->Inputs[1], Def);
    const MedVar UpBy = valueOf(Up->Inputs[1], Def);
    if (!DownBy.isConst() || DownBy.ConstVal != 1 || !UpBy.isConst() ||
        UpBy.ConstVal != 8u * Half - 1)
      continue;
    // The bit shifted in is the high piece's lowest.
    const MedOp *Bit = binary(Up->Inputs[0], NdOp::INT_AND, Def);
    if (!Bit)
      continue;
    const MedVar One = valueOf(Bit->Inputs[1], Def);
    if (!One.isConst() || One.ConstVal != 1 || !same(Bit->Inputs[0], A1, Def))
      continue;
    const std::optional<MedVar> Whole = join(A1, Down->Inputs[0], Def);
    if (!Whole)
      continue;
    rewrite(
        Op, HighOp->Opcode, *Whole,
        MedVar::makeConst(1, Whole->Size, ConstantAddressProvenance::Scalar));
    return true;
  }
  return false;
}

/// concat(0, a) = zext(a): a wide value whose high piece is zero; and the
/// concatenation of two constants is one.
bool foldZeroHigh(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::CONCAT || Op.NumInputs != 2 ||
      Op.Output.Size != Op.Inputs[0].Size + Op.Inputs[1].Size)
    return false;
  const MedVar High = valueOf(Op.Inputs[0], Def);
  const MedVar LowValue = valueOf(Op.Inputs[1], Def);
  if (High.isConst() && LowValue.isConst() && Op.Output.Size <= 8 &&
      LowValue.Size < 8) {
    const unsigned Bits = 8u * LowValue.Size;
    const uint64_t LowMask = (uint64_t(1) << Bits) - 1;
    const uint64_t Value =
        (High.ConstVal << Bits) | (LowValue.ConstVal & LowMask);
    Op.Opcode = NdOp::COPY;
    Op.NumInputs = 1;
    Op.Inputs[0] = MedVar::makeConst(
        Op.Output.Size >= 8
            ? Value
            : Value & ((uint64_t(1) << (8u * Op.Output.Size)) - 1),
        Op.Output.Size, ConstantAddressProvenance::Scalar);
    return true;
  }
  if (Op.Inputs[1].isConst() || !High.isConst() || High.ConstVal != 0)
    return false;
  const MedVar Low = Op.Inputs[1];
  Op.Opcode = NdOp::INT_ZEXT;
  Op.NumInputs = 1;
  Op.Inputs[0] = Low;
  return true;
}

/// (a << b) << c = a << (b + c), and so for the right shifts, the constant
/// amounts together less than the width; an arithmetic shift as far as the
/// width shifts as far as it can.
bool foldShiftOfShift(MedOp &Op, Lookup Def) {
  const NdOp Opcode = Op.Opcode;
  if ((Opcode != NdOp::INT_LEFT && Opcode != NdOp::INT_RIGHT &&
       Opcode != NdOp::INT_ASHR) ||
      Op.NumInputs != 2)
    return false;
  const MedVar Outer = valueOf(Op.Inputs[1], Def);
  const MedOp *Inner = source(Op.Inputs[0], Def);
  if (!Outer.isConst() || !Inner || Inner->Opcode != Opcode ||
      Inner->NumInputs != 2 || Inner->Output.Size != Op.Output.Size ||
      Inner->Inputs[0].Size != Op.Output.Size)
    return false;
  const MedVar First = valueOf(Inner->Inputs[1], Def);
  if (!First.isConst())
    return false;
  const uint64_t Bits = 8u * Op.Output.Size;
  if (First.ConstVal >= Bits || Outer.ConstVal >= Bits)
    return false;
  uint64_t Total = First.ConstVal + Outer.ConstVal;
  if (Total >= Bits) {
    if (Opcode != NdOp::INT_ASHR)
      return false;
    Total = Bits - 1;
  }
  const MedVar Value = Inner->Inputs[0];
  Op.Inputs[0] = Value;
  Op.Inputs[1] = MedVar::makeConst(Total, Op.Inputs[1].Size,
                                   ConstantAddressProvenance::Scalar);
  return true;
}

/// The bytes of zext(a): those past a are zero, and a's own are a.
bool foldExtendedBytes(MedOp &Op, Lookup Def) {
  if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
      !Op.Inputs[1].isConst())
    return false;
  const MedOp *Widen = source(Op.Inputs[0], Def);
  if (!Widen || Widen->Opcode != NdOp::INT_ZEXT || Widen->NumInputs != 1)
    return false;
  const MedVar Narrow = Widen->Inputs[0];
  const uint64_t At = Op.Inputs[1].ConstVal;
  if (At >= Narrow.Size) {
    Op.Opcode = NdOp::COPY;
    Op.NumInputs = 1;
    Op.Inputs[0] =
        MedVar::makeConst(0, Op.Output.Size, ConstantAddressProvenance::Scalar);
    return true;
  }
  if (At == 0 && Op.Output.Size == Narrow.Size) {
    Op.Opcode = NdOp::COPY;
    Op.NumInputs = 1;
    Op.Inputs[0] = Narrow;
    return true;
  }
  return false;
}

/// a ^ a = a - a = 0, of one value read twice, as `eor r, r` clears r.
bool foldSelfCancel(MedOp &Op, Lookup Def) {
  if ((Op.Opcode != NdOp::INT_XOR && Op.Opcode != NdOp::INT_SUB) ||
      Op.NumInputs != 2 || Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != Op.Output.Size ||
      !same(Op.Inputs[0], Op.Inputs[1], Def))
    return false;
  Op.Opcode = NdOp::COPY;
  Op.NumInputs = 1;
  Op.Inputs[0] =
      MedVar::makeConst(0, Op.Output.Size, ConstantAddressProvenance::Scalar);
  return true;
}

} // namespace

bool foldCarryChain(MedOp &Op, Lookup Def) {
  if (!plain(Op))
    return false;
  return foldArithmetic(Op, Def) || foldShift(Op, Def) || foldLess(Op, Def) ||
         foldEqual(Op, Def) || foldZeroHigh(Op, Def) ||
         foldShiftOfShift(Op, Def) || foldSelfCancel(Op, Def) ||
         foldExtendedBytes(Op, Def);
}

} // namespace neverd
