//===- MedConstantDivision.cpp - Divisions by constants in MedIR ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The exact arithmetic of a constant division's computation, the proof
/// that it equals the division, and the reading of MedIR operations into
/// that arithmetic (MedConstantDivision.h).
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedConstantDivision.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <tuple>
#include <utility>

using llvm::APInt;

namespace neverd::constant_division {
namespace {

APInt pow2(unsigned K) { return APInt::getOneBitSet(kBits, K); }

/// floor(A / B), for B above zero.
APInt floorDiv(const APInt &A, const APInt &B) {
  APInt Quotient(kBits, 0), Rest(kBits, 0);
  APInt::sdivrem(A, B, Quotient, Rest);
  if (Rest.isNegative())
    --Quotient;
  return Quotient;
}

const APInt &smaller(const APInt &A, const APInt &B) {
  return A.slt(B) ? A : B;
}

const APInt &larger(const APInt &A, const APInt &B) { return A.sgt(B) ? A : B; }

constexpr Region AllRegions[] = {Below, Zero, Above};

/// A Form with no floor term has none of its numbers either.
Form canonical(Form F) {
  if (F.Scale.isZero()) {
    F.Slope = APInt(kBits, 0);
    for (Region R : AllRegions)
      F.Inner[R] = APInt(kBits, 0);
    F.Shift = F.Pre = 0;
  }
  return F;
}

/// The floor term's value at \p X in region \p R, with \p Extra * x added
/// to its numerator (x and y are one where Pre is zero).
APInt floorTerm(const Form &A, const APInt &X, Region R, const APInt &Extra) {
  const APInt Y = X.ashr(A.Pre);
  return (A.Slope * Y + Extra * X + A.Inner[R]).ashr(A.Shift);
}

/// Bounds of \p A for x in [Low, High], all of region \p R.
Bounds regionBounds(const Form &A, const APInt &Low, const APInt &High,
                    Region R) {
  Bounds B;
  if (!A.hasFloor()) {
    const APInt First = A.Linear * Low + A.Outer[R];
    const APInt Last = A.Linear * High + A.Outer[R];
    B.Low = smaller(First, Last);
    B.High = larger(First, Last);
    return B;
  }
  // The floor term is monotone in x, as y is and as its numerator is in y.
  // So is the term plus or less x, once x joins its numerator; the ends
  // then bound it exactly.
  const APInt Zero(kBits, 0);
  if ((A.Scale.isOne() || A.Scale.isAllOnes()) &&
      (A.Pre == 0 || A.Linear.isZero())) {
    const APInt Extra = A.Linear * pow2(A.Shift);
    const APInt Signed = A.Scale.isOne() ? Extra : -Extra;
    const APInt First = A.Scale * floorTerm(A, Low, R, Signed) + A.Outer[R];
    const APInt Last = A.Scale * floorTerm(A, High, R, Signed) + A.Outer[R];
    B.Low = smaller(First, Last);
    B.High = larger(First, Last);
    return B;
  }
  const APInt First = A.Scale * floorTerm(A, Low, R, Zero);
  const APInt Last = A.Scale * floorTerm(A, High, R, Zero);
  const APInt LinearFirst = A.Linear * Low, LinearLast = A.Linear * High;
  B.Low = smaller(First, Last) + smaller(LinearFirst, LinearLast) + A.Outer[R];
  B.High = larger(First, Last) + larger(LinearFirst, LinearLast) + A.Outer[R];
  return B;
}

/// Whether floor((Alpha0 * y + Beta0) / 2^S) is floor((Sigma * y + Gamma) /
/// D) for every y in [Low, High], Sigma being -1 where \p Descending and 1
/// otherwise.  With u = Sigma * y + Gamma = q * D + r, the first is q
/// exactly where Phi(q, r) = q * (Alpha * D - 2^S) + Alpha * r + Beta lies in
/// [0, 2^S).  Phi is affine, and the (q, r) of an interval of u are a run of
/// whole rows of r from 0 to D - 1 between two partial rows: Phi takes its
/// least and greatest values at the corners of those rows.
bool floorsAgree(const APInt &Alpha0, const APInt &Beta0, unsigned S,
                 const APInt &Low, const APInt &High, bool Descending,
                 const APInt &Gamma, const APInt &D) {
  const APInt Alpha = Descending ? -Alpha0 : Alpha0;
  const APInt Beta = Beta0 - Alpha * Gamma;
  const APInt First = (Descending ? -Low : Low) + Gamma;
  const APInt Last = (Descending ? -High : High) + Gamma;
  const APInt &UL = smaller(First, Last), &UH = larger(First, Last);
  const APInt Top = pow2(S);
  const APInt Excess = Alpha * D - Top;
  const auto Fits = [&](const APInt &Q, const APInt &R) {
    const APInt Phi = Q * Excess + Alpha * R + Beta;
    return !Phi.isNegative() && Phi.slt(Top);
  };
  const APInt QL = floorDiv(UL, D), QH = floorDiv(UH, D);
  const APInt RL = UL - QL * D, RH = UH - QH * D;
  if (QL == QH)
    return Fits(QL, RL) && Fits(QL, RH);
  const APInt Zero(kBits, 0), LastR = D - 1;
  if (!Fits(QL, RL) || !Fits(QL, LastR) || !Fits(QH, Zero) || !Fits(QH, RH))
    return false;
  if ((QH - QL).sle(number(1)))
    return true;
  const APInt Next = QL + 1, Before = QH - 1;
  return Fits(Next, Zero) && Fits(Next, LastR) && Fits(Before, Zero) &&
         Fits(Before, LastR);
}

/// Whether \p Q, a floor term of x plus constants, is C's x / d, d being
/// -D where \p Negative and D otherwise, for every x in [Low, High].
bool isQuotient(const Form &Q, const APInt &D, bool Negative, const APInt &Low,
                const APInt &High) {
  const APInt Zero(kBits, 0);
  for (Region R : AllRegions) {
    const Bounds Part = regionOf(R, Low, High);
    if (Part.Low.sgt(Part.High))
      continue;
    const APInt Beta = Q.Inner[R] + Q.Outer[R] * pow2(Q.Shift);
    // C truncates: below zero, x / D rounds up, floor((x + D - 1) / D);
    // by -D it is floor(-x / D) there and floor((-x + D - 1) / D) above.
    const APInt Gamma = (R == Below) != Negative ? D - 1 : Zero;
    if (!floorsAgree(Q.Slope, Beta, Q.Shift, Part.Low.ashr(Q.Pre),
                     Part.High.ashr(Q.Pre), Negative, Gamma, D))
      return false;
  }
  return true;
}

} // namespace

bool Form::sameFloor(const Form &Other) const {
  for (Region R : AllRegions)
    if (Inner[R] != Other.Inner[R])
      return false;
  return Slope == Other.Slope && Shift == Other.Shift && Pre == Other.Pre;
}

bool Form::operator==(const Form &Other) const {
  for (Region R : AllRegions)
    if (Outer[R] != Other.Outer[R])
      return false;
  return Scale == Other.Scale && sameFloor(Other) && Linear == Other.Linear;
}

APInt number(int64_t Value) { return APInt(kBits, Value, /*isSigned=*/true); }

Bounds regionOf(Region R, const APInt &Low, const APInt &High) {
  Bounds Part;
  switch (R) {
  case Below:
    Part.Low = Low;
    Part.High = smaller(High, number(-1));
    break;
  case Zero:
    Part.Low = larger(Low, number(0));
    Part.High = smaller(High, number(0));
    break;
  default:
    Part.Low = larger(Low, number(1));
    Part.High = High;
    break;
  }
  return Part;
}

Form leaf() {
  Form F;
  F.Linear = number(1);
  return F;
}

Form constant(const APInt &Value) {
  Form F;
  for (Region R : AllRegions)
    F.Outer[R] = Value;
  return F;
}

std::optional<Form> add(const Form &A, const Form &B) {
  if (A.hasFloor() && B.hasFloor() && !A.sameFloor(B))
    return std::nullopt;
  Form Sum = A.hasFloor() ? A : B;
  if (A.hasFloor() && B.hasFloor())
    Sum.Scale = A.Scale + B.Scale;
  Sum.Linear = A.Linear + B.Linear;
  for (Region R : AllRegions)
    Sum.Outer[R] = A.Outer[R] + B.Outer[R];
  return canonical(std::move(Sum));
}

Form scale(const Form &A, const APInt &K) {
  Form P = A;
  P.Scale *= K;
  P.Linear *= K;
  for (Region R : AllRegions)
    P.Outer[R] *= K;
  return canonical(std::move(P));
}

std::optional<Form> floorShift(const Form &A, unsigned R) {
  if (R == 0)
    return A;
  if (R >= kBits / 4 || A.Shift >= kBits / 4)
    return std::nullopt;
  Form F;
  F.Scale = number(1);
  // floor((L * x + C[r]) / 2^R) starts a floor term.
  if (!A.hasFloor()) {
    F.Slope = A.Linear;
    for (Region Q : AllRegions)
      F.Inner[Q] = A.Outer[Q];
    F.Shift = R;
    return F;
  }
  // floor((2^j * floor(z) + 2^j * W) / 2^R) = floor((z + W) / 2^(R - j))
  // for a whole W: the integers outside the floor join its numerator.
  if (!A.Scale.isNegative() && A.Scale.isPowerOf2()) {
    const unsigned J = A.Scale.logBase2();
    const APInt Unit = pow2(J);
    const auto Divides = [&](const APInt &V) { return V.srem(Unit).isZero(); };
    bool Whole = Divides(A.Linear) && (A.Pre == 0 || A.Linear.isZero());
    for (Region Q : AllRegions)
      Whole = Whole && Divides(A.Outer[Q]);
    if (J <= R && Whole) {
      const APInt Up = pow2(A.Shift);
      F.Slope = A.Slope + A.Linear.ashr(J) * Up;
      for (Region Q : AllRegions)
        F.Inner[Q] = A.Inner[Q] + A.Outer[Q].ashr(J) * Up;
      F.Shift = A.Shift + (R - J);
      F.Pre = A.Pre;
      return F;
    }
  }
  // A multiple of floor(x / 2^k) is a multiple of y with Pre k, which a
  // floor term of its own can divide: floor(floor(x / 2^a) / 2^b) is
  // floor(x / 2^(a + b)).
  bool Pure = A.Linear.isZero() && A.Slope.isOne();
  for (Region Q : AllRegions)
    Pure = Pure && A.Inner[Q].isZero();
  if (Pure) {
    F.Slope = A.Scale;
    for (Region Q : AllRegions)
      F.Inner[Q] = A.Outer[Q];
    F.Shift = R;
    F.Pre = A.Pre + A.Shift;
    return F;
  }
  return std::nullopt;
}

Bounds bounds(const Form &A, const APInt &Low, const APInt &High) {
  std::optional<Bounds> All;
  for (Region R : AllRegions) {
    const Bounds Part = regionOf(R, Low, High);
    if (Part.Low.sgt(Part.High))
      continue;
    const Bounds B = regionBounds(A, Part.Low, Part.High, R);
    if (!All) {
      All = B;
      continue;
    }
    All->Low = smaller(All->Low, B.Low);
    All->High = larger(All->High, B.High);
  }
  return All.value_or(Bounds{});
}

std::optional<Form> negative(const Form &A, const APInt &Low,
                             const APInt &High) {
  Form Sign;
  bool Any = false;
  for (Region R : AllRegions) {
    const Bounds Part = regionOf(R, Low, High);
    if (Part.Low.sgt(Part.High))
      continue;
    const Bounds B = regionBounds(A, Part.Low, Part.High, R);
    if (B.High.isNegative())
      Sign.Outer[R] = number(1);
    else if (B.Low.isNegative())
      return std::nullopt;
    Any = true;
  }
  if (!Any)
    return std::nullopt;
  return Sign;
}

APInt evaluate(const Form &A, const APInt &X) {
  const Region R = X.isNegative() ? Below : X.isZero() ? Zero : Above;
  const APInt Term =
      A.hasFloor() ? floorTerm(A, X, R, APInt(kBits, 0)) : APInt(kBits, 0);
  return A.Scale * Term + A.Linear * X + A.Outer[R];
}

std::optional<Division> prove(const Form &A, const APInt &Low,
                              const APInt &High, bool NegativeDivisor) {
  if (Low.sgt(High) || !A.hasFloor())
    return std::nullopt;
  // C's x / -d is -(x / d): a negated quotient divides by the negated
  // divisor.
  if (A.Scale.isAllOnes() && A.Linear.isZero()) {
    if (!NegativeDivisor)
      return std::nullopt;
    std::optional<Division> Negated =
        prove(scale(A, number(-1)), Low, High, NegativeDivisor);
    if (!Negated || Negated->Remainder)
      return std::nullopt;
    Negated->Divisor = -Negated->Divisor;
    return Negated;
  }
  // A quotient is a floor term and constants; a remainder is x less d
  // times such a quotient.
  Form Q = A;
  std::optional<APInt> Stated;
  if (A.Linear.isOne() && A.Scale.slt(number(-1))) {
    const APInt D = -A.Scale;
    for (Region R : AllRegions) {
      if (!A.Outer[R].srem(D).isZero())
        return std::nullopt;
      Q.Outer[R] = -A.Outer[R].sdiv(D);
    }
    Q.Scale = number(1);
    Q.Linear = APInt(kBits, 0);
    Stated = D;
  } else if (!A.Scale.isOne() || !A.Linear.isZero()) {
    return std::nullopt;
  }
  if (Q.Slope.isZero() || (Q.Pre && Low.isNegative()))
    return std::nullopt;
  const bool Negative = Q.Slope.isNegative();
  if (Negative && (!NegativeDivisor || Q.Pre || Stated))
    return std::nullopt;
  // Over y the quotient is near y * Slope / 2^Shift: the divisor is within
  // one of 2^Shift / |Slope|, as a multiplier rounded up or down makes it.
  llvm::SmallVector<APInt, 3> Candidates;
  if (Stated) {
    if (!Stated->srem(pow2(Q.Pre)).isZero())
      return std::nullopt;
    Candidates.push_back(Stated->ashr(Q.Pre));
  } else {
    const APInt Near = floorDiv(pow2(Q.Shift), Q.Slope.abs());
    Candidates = {Near - 1, Near, Near + 1};
  }
  for (const APInt &D : Candidates) {
    const APInt Divisor = D.shl(Q.Pre);
    if (D.slt(number(1)) || Divisor.slt(number(2)))
      continue;
    if (isQuotient(Q, D, Negative, Low, High))
      return Division{Negative ? -Divisor : Divisor, Stated.has_value()};
  }
  return std::nullopt;
}

} // namespace neverd::constant_division

namespace neverd {
namespace {

using constant_division::Bounds;
using constant_division::Division;
using constant_division::Form;
using constant_division::kBits;
using constant_division::number;
using constant_division::Region;

using VarKey = std::tuple<int, int, int>;

VarKey keyOf(const MedVar &V) { return {int(V.Kind), V.Id, V.SSAVer}; }

/// An integer of one value read as a Form of the dividend: its word of
/// Bits holds the Form's value modulo 2^Agreed.  Agreed below Bits leaves
/// the word's upper bits unknown, as a wider view of the dividend's register
/// holds them.
struct Value {
  Form F;
  unsigned Bits = 0;
  unsigned Agreed = 0;
  bool exact() const { return Agreed == Bits; }
};

APInt pow2Bits(unsigned K) { return APInt::getOneBitSet(kBits, K); }

/// The numbers a word of \p Bits holds read unsigned, or signed.
Bounds wordRange(unsigned Bits, bool Signed) {
  Bounds B;
  if (Signed) {
    B.Low = -pow2Bits(Bits - 1);
    B.High = pow2Bits(Bits - 1) - 1;
  } else {
    B.Low = APInt(kBits, 0);
    B.High = pow2Bits(Bits) - 1;
  }
  return B;
}

bool within(const Bounds &Inner, const Bounds &Outer) {
  return Outer.Low.sle(Inner.Low) && Inner.High.sle(Outer.High);
}

/// The word of \p Bits holding \p V, read unsigned or signed.
APInt word(const APInt &V, unsigned Bits, bool Signed) {
  const APInt Low = V.trunc(Bits);
  return Signed ? Low.sext(kBits) : Low.zext(kBits);
}

/// Whether \p V is an entry value of a register, which a narrower entry
/// value of its low bytes shares.
bool isEntryRegister(const MedVar &V) {
  return V.Kind == MedVar::Reg && (V.SSAVer == -1 || V.SSAVer == 0);
}

bool isIntegerSize(uint16_t Size) {
  return Size == 1 || Size == 2 || Size == 4 || Size == 8 || Size == 16;
}

/// Whether \p Mask is 2^k - 1 for 0 < k below a word of \p Size bytes.
bool isLowMask(uint64_t Mask, uint16_t Size) {
  if (!Mask || ((Mask + 1) & Mask) != 0 || Size == 0 || Size > 8)
    return false;
  // Narrower than the word: its top bit stays clear.
  return Size == 8 ? Mask != ~uint64_t(0)
                   : Mask < (uint64_t(1) << (8 * Size)) - 1;
}

/// Reads values of one function as Forms of one dividend.
class Reader {
public:
  /// \p LeafBits, where nonzero, takes the dividend to be the low bits of
  /// \p Leaf's register that many, its upper bits unknown.
  Reader(const llvm::DenseMap<VarKey, const MedOp *> &Defs, const MedVar &Leaf,
         const Bounds &Range, unsigned &Work, unsigned LeafBits = 0)
      : Defs(Defs), Leaf(Leaf), Range(Range), Work(Work), LeafBits(LeafBits) {}

  std::optional<Value> read(const MedVar &V) { return read(V, 0); }

  /// Values read that hold exactly the dividend in a whole word: the
  /// dividend of a division of their width.
  llvm::SmallVector<MedVar, 4> Views;

private:
  const llvm::DenseMap<VarKey, const MedOp *> &Defs;
  MedVar Leaf;
  Bounds Range;
  unsigned &Work;
  unsigned LeafBits;
  llvm::DenseMap<VarKey, std::optional<Value>> Memo;

  /// The bits of \p Bits a register holding the dividend agrees on.
  unsigned leafAgreed(unsigned Bits) const {
    return LeafBits ? std::min(LeafBits, Bits) : Bits;
  }

  Bounds rangeOf(const Value &V) const {
    return constant_division::bounds(V.F, Range.Low, Range.High);
  }

  /// Whether \p V's word read unsigned (or signed) is its Form's value.
  bool reads(const Value &V, bool Signed) const {
    return V.exact() && within(rangeOf(V), wordRange(V.Bits, Signed));
  }

  /// A constant of an operation of \p Bits: of its two readings, the nearer
  /// to zero; either holds the word's bits.
  static Value constantOf(const MedVar &C, unsigned Bits) {
    const APInt Raw(kBits, C.ConstVal);
    const APInt Unsigned = word(Raw, Bits, false);
    const APInt Signed = word(Raw, Bits, true);
    Value V;
    V.F = constant_division::constant(
        Signed.isNegative() && Signed.abs().ult(Unsigned) ? Signed : Unsigned);
    V.Bits = V.Agreed = Bits;
    return V;
  }

  /// The value of a region constant's word after \p Apply, region by region.
  template <typename Fn>
  static std::optional<Value> eachRegion(const Value &A, unsigned Bits,
                                         Fn &&Apply) {
    if (!A.F.isRegionConstant() || !A.exact())
      return std::nullopt;
    Value Out;
    Out.Bits = Out.Agreed = Bits;
    for (unsigned R = 0; R < constant_division::Regions; ++R)
      Out.F.Outer[R] = Apply(A.F.Outer[R]);
    return Out;
  }

  std::optional<Value> read(const MedVar &V, unsigned Depth);
  std::optional<Value> readOp(const MedOp &Op, unsigned Depth);
  const MedOp *definition(const MedVar &V) const;
  std::optional<Value> average(const MedOp &Op, unsigned Depth);
};

std::optional<Value> Reader::read(const MedVar &V, unsigned Depth) {
  if (!isIntegerSize(V.Size))
    return std::nullopt;
  const unsigned Bits = 8u * V.Size;
  if (V.isConst())
    return constantOf(V, Bits);
  if (keyOf(V) == keyOf(Leaf)) {
    Value X;
    X.F = constant_division::leaf();
    X.Bits = Bits;
    X.Agreed = leafAgreed(Bits);
    return X;
  }
  // A wider live-in value of the dividend's register holds the dividend in
  // its low bytes.  A version-zero register the function defines is no
  // live-in.
  if (isEntryRegister(V) && isEntryRegister(Leaf) && V.Size > Leaf.Size &&
      !Defs.count(keyOf(V)) && !Defs.count(keyOf(Leaf)) &&
      isSameRegisterLowSlice(Leaf.RegOff, Leaf.Size, V.RegOff, V.Size, 0)) {
    Value X;
    X.F = constant_division::leaf();
    X.Bits = Bits;
    X.Agreed = leafAgreed(8u * Leaf.Size);
    return X;
  }
  if (Depth >= limits::ir::kConstantDivisionDefinitionDepth || !Work)
    return std::nullopt;
  const auto Known = Memo.find(keyOf(V));
  if (Known != Memo.end())
    return Known->second;
  const auto Def = Defs.find(keyOf(V));
  if (Def == Defs.end())
    return std::nullopt;
  --Work;
  std::optional<Value> Read = readOp(*Def->second, Depth + 1);
  if (Read && Read->exact() && Read->F == constant_division::leaf() &&
      within(rangeOf(*Read), wordRange(Read->Bits, Range.Low.isNegative())))
    Views.push_back(V);
  Memo[keyOf(V)] = Read;
  return Read;
}

/// The operation computing \p V, past copies and the widening of a value
/// read back at its own width, as x86-64 writes 32-bit registers.
const MedOp *Reader::definition(const MedVar &V) const {
  MedVar At = V;
  for (unsigned Step = 0; Step < 8; ++Step) {
    const auto Def = Defs.find(keyOf(At));
    if (Def == Defs.end())
      return nullptr;
    const MedOp &Op = *Def->second;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
        !Op.Inputs[0].isConst() && Op.Inputs[0].Size == At.Size) {
      At = Op.Inputs[0];
      continue;
    }
    if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0) {
      const auto Wide = Defs.find(keyOf(Op.Inputs[0]));
      if (Wide != Defs.end() && Wide->second->Opcode == NdOp::INT_ZEXT &&
          Wide->second->NumInputs == 1 &&
          Wide->second->Inputs[0].Size == At.Size &&
          !Wide->second->Inputs[0].isConst()) {
        At = Wide->second->Inputs[0];
        continue;
      }
    }
    return &Op;
  }
  return nullptr;
}

/// ((u - q) >> 1) + q, the adder of a multiplier one bit too wide, is
/// floor((u + q) / 2) for whole u and q.
std::optional<Value> Reader::average(const MedOp &Op, unsigned Depth) {
  for (unsigned Side = 0; Side < 2; ++Side) {
    const MedVar &Half = Op.Inputs[Side], &Q = Op.Inputs[1 - Side];
    const MedOp *Shift = definition(Half);
    if (Q.isConst() || !Shift || Shift->Opcode != NdOp::INT_RIGHT ||
        Shift->NumInputs != 2 || !Shift->Inputs[1].isConst() ||
        Shift->Inputs[1].ConstVal != 1)
      continue;
    const MedOp *Diff = definition(Shift->Inputs[0]);
    if (!Diff || Diff->Opcode != NdOp::INT_SUB || Diff->NumInputs != 2)
      continue;
    const std::optional<Value> D = read(Shift->Inputs[0], Depth);
    const std::optional<Value> U = read(Diff->Inputs[0], Depth);
    const std::optional<Value> QV = read(Q, Depth);
    const std::optional<Value> Less = read(Diff->Inputs[1], Depth);
    // The value subtracted is the one added; the shift is logical, so
    // u - q must be a whole word's unsigned value.
    if (!D || !U || !QV || !Less || !reads(*D, false) || !U->exact() ||
        !QV->exact() || !Less->exact() || !(QV->F == Less->F))
      continue;
    const std::optional<Form> Sum = constant_division::add(U->F, QV->F);
    const std::optional<Form> Half2 =
        Sum ? constant_division::floorShift(*Sum, 1) : std::nullopt;
    if (!Half2)
      continue;
    Value Out;
    Out.F = *Half2;
    Out.Bits = Out.Agreed = 8u * Op.Output.Size;
    return Out;
  }
  return std::nullopt;
}

std::optional<Value> Reader::readOp(const MedOp &Op, unsigned Depth) {
  if (Op.MemoryOrdering != NdMemoryOrdering::None ||
      !Op.IntrinsicOutputs.empty() || !isIntegerSize(Op.Output.Size))
    return std::nullopt;
  const unsigned Bits = 8u * Op.Output.Size;
  const auto Input = [&](unsigned I) -> std::optional<Value> {
    if (I >= Op.NumInputs)
      return std::nullopt;
    const MedVar &In = Op.Inputs[I];
    if (!In.isConst())
      return read(In, Depth);
    // A constant has its own width, else its operation's, or that of the
    // value a comparison sets it against.
    unsigned Width = Bits;
    if (isIntegerSize(In.Size))
      Width = 8u * In.Size;
    else if (Op.NumInputs == 2 && isIntegerSize(Op.Inputs[1 - I].Size) &&
             !Op.Inputs[1 - I].isConst())
      Width = 8u * Op.Inputs[1 - I].Size;
    return constantOf(In, Width);
  };
  const auto ShiftAmount = [&]() -> std::optional<unsigned> {
    if (Op.NumInputs != 2 || !Op.Inputs[1].isConst() ||
        Op.Inputs[1].ConstVal >= Bits)
      return std::nullopt;
    return unsigned(Op.Inputs[1].ConstVal);
  };
  const auto Make = [&](std::optional<Form> F,
                        unsigned Agreed) -> std::optional<Value> {
    if (!F)
      return std::nullopt;
    Value Out;
    Out.F = std::move(*F);
    Out.Bits = Bits;
    Out.Agreed = std::min(Agreed, Bits);
    // A number in each region is any of those its agreed bits hold: take
    // the one nearest zero, as a sign mask widened and read back is -1.
    if (Out.F.isRegionConstant() && Out.Agreed)
      for (unsigned R = 0; R < constant_division::Regions; ++R)
        Out.F.Outer[R] = word(Out.F.Outer[R], Out.Agreed, true);
    return Out;
  };
  switch (Op.Opcode) {
  case NdOp::COPY: {
    std::optional<Value> A = Input(0);
    if (!A || A->Bits != Bits)
      return std::nullopt;
    return A;
  }
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT: {
    std::optional<Value> A = Input(0);
    if (!A)
      return std::nullopt;
    const bool Signed = Op.Opcode == NdOp::INT_SEXT;
    // A constant becomes the number its word reads as.
    if (std::optional<Value> Constant = eachRegion(
            *A, Bits, [&](const APInt &V) { return word(V, A->Bits, Signed); }))
      return Constant;
    // Where the word reads as the value, the wider word holds it whole;
    // otherwise its low bytes still agree with the value below Agreed, as
    // they do where x86-64 widens a 32-bit result and reads it back.
    return Make(A->F, reads(*A, Signed) ? Bits : A->Agreed);
  }
  case NdOp::SUBBYTES: {
    std::optional<Value> A = Input(0);
    if (!A || Op.NumInputs != 2 || !Op.Inputs[1].isConst())
      return std::nullopt;
    const uint64_t Offset = Op.Inputs[1].ConstVal;
    if (Offset == 0)
      return Make(A->F, A->Agreed);
    // Bits [8k, 8k + n) of a word agreeing with V below Agreed are those of
    // floor(V / 2^8k), whatever V's sign, where they lie below Agreed.
    if (Offset * 8 + Bits > A->Bits || A->Agreed <= Offset * 8)
      return std::nullopt;
    return Make(constant_division::floorShift(A->F, unsigned(Offset * 8)),
                unsigned(A->Agreed - Offset * 8));
  }
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (Op.Opcode == NdOp::INT_ADD)
      if (std::optional<Value> Averaged = average(Op, Depth))
        return Averaged;
    std::optional<Value> A = Input(0), B = Input(1);
    if (!A || !B)
      return std::nullopt;
    const Form Right = Op.Opcode == NdOp::INT_SUB
                           ? constant_division::scale(B->F, number(-1))
                           : B->F;
    return Make(constant_division::add(A->F, Right),
                std::min(A->Agreed, B->Agreed));
  }
  case NdOp::INT_NEGATE: {
    std::optional<Value> A = Input(0);
    if (!A)
      return std::nullopt;
    return Make(constant_division::scale(A->F, number(-1)), A->Agreed);
  }
  case NdOp::INT_MULT: {
    std::optional<Value> A = Input(0), B = Input(1);
    if (!A || !B)
      return std::nullopt;
    if (A->F.isRegionConstant() && !B->F.isRegionConstant())
      std::swap(A, B);
    // A constant multiplier is one number in every region.
    const APInt &K = B->F.Outer[constant_division::Below];
    if (!B->F.isRegionConstant() || B->F.Outer[constant_division::Zero] != K ||
        B->F.Outer[constant_division::Above] != K)
      return std::nullopt;
    return Make(constant_division::scale(A->F, K),
                std::min(A->Agreed, B->Agreed));
  }
  case NdOp::INT_LEFT: {
    std::optional<Value> A = Input(0);
    const std::optional<unsigned> K = ShiftAmount();
    if (!A || !K)
      return std::nullopt;
    // The low K bits are zero in the word and in K multiples of 2^K alike:
    // the bits agreed on move up with the shift.
    return Make(constant_division::scale(A->F, pow2Bits(*K)), A->Agreed + *K);
  }
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR: {
    std::optional<Value> A = Input(0);
    const std::optional<unsigned> K = ShiftAmount();
    const bool Arithmetic = Op.Opcode == NdOp::INT_ASHR;
    if (!A || !K)
      return std::nullopt;
    if (std::optional<Value> Constant =
            eachRegion(*A, Bits, [&](const APInt &V) {
              return word(V, Bits, Arithmetic).ashr(*K);
            }))
      return Constant;
    // The sign bit: 1, or all ones, where the value is below zero.
    if (*K + 1 == Bits && reads(*A, true))
      if (std::optional<Form> Sign =
              constant_division::negative(A->F, Range.Low, Range.High))
        return Make(constant_division::scale(*Sign, Arithmetic ? number(-1)
                                                               : number(1)),
                    Bits);
    if (reads(*A, Arithmetic))
      return Make(constant_division::floorShift(A->F, *K), Bits);
    // Whatever the shift fills in above, its low bits are those of
    // floor(V / 2^K) below Agreed - K: a signed product's high half taken
    // by a logical shift and a narrower read is one.
    if (A->Agreed <= *K)
      return std::nullopt;
    return Make(constant_division::floorShift(A->F, *K), A->Agreed - *K);
  }
  case NdOp::INT_AND: {
    if (Op.NumInputs == 2 && !Op.Inputs[0].isConst() &&
        keyOf(Op.Inputs[0]) == keyOf(Op.Inputs[1]))
      return Input(0);
    std::optional<Value> A = Input(0), B = Input(1);
    if (!A || !B)
      return std::nullopt;
    if (A->F.isRegionConstant() && !B->F.isRegionConstant())
      std::swap(A, B);
    if (!B->F.isRegionConstant() || !B->exact())
      return std::nullopt;
    const APInt Mask = word(B->F.Outer[constant_division::Below], Bits, false);
    if (B->F.Outer[constant_division::Zero] != B->F.Outer[0] ||
        B->F.Outer[constant_division::Above] != B->F.Outer[0])
      return std::nullopt;
    if (std::optional<Value> Constant =
            eachRegion(*A, Bits, [&](const APInt &V) {
              return word(V, Bits, false) & Mask;
            }))
      return Constant;
    if (!A->exact())
      return std::nullopt;
    // A mask's bits above every bit V can set are free: V reads alike under
    // any of them, as it does under ones.
    APInt Effective = Mask;
    const Bounds R = rangeOf(*A);
    if (!R.Low.isNegative() && R.High.ult(pow2Bits(Bits)))
      Effective |= pow2Bits(Bits) - pow2Bits(R.High.getActiveBits());
    const APInt Kept = (pow2Bits(Bits) - 1) & ~Effective;
    if (Kept.isZero())
      return A;
    // Clearing the low k bits keeps 2^k * floor(V / 2^k).
    if (!(Kept + 1).isPowerOf2())
      return std::nullopt;
    const unsigned Low = (Kept + 1).logBase2();
    const std::optional<Form> Floor = constant_division::floorShift(A->F, Low);
    if (!Floor)
      return std::nullopt;
    return Make(constant_division::scale(*Floor, pow2Bits(Low)), Bits);
  }
  case NdOp::BOOL_NOT: {
    std::optional<Value> A = Input(0);
    if (!A)
      return std::nullopt;
    return eachRegion(*A, Bits, [&](const APInt &V) {
      return V.isZero() ? number(1) : number(0);
    });
  }
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL: {
    std::optional<Value> A = Input(0), B = Input(1);
    const bool Signed =
        Op.Opcode == NdOp::INT_SLESS || Op.Opcode == NdOp::INT_SLESSEQUAL;
    if (!A || !B || !reads(*A, Signed) || !reads(*B, Signed))
      return std::nullopt;
    std::optional<Form> Difference = constant_division::add(
        A->F, constant_division::scale(B->F, number(-1)));
    // a <= b is a - b - 1 < 0.
    if (Difference &&
        (Op.Opcode == NdOp::INT_SLESSEQUAL || Op.Opcode == NdOp::INT_LESSEQUAL))
      Difference = constant_division::add(
          *Difference, constant_division::constant(number(-1)));
    return Make(Difference ? constant_division::negative(*Difference, Range.Low,
                                                         Range.High)
                           : std::nullopt,
                Bits);
  }
  case NdOp::SELECT: {
    std::optional<Value> C = Input(0), T = Input(1), E = Input(2);
    if (!C || !T || !E || !C->F.isRegionConstant() || !C->exact())
      return std::nullopt;
    Form Picked = E->F;
    bool Same = T->F.Scale == E->F.Scale && T->F.Linear == E->F.Linear &&
                (!T->F.hasFloor() || T->F.sameFloor(E->F));
    for (unsigned R = 0; R < constant_division::Regions; ++R) {
      const APInt &Choice = C->F.Outer[R];
      if (!Choice.isZero() && !Choice.isOne())
        return std::nullopt;
      if (Choice.isOne())
        Picked.Outer[R] = T->F.Outer[R];
    }
    // Different values in each arm take one arm in every region.
    if (!Same) {
      const APInt &First = C->F.Outer[0];
      if (C->F.Outer[1] != First || C->F.Outer[2] != First)
        return std::nullopt;
      Picked = First.isOne() ? T->F : E->F;
    }
    return Make(Picked, std::min(T->Agreed, E->Agreed));
  }
  default:
    return std::nullopt;
  }
}

/// Whether \p Op may compute the last step of a constant division.
bool isResultOperation(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::SUBBYTES:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_NEGATE:
    return true;
  default:
    return false;
  }
}

/// The values a root's computation reads without an operation the Reader
/// follows, and whether it multiplies by a constant other than a power of
/// two or shifts arithmetically, as only a division's computation of
/// interest does.
struct RootInputs {
  llvm::SmallVector<MedVar, 2> Leaves;
  bool Divides = false;
};

/// The constant \p V is, directly or widened: a wide multiplication's
/// operand is a constant extended into a temporary.
std::optional<uint64_t>
constantOperand(const llvm::DenseMap<VarKey, const MedOp *> &Defs,
                const MedVar &V) {
  MedVar At = V;
  // A constant a register holds reaches a multiplication through copies and
  // widenings, as MIPS loads its multiplier into one.
  for (unsigned Step = 0; Step < 4; ++Step) {
    if (At.isConst())
      return At.ConstVal;
    const auto Def = Defs.find(keyOf(At));
    if (Def == Defs.end())
      return std::nullopt;
    const MedOp &Op = *Def->second;
    if ((Op.Opcode != NdOp::INT_ZEXT && Op.Opcode != NdOp::INT_SEXT &&
         Op.Opcode != NdOp::COPY) ||
        Op.NumInputs != 1)
      return std::nullopt;
    At = Op.Inputs[0];
  }
  return std::nullopt;
}

void collect(const llvm::DenseMap<VarKey, const MedOp *> &Defs, const MedVar &V,
             unsigned Depth, RootInputs &Out,
             llvm::DenseMap<VarKey, bool> &Seen, unsigned &Work) {
  if (V.isConst() || !Seen.try_emplace(keyOf(V), true).second)
    return;
  const auto Def = Defs.find(keyOf(V));
  const MedOp *Op = Def == Defs.end() ? nullptr : Def->second;
  bool Followed = false;
  if (Op && Depth < limits::ir::kConstantDivisionDefinitionDepth && Work) {
    switch (Op->Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::SUBBYTES:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_NEGATE:
    case NdOp::INT_MULT:
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR:
    case NdOp::INT_AND:
    case NdOp::BOOL_NOT:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::SELECT:
      Followed = true;
      break;
    default:
      break;
    }
    // A mask of low bits narrower than its word makes a dividend of its
    // own.
    if (Op->Opcode == NdOp::INT_AND && Op->NumInputs == 2 &&
        Op->Inputs[1].isConst() && !Op->Inputs[0].isConst() &&
        isLowMask(Op->Inputs[1].ConstVal, Op->Output.Size))
      Followed = false;
  }
  if (!Followed) {
    Out.Leaves.push_back(V);
    return;
  }
  --Work;
  if (Op->Opcode == NdOp::INT_ASHR || Op->Opcode == NdOp::SELECT)
    Out.Divides = true;
  if (Op->Opcode == NdOp::INT_MULT)
    for (unsigned I = 0; I < Op->NumInputs; ++I)
      if (const std::optional<uint64_t> K =
              constantOperand(Defs, Op->Inputs[I]);
          K && (*K & (*K - 1)) != 0)
        Out.Divides = true;
  for (unsigned I = 0; I < Op->NumInputs; ++I)
    collect(Defs, Op->Inputs[I], Depth + 1, Out, Seen, Work);
}

/// The one dividend of \p In's leaves: the only one, or the narrowest of
/// entry values of one register's low bytes.
std::optional<MedVar>
dividendOf(const llvm::DenseMap<VarKey, const MedOp *> &Defs,
           const RootInputs &In) {
  if (In.Leaves.empty())
    return std::nullopt;
  const MedVar *Narrowest = &In.Leaves.front();
  for (const MedVar &V : In.Leaves)
    if (V.Size < Narrowest->Size)
      Narrowest = &V;
  for (const MedVar &V : In.Leaves)
    if (&V != Narrowest &&
        !(isEntryRegister(V) && isEntryRegister(*Narrowest) &&
          !Defs.count(keyOf(V)) && !Defs.count(keyOf(*Narrowest)) &&
          V.Size > Narrowest->Size &&
          isSameRegisterLowSlice(Narrowest->RegOff, Narrowest->Size, V.RegOff,
                                 V.Size, 0)))
      return std::nullopt;
  return *Narrowest;
}

/// The values a leaf holds: those of its word, or below the mask that
/// defines it.
std::optional<Bounds>
leafRange(const llvm::DenseMap<VarKey, const MedOp *> &Defs, const MedVar &Leaf,
          bool Signed, unsigned LeafBits = 0) {
  if (!isIntegerSize(Leaf.Size) || Leaf.Size > 8)
    return std::nullopt;
  if (LeafBits)
    return wordRange(LeafBits, Signed);
  const auto Def = Defs.find(keyOf(Leaf));
  if (Def != Defs.end() && Def->second->Opcode == NdOp::INT_AND &&
      Def->second->NumInputs == 2 && Def->second->Inputs[1].isConst() &&
      isLowMask(Def->second->Inputs[1].ConstVal, Leaf.Size)) {
    if (Signed)
      return std::nullopt;
    Bounds B;
    B.High = APInt(kBits, Def->second->Inputs[1].ConstVal);
    return B;
  }
  return wordRange(8u * Leaf.Size, Signed);
}

struct Rewrite {
  size_t Block = 0, Index = 0;
  NdOp Opcode = NdOp::NOP;
  MedVar Dividend;
  MedVar Divisor;
  /// INT_ZEXT or INT_SEXT where the root is wider than the dividend: the
  /// division runs at the dividend's width, before the root, which extends
  /// its result.
  NdOp Extend = NdOp::NOP;
  /// The register whose low bytes hold a dividend no value of the function
  /// does: a SUBBYTES of it, before the division, makes the dividend.
  std::optional<MedVar> ViewOf;
};

} // namespace

bool recoverConstantDivisions(MedFunc &Func,
                              llvm::function_ref<int()> NewTempId) {
  // Without SSA a value has no one definition to read.
  if (Func.SkippedSSA)
    return false;
  llvm::DenseMap<VarKey, const MedOp *> Defs;
  bool Candidates = false;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead || !Op.Output.Size || Op.Output.isConst())
        continue;
      // An entry live-in copy of a register into itself declares the
      // incoming value; it computes nothing of it.
      bool Declares = false;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Declares = Declares || (!Op.Inputs[I].isConst() &&
                                keyOf(Op.Inputs[I]) == keyOf(Op.Output));
      if (Declares)
        continue;
      Defs[keyOf(Op.Output)] = &Op;
      if (Op.Opcode == NdOp::INT_ASHR || Op.Opcode == NdOp::INT_MULT)
        Candidates = true;
    }
  if (!Candidates)
    return false;
  unsigned Work = limits::ir::kConstantDivisionFunctionWork;
  std::vector<Rewrite> Rewrites;
  for (size_t BlockIndex = 0; BlockIndex < Func.Blocks.size(); ++BlockIndex)
    for (size_t OpIndex = 0; OpIndex < Func.Blocks[BlockIndex].Ops.size();
         ++OpIndex) {
      const MedOp &Op = Func.Blocks[BlockIndex].Ops[OpIndex];
      if (!Work)
        break;
      if (Op.Dead || !isResultOperation(Op.Opcode) ||
          (Op.Output.Kind != MedVar::Reg && Op.Output.Kind != MedVar::Temp) ||
          !isIntegerSize(Op.Output.Size) || Op.Output.Size > 8)
        continue;
      RootInputs In;
      llvm::DenseMap<VarKey, bool> Seen;
      collect(Defs, Op.Output, 0, In, Seen, Work);
      const std::optional<MedVar> Leaf = dividendOf(Defs, In);
      if (!In.Divides || !Leaf)
        continue;
      // A 64-bit register's low half divides where the code reads no more
      // of it, as RISC-V shifts a 32-bit value up before mulhu.
      std::optional<Rewrite> Found;
      for (unsigned Narrow : {0u, 32u})
        for (bool Signed : {false, true}) {
          if (Found || (Narrow && 8u * Leaf->Size <= Narrow))
            break;
          const std::optional<Bounds> Range =
              leafRange(Defs, *Leaf, Signed, Narrow);
          if (!Range)
            continue;
          Reader Read(Defs, *Leaf, *Range, Work, Narrow);
          const std::optional<Value> Root = Read.read(Op.Output);
          if (!Root || !Root->exact())
            continue;
          const std::optional<Division> Proved = constant_division::prove(
              Root->F, Range->Low, Range->High, Signed);
          if (!Proved)
            continue;
          // A shift or mask of an unsigned value is what C writes for it.
          const APInt Magnitude = Proved->Divisor.abs();
          if (!Signed && Magnitude.isPowerOf2())
            break;
          // The dividend is a value of the operation's width that reads as x
          // there, and the divisor a word that reads as the divisor.  A wider
          // root is the dividend's quotient, or remainder, extended: it fits
          // the dividend's width in the dividend's signedness.
          const unsigned LeafBits = Narrow ? Narrow : 8u * Leaf->Size;
          const uint16_t LeafBytes = static_cast<uint16_t>(LeafBits / 8);
          uint16_t Width = Op.Output.Size;
          std::optional<MedVar> Dividend;
          std::optional<MedVar> ViewOf;
          NdOp Extend = NdOp::NOP;
          // A view the code reads of a narrower dividend, else one to make.
          if (Narrow) {
            for (const MedVar &View : Read.Views)
              if (!Dividend && View.Size == LeafBytes)
                Dividend = View;
            if (!Dividend)
              ViewOf = *Leaf;
          }
          if (LeafBytes == Op.Output.Size) {
            if (!Narrow)
              Dividend = *Leaf;
          } else if (LeafBytes < Op.Output.Size &&
                     word(Proved->Divisor, LeafBits, Signed) ==
                         Proved->Divisor) {
            if (!Narrow)
              Dividend = *Leaf;
            Width = LeafBytes;
            Extend = Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT;
          } else if (Narrow) {
            break;
          }
          if (ViewOf)
            Dividend = *ViewOf;
          for (const MedVar &View : Read.Views)
            if (!Dividend && View.Size == Op.Output.Size)
              Dividend = View;
          if (!Dividend ||
              word(Proved->Divisor, 8u * Width, Signed) != Proved->Divisor)
            break;
          Rewrite R;
          R.Block = BlockIndex;
          R.Index = OpIndex;
          R.Extend = Extend;
          R.Opcode = Proved->Remainder
                         ? (Signed ? NdOp::INT_SREM : NdOp::INT_REM)
                         : (Signed ? NdOp::INT_SDIV : NdOp::INT_DIV);
          R.Dividend = *Dividend;
          R.Divisor = MedVar::makeConst(
              Proved->Divisor.trunc(8u * Width).zext(64).getZExtValue(), Width,
              ConstantAddressProvenance::Scalar);
          R.Divisor.TheArch = Op.Output.TheArch;
          R.ViewOf = ViewOf;
          Found = R;
        }
      if (Found)
        Rewrites.push_back(*Found);
    }
  // Without the converter's numbering, new temporaries follow every one the
  // function names.
  int NextTemp = 0;
  if (!NewTempId)
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Kind == MedVar::Temp)
          NextTemp = std::max(NextTemp, Op.Output.Id + 1);
  // Later operations first, so an insertion leaves the earlier indexes.
  std::sort(Rewrites.begin(), Rewrites.end(),
            [](const Rewrite &A, const Rewrite &B) {
              return std::tie(A.Block, A.Index) > std::tie(B.Block, B.Index);
            });
  const auto Temporary = [&](const MedVar &Like, uint16_t Size) {
    MedVar Temp;
    Temp.Kind = MedVar::Temp;
    Temp.TheArch = Like.TheArch;
    Temp.Id = NewTempId ? NewTempId() : NextTemp++;
    Temp.SSAVer = 1;
    Temp.Size = Size;
    return Temp;
  };
  for (const Rewrite &R : Rewrites) {
    std::vector<MedOp> &Ops = Func.Blocks[R.Block].Ops;
    const va_t Addr = Ops[R.Index].Addr;
    // The dividend's low bytes, where the code holds them in no value.
    std::optional<MedOp> View;
    MedVar Dividend = R.Dividend;
    if (R.ViewOf) {
      View.emplace();
      View->Opcode = NdOp::SUBBYTES;
      View->Addr = Addr;
      View->Output = Temporary(*R.ViewOf, R.Divisor.Size);
      View->addInput(*R.ViewOf);
      View->addInput(MedVar::makeConst(0, 4));
      Dividend = View->Output;
    }
    MedOp Division;
    Division.Opcode = R.Opcode;
    Division.Addr = Addr;
    Division.addInput(Dividend);
    Division.addInput(R.Divisor);
    if (R.Extend == NdOp::NOP) {
      MedOp &Root = Ops[R.Index];
      Root.Opcode = R.Opcode;
      Root.Inputs = std::move(Division.Inputs);
      Root.NumInputs = Division.NumInputs;
      if (View)
        Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(R.Index),
                   std::move(*View));
      continue;
    }
    const MedVar Quotient = Temporary(Dividend, R.Divisor.Size);
    Division.Output = Quotient;
    MedOp &Root = Ops[R.Index];
    Root.Opcode = R.Extend;
    Root.Inputs = MedOp::InputStorage(MedOp::InlineInputs);
    Root.NumInputs = 0;
    Root.addInput(Quotient);
    Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(R.Index),
               std::move(Division));
    if (View)
      Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(R.Index),
                 std::move(*View));
  }
  return !Rewrites.empty();
}

} // namespace neverd
