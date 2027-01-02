//===- HighExprSimplify.cpp - Expression simplification for HighIR --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Algebraic and boolean expression simplification:
///   - Double negation elimination (!(!x) → x)
///   - Comparison negation folding (!(a < b) → b <= a)
///   - Identity/zero elimination  (x + 0 → x, x * 1 → x)
///   - Subtraction-to-comparison folding  ((a - b) == 0 → a == b)
///   - Order/equality merging  (c <= x && x != c → c < x)
///   - Negative constant folding  (x + (-N) → x - N)
///   - Sub-piece identity elimination  (SUBBYTES((u64)x, 0) → x)
///   - Truncation narrowing  ((u32)((u64)a + (u64)b) → a + b)
///
//===----------------------------------------------------------------------===//

#include "../HighMemoryBoundary.h"
#include "../HighSignedOrder.h"
#include "HighDCEDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/high/HighIntegerProjection.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/X86/Win64CallStackInput.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <bit>
#include <functional>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd {

// Register reconstruction often concatenates adjacent byte slices of the
// same scalar. Fold only direct local reads: two identical-looking loads or
// calls need not observe the same value. Keep the result's integer type when
// replacing a full-width reconstruction, including its unsigned interpretation.
static ExprPtr joinLocalSlices(const ExprPtr &E) {
  if (E->Kind != ExprKind::BinOp || E->Op != NdOp::CONCAT ||
      E->Operands.size() != 2 || !E->Type || E->Type->Kind != NdTypeKind::Int ||
      !E->Type->Size || E->Type->Size > 8 || !E->IntrinsicOutputs.empty() ||
      E->MemoryOrdering != NdMemoryOrdering::None ||
      E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return nullptr;
  auto IsSlice = [](const ExprPtr &S) {
    if (!S || S->Kind != ExprKind::BinOp || S->Op != NdOp::SUBBYTES ||
        S->Operands.size() != 2 || !S->Type ||
        S->Type->Kind != NdTypeKind::Int || !S->Type->Size ||
        !S->IntrinsicOutputs.empty() ||
        S->MemoryOrdering != NdMemoryOrdering::None ||
        S->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    const auto &Base = S->Operands[0];
    const auto &Offset = S->Operands[1];
    return Base && Base->Kind == ExprKind::Var && Base->Operands.empty() &&
           Base->IntrinsicOutputs.empty() && Base->Type &&
           Base->Type->Kind == NdTypeKind::Int &&
           Base->Type->Size == Base->Var.Size && Base->Type->Size <= 8 &&
           Base->MemoryOrdering == NdMemoryOrdering::None &&
           Base->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Offset && Offset->Kind == ExprKind::Const &&
           Offset->Operands.empty() && Offset->Type &&
           Offset->Type->Kind == NdTypeKind::Int &&
           Offset->ConstVal <= Base->Type->Size &&
           S->Type->Size <= Base->Type->Size - Offset->ConstVal;
  };
  const auto &High = E->Operands[0], &Low = E->Operands[1];
  if (!IsSlice(High) || !IsSlice(Low) ||
      !High->Operands[0]->structuralEq(*Low->Operands[0]) ||
      High->Operands[0]->Type->IsSigned != Low->Operands[0]->Type->IsSigned ||
      High->Operands[1]->ConstVal !=
          Low->Operands[1]->ConstVal + Low->Type->Size ||
      E->Type->Size != High->Type->Size + Low->Type->Size)
    return nullptr;
  const auto &Base = Low->Operands[0];
  auto Result = std::make_shared<HighExpr>();
  Result->Type = E->Type;
  if (Low->Operands[1]->ConstVal == 0 && E->Type->Size == Base->Type->Size) {
    if (E->Type->IsSigned == Base->Type->IsSigned)
      return Base;
    Result->Kind = ExprKind::Cast;
    Result->CastTo = E->Type;
    Result->Operands = {Base};
  } else {
    Result->Kind = ExprKind::BinOp;
    Result->Op = NdOp::SUBBYTES;
    Result->Operands = {Base, Low->Operands[1]};
  }
  return Result;
}

/// Nothing in \p E can be observed except its value: no call, memory access
/// or atomic.  Only such a subexpression may be dropped as irrelevant.
static bool isEffectFree(const ExprPtr &E) {
  size_t Budget = ::neverd::limits::ir::kHighExprSimplifyIsEffectFreeBudget;
  return discardableIntegerValue(E, Budget);
}

// Numeric identities apply to ordinary integers. A symbol can have a zero
// or one image address and still denote a different value after relocation.
static bool isPlainInteger(const ExprPtr &E) {
  return E && E->Type && E->Type->Kind == NdTypeKind::Int && E->Type->Size &&
         E->IntrinsicId == Intrinsic::None && E->IntrinsicOutputs.empty() &&
         E->MemoryOrdering == NdMemoryOrdering::None &&
         E->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         !E->SourcePointerType && !E->IndirectTarget &&
         E->AddressOwnerVA == InvalidVA &&
         !isAddressProvenance(E->ConstProvenance);
}

static bool isScalarLiteral(const ExprPtr &E) {
  return E && E->Kind == ExprKind::Const && E->Operands.empty() &&
         isPlainInteger(E);
}

/// Bits of a scalar literal that fits in the HighIR constant payload.
static uint64_t literalBits(const ExprPtr &C) {
  return C->ConstVal & llvm::maskTrailingOnes<uint64_t>(C->Type->Size * 8);
}

// A bitwise immediate applied to one slice updates exactly those bits
// in the reconstructed value. Keep the neighbouring slice unchanged
// with the operation's identity (ones for AND, zero for OR and XOR).
// Reuse the adjacency and local-identity proof above before moving bits.
static ExprPtr joinUpdatedSlices(const ExprPtr &E) {
  if (E->Kind != ExprKind::BinOp || E->Op != NdOp::CONCAT ||
      E->Operands.size() != 2 || !isPlainInteger(E) || E->Type->Size > 8)
    return nullptr;
  const auto &High = E->Operands[0], &Low = E->Operands[1];
  auto Update = [](const ExprPtr &Part) {
    return Part && Part->Kind == ExprKind::BinOp &&
           (Part->Op == NdOp::INT_OR || Part->Op == NdOp::INT_XOR ||
            Part->Op == NdOp::INT_AND) &&
           Part->Operands.size() == 2 && isPlainInteger(Part) &&
           isPlainInteger(Part->Operands[0]) &&
           isScalarLiteral(Part->Operands[1]) &&
           Part->Type->Size == Part->Operands[0]->Type->Size &&
           Part->Type->Size == Part->Operands[1]->Type->Size;
  };
  const bool UpdateHigh = Update(High), UpdateLow = Update(Low);
  if ((!UpdateHigh && !UpdateLow) ||
      (UpdateHigh && UpdateLow && High->Op != Low->Op))
    return nullptr;
  const auto &Hi = UpdateHigh ? High->Operands[0] : High;
  const auto &Lo = UpdateLow ? Low->Operands[0] : Low;
  auto Local = [](const ExprPtr &Part) {
    if (!isPlainInteger(Part) || Part->Kind != ExprKind::BinOp ||
        Part->Op != NdOp::SUBBYTES || Part->Operands.size() != 2 ||
        !isScalarLiteral(Part->Operands[1]))
      return false;
    const auto &V = Part->Operands[0];
    return isPlainInteger(V) && V->Kind == ExprKind::Var &&
           (V->Var.Kind == MedVar::Temp || V->Var.Kind == MedVar::Reg ||
            V->Var.Kind == MedVar::Param);
  };
  if (!Local(Hi) || !Local(Lo))
    return nullptr;
  auto Joined = HighExpr::makeBinop(NdOp::CONCAT, Hi, Lo);
  Joined->Type = E->Type;
  auto Word = joinLocalSlices(Joined);
  if (!Word)
    return nullptr;
  const auto Op = UpdateHigh ? High->Op : Low->Op;
  auto Bits = [&](const ExprPtr &Part, bool Changed) -> uint64_t {
    if (Changed)
      return literalBits(Part->Operands[1]);
    return Op == NdOp::INT_AND
               ? llvm::maskTrailingOnes<uint64_t>(Part->Type->Size * 8)
               : 0;
  };
  const auto Mask =
      (Bits(High, UpdateHigh) << (Lo->Type->Size * 8)) | Bits(Low, UpdateLow);
  auto Value = HighExpr::makeBinop(Op, std::move(Word),
                                   HighExpr::makeConst(Mask, E->Type->Size));
  Value->Type = E->Type;
  return Value;
}

static bool isZeroConst(const ExprPtr &E) {
  return isScalarLiteral(E) && E->ConstVal == 0;
}

/// Whether integer \p E is 0 or 1, whatever it reads: a truth value, or an
/// extension, a selection or a bitwise combination of such values.
static bool zeroOrOne(const ExprPtr &E, unsigned Depth = 0) {
  if (!E || !E->Type || E->Type->Kind != NdTypeKind::Int || !E->Type->Size ||
      Depth > ::neverd::limits::ir::kHighExprSimplifyZeroOrOneDepthLimit)
    return false;
  switch (E->Kind) {
  case ExprKind::Const:
    return isScalarLiteral(E) && E->ConstVal <= 1;
  case ExprKind::Cast:
    return E->Operands.size() == 1 && zeroOrOne(E->Operands[0], Depth + 1);
  case ExprKind::UnaryOp:
    if (yieldsTruthValue(E->Op))
      return true;
    return (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT) &&
           E->Operands.size() == 1 && zeroOrOne(E->Operands[0], Depth + 1);
  case ExprKind::BinOp:
    if (yieldsTruthValue(E->Op))
      return true;
    if (E->Op == NdOp::SELECT)
      return E->Operands.size() == 3 && zeroOrOne(E->Operands[1], Depth + 1) &&
             zeroOrOne(E->Operands[2], Depth + 1);
    if (E->Operands.size() != 2)
      return false;
    // The low bytes of zero or one are that value.
    if (E->Op == NdOp::SUBBYTES)
      return isScalarLiteral(E->Operands[1]) && E->Operands[1]->ConstVal == 0 &&
             zeroOrOne(E->Operands[0], Depth + 1);
    if (E->Op == NdOp::INT_AND)
      return zeroOrOne(E->Operands[0], Depth + 1) ||
             zeroOrOne(E->Operands[1], Depth + 1);
    if (E->Op == NdOp::INT_OR || E->Op == NdOp::INT_XOR)
      return zeroOrOne(E->Operands[0], Depth + 1) &&
             zeroOrOne(E->Operands[1], Depth + 1);
    return false;
  default:
    return false;
  }
}

/// \p V, an integer of \p Ty's width, read as \p Ty.
static ExprPtr asIntegerType(const ExprPtr &V, const TypeRef &Ty) {
  if (V->Type->IsSigned == Ty->IsSigned)
    return V;
  auto Cast = std::make_shared<HighExpr>();
  Cast->Kind = ExprKind::Cast;
  Cast->Type = Cast->CastTo = Ty;
  Cast->Operands = {V};
  return Cast;
}

/// Numeric equality tests the complete word. A logical operation reads
/// whether that word is nonzero and produces exactly zero or one.
static ExprPtr foldTruthLiteral(const ExprPtr &E,
                                DiscardableIntegerValues &Discardability) {
  if (!isPlainInteger(E) || E->Type->Size != 1)
    return nullptr;
  auto literal = [&](bool Value) {
    auto C = HighExpr::makeConst(Value, E->Type->Size,
                                 ConstantAddressProvenance::Scalar);
    C->Type = E->Type;
    return C;
  };
  auto truth = [&](const ExprPtr &Value, bool Invert) -> ExprPtr {
    if (!isPlainInteger(Value) || Value->Type->Size > sizeof(uint64_t))
      return nullptr;
    if (isScalarLiteral(Value))
      return literal((literalBits(Value) != 0) != Invert);
    if (!Invert && Value->Type->Size == E->Type->Size && zeroOrOne(Value))
      return asIntegerType(Value, E->Type);
    auto Test =
        Invert ? HighExpr::makeUnary(NdOp::BOOL_NOT, Value)
               : HighExpr::makeBinop(
                     NdOp::INT_NOTEQUAL, Value,
                     HighExpr::makeConst(0, Value->Type->Size,
                                         ConstantAddressProvenance::Scalar));
    Test->Type = E->Type;
    return Test;
  };
  if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
      E->Operands.size() == 1) {
    const auto &X = E->Operands[0];
    if (isScalarLiteral(X))
      return truth(X, true);
    // !!x cannot return x itself when x still contains other bits.
    if (isPlainInteger(X) && X->Kind == ExprKind::UnaryOp &&
        X->Op == NdOp::BOOL_NOT && X->Operands.size() == 1)
      return truth(X->Operands[0], false);
    return nullptr;
  }
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
    return nullptr;
  const bool Equality = E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL;
  if (!Equality && E->Op != NdOp::INT_LESS && E->Op != NdOp::BOOL_AND &&
      E->Op != NdOp::BOOL_OR && E->Op != NdOp::BOOL_XOR)
    return nullptr;
  const bool Right = isScalarLiteral(E->Operands[1]);
  const auto &C = E->Operands[Right ? 1 : 0];
  const auto &V = E->Operands[Right ? 0 : 1];
  if (!isScalarLiteral(C) || C->Type->Size > sizeof(uint64_t) ||
      !isPlainInteger(V) || V->Type->Size > sizeof(uint64_t))
    return nullptr;
  // A fixed result does not imply that evaluating V is optional.
  auto fixed = [&](bool Value) -> ExprPtr {
    return Discardability.canDiscard(V) ? literal(Value) : nullptr;
  };
  const uint64_t K = literalBits(C);
  if (E->Op == NdOp::INT_LESS)
    return Right && !K && V->Type->Size == C->Type->Size ? fixed(false)
                                                         : nullptr;
  if (Equality) {
    if (V->Type->Size != C->Type->Size || !zeroOrOne(V))
      return nullptr;
    if (K > 1)
      return fixed(E->Op == NdOp::INT_NOTEQUAL);
    // Keep an existing full-width nonzero test as it is.
    if (V->Type->Size != E->Type->Size)
      return nullptr;
    return truth(V, E->Op == NdOp::INT_EQUAL ? K == 0 : K == 1);
  }
  if (E->Op == NdOp::BOOL_AND && !K)
    return fixed(false);
  if (E->Op == NdOp::BOOL_OR && K)
    return fixed(true);
  return truth(V, E->Op == NdOp::BOOL_XOR && K);
}

/// Comparing a captured word with its masked copy observes only changed bits.
/// Repeated loads, calls, narrowing views and address masks stay unchanged.
// Restore one word choice only from contiguous captured-local lanes with
// the same effect-free guard. Signed, moved and effectful lanes retain theirs.
static ExprPtr joinSelectedBytes(const ExprPtr &E,
                                 DiscardableIntegerValues &Discardability) {
  const auto Integer = [](const ExprPtr &V) {
    return V && V->Type && V->Type->Kind == NdTypeKind::Int && V->Type->Size &&
           V->MemoryOrdering == NdMemoryOrdering::None &&
           V->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           V->IntrinsicId == Intrinsic::None && V->IntrinsicOutputs.empty() &&
           !V->IndirectTarget;
  };
  if (!Integer(E) || E->Type->Size > sizeof(uint64_t) ||
      E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_OR && E->Op != NdOp::INT_ADD))
    return nullptr;
  const unsigned Bytes = E->Type->Size;
  const auto Constant = [&](const ExprPtr &V) {
    return Integer(V) && V->Kind == ExprKind::Const && V->Operands.empty() &&
           V->AddressOwnerVA == InvalidVA &&
           (V->ConstProvenance == ConstantAddressProvenance::Unknown ||
            V->ConstProvenance == ConstantAddressProvenance::Scalar);
  };
  struct Slice {
    ExprPtr Base;
    unsigned Low;
  };
  const auto ReadSlice = [&](ExprPtr V) -> std::optional<Slice> {
    if (!Integer(V))
      return std::nullopt;
    const unsigned Count = V->Type->Size;
    unsigned Low = 0;
    if (V->Kind == ExprKind::BinOp && V->Op == NdOp::SUBBYTES &&
        V->Operands.size() == 2 && Constant(V->Operands[1])) {
      if (V->Operands[1]->ConstVal > UINT16_MAX)
        return std::nullopt;
      Low = V->Operands[1]->ConstVal;
      V = V->Operands[0];
    } else if (V->Kind == ExprKind::Cast && V->Operands.size() == 1 &&
               V->CastTo && V->CastTo->Kind == NdTypeKind::Int &&
               V->CastTo->Size == Count) {
      V = V->Operands[0];
    }
    if (!Integer(V) || V->Kind != ExprKind::Var || !V->Operands.empty() ||
        V->Var.Kind == MedVar::Unspecified || V->Var.Size != V->Type->Size ||
        Low > V->Type->Size || Count > V->Type->Size - Low)
      return std::nullopt;
    return Slice{V, Low};
  };
  const auto SameCondition = [](const ExprPtr &A, const ExprPtr &B) {
    if (A != B && !A->structuralEq(*B))
      return false;
    // Structural equality alone can ignore a local's signedness. A later
    // widening cast in a guard reads that signedness, so require it throughout
    // the matched guards. An unknown occurrence has no shared captured value.
    std::vector<std::pair<ExprPtr, ExprPtr>> Work{{A, B}};
    std::set<std::pair<const HighExpr *, const HighExpr *>> Seen;
    while (!Work.empty()) {
      auto [Left, Right] = Work.back();
      Work.pop_back();
      if (!Seen.emplace(Left.get(), Right.get()).second)
        continue;
      if (Left->Kind == ExprKind::Undef || !Left->Type || !Right->Type ||
          Left->Type->Kind != Right->Type->Kind ||
          Left->Type->IsSigned != Right->Type->IsSigned)
        return false;
      for (size_t I = 0; I != Left->Operands.size(); ++I)
        Work.emplace_back(Left->Operands[I], Right->Operands[I]);
    }
    return true;
  };

  ExprPtr Condition, Yes, No;
  unsigned YesLow = 0, NoLow = 0, Covered = 0, Lanes = 0;
  uint64_t Occupied = 0;
  std::vector<ExprPtr> Work{E};
  while (!Work.empty()) {
    auto V = Work.back();
    Work.pop_back();
    if (!Integer(V) || V->Type->Size != Bytes)
      return nullptr;
    if (V->Kind == ExprKind::BinOp && V->Operands.size() == 2 &&
        (V->Op == NdOp::INT_OR || V->Op == NdOp::INT_ADD)) {
      Work.insert(Work.end(), V->Operands.begin(), V->Operands.end());
      continue;
    }
    unsigned Offset = 0;
    if (V->Kind == ExprKind::BinOp && V->Operands.size() == 2) {
      ExprPtr Value, Scale;
      if (V->Op == NdOp::INT_LEFT) {
        Value = V->Operands[0];
        Scale = V->Operands[1];
        if (!Constant(Scale) || Scale->ConstVal % 8 ||
            Scale->ConstVal >= Bytes * 8)
          return nullptr;
        Offset = Scale->ConstVal / 8;
      } else if (V->Op == NdOp::INT_MULT) {
        const unsigned I = Constant(V->Operands[0]) ? 0 : 1;
        Scale = V->Operands[I];
        Value = V->Operands[1 - I];
        if (!Constant(Scale) || Scale->Type->Size != Bytes ||
            !std::has_single_bit(Scale->ConstVal))
          return nullptr;
        const unsigned Shift = std::countr_zero(Scale->ConstVal);
        if (Shift % 8 || Shift >= Bytes * 8)
          return nullptr;
        Offset = Shift / 8;
      }
      if (Value) {
        if (!Integer(Value) || Value->Type->Size != Bytes)
          return nullptr;
        V = std::move(Value);
      }
    }
    // A signed extension can set bits outside its lane and cannot be packed
    // this way. A cast from an unsigned narrow value is a zero extension too.
    const bool Extend = V->Kind == ExprKind::UnaryOp && V->Op == NdOp::INT_ZEXT;
    const bool Cast = V->Kind == ExprKind::Cast && V->CastTo &&
                      V->CastTo->Kind == NdTypeKind::Int &&
                      V->CastTo->Size == Bytes;
    if ((Extend || Cast) && V->Operands.size() == 1 &&
        Integer(V->Operands[0]) && V->Operands[0]->Type->Size < Bytes &&
        (Extend || !V->Operands[0]->Type->IsSigned))
      V = V->Operands[0];
    if (!Integer(V) || V->Kind != ExprKind::BinOp || V->Op != NdOp::SELECT ||
        V->Operands.size() != 3 || !Integer(V->Operands[0]) ||
        !Integer(V->Operands[1]) || !Integer(V->Operands[2]) ||
        V->Operands[1]->Type->Size != V->Type->Size ||
        V->Operands[2]->Type->Size != V->Type->Size ||
        V->Type->Size > Bytes - Offset)
      return nullptr;
    const unsigned Count = V->Type->Size;
    const uint64_t Mask = ((uint64_t{1} << Count) - 1) << Offset;
    if (Occupied & Mask)
      return nullptr;
    Occupied |= Mask;
    Covered = std::max(Covered, Offset + Count);
    auto T = ReadSlice(V->Operands[1]), F = ReadSlice(V->Operands[2]);
    if (!T || !F || T->Low < Offset || F->Low < Offset ||
        !Discardability.canDiscard(V->Operands[0]))
      return nullptr;
    if (!Condition) {
      Condition = V->Operands[0];
      if (!SameCondition(Condition, Condition))
        return nullptr;
      Yes = T->Base;
      No = F->Base;
      YesLow = T->Low - Offset;
      NoLow = F->Low - Offset;
    } else if (!SameCondition(Condition, V->Operands[0]) ||
               !Yes->structuralEq(*T->Base) || !No->structuralEq(*F->Base) ||
               T->Low - Offset != YesLow || F->Low - Offset != NoLow) {
      return nullptr;
    }
    ++Lanes;
  }
  if (Lanes < 2 || Occupied != (uint64_t{1} << Covered) - 1 ||
      (Covered != 1 && Covered != 2 && Covered != 4 && Covered != 8))
    return nullptr;
  auto View = [&](const ExprPtr &Base, unsigned Low) {
    auto Type = NdType::makeInt(Covered, false);
    if (!Low && Covered == Base->Type->Size)
      return asIntegerType(Base, Type);
    auto Slice = HighExpr::makeBinop(
        NdOp::SUBBYTES, Base,
        HighExpr::makeConst(Low, 4, ConstantAddressProvenance::Scalar));
    Slice->Type = Type;
    return Slice;
  };
  auto Result = std::make_shared<HighExpr>();
  Result->Kind = ExprKind::BinOp;
  Result->Op = NdOp::SELECT;
  Result->Type = NdType::makeInt(Covered, false);
  Result->Operands = {Condition, View(Yes, YesLow), View(No, NoLow)};
  if (Covered < Bytes)
    Result = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(Result));
  Result->Type = E->Type;
  return Result;
}

static ExprPtr foldMaskedWordEquality(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_EQUAL && E->Op != NdOp::INT_NOTEQUAL))
    return nullptr;
  const auto Word = [](const ExprPtr &V) {
    return V && V->Type && V->Type->Kind == NdTypeKind::Int && V->Type->Size &&
           V->Type->Size <= 8 && V->MemoryOrdering == NdMemoryOrdering::None &&
           V->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           V->IntrinsicId == Intrinsic::None && V->IntrinsicOutputs.empty() &&
           !V->IndirectTarget && !V->SourceCallHint;
  };
  if (!Word(E))
    return nullptr;
  for (unsigned I = 0; I != 2; ++I) {
    const auto &X = E->Operands[I], &Y = E->Operands[1 - I];
    if (!Word(X) || !Word(Y) || X->Kind != ExprKind::Var ||
        X->Var.Kind == MedVar::Unspecified || !X->Operands.empty() ||
        X->Var.Size != X->Type->Size || Y->Kind != ExprKind::BinOp ||
        Y->Operands.size() != 2 ||
        (Y->Op != NdOp::INT_AND && Y->Op != NdOp::INT_OR) ||
        X->Type->Size != Y->Type->Size ||
        (X->Type->Size < 4 && X->Type->IsSigned != Y->Type->IsSigned))
      continue;
    for (unsigned J = 0; J != 2; ++J) {
      const auto &K = Y->Operands[J], &V = Y->Operands[1 - J];
      if (!Word(K) || K->Kind != ExprKind::Const || !K->Operands.empty() ||
          K->AddressOwnerVA != InvalidVA ||
          (K->ConstProvenance != ConstantAddressProvenance::Unknown &&
           K->ConstProvenance != ConstantAddressProvenance::Scalar) ||
          K->Type->Size != X->Type->Size || !Word(V) ||
          V->Kind != ExprKind::Var || V->Var != X->Var ||
          !V->Operands.empty() || V->Type->Size != X->Type->Size ||
          V->Var.Size != V->Type->Size)
        continue;
      const unsigned Bytes = X->Type->Size;
      const uint64_t All =
          Bytes == 8 ? UINT64_MAX : (uint64_t{1} << (Bytes * 8)) - 1;
      const uint64_t Mask =
          (Y->Op == NdOp::INT_AND ? ~K->ConstVal : K->ConstVal) & All;
      auto Selected = HighExpr::makeBinop(
          NdOp::INT_AND, asIntegerType(X, NdType::makeInt(Bytes, false)),
          HighExpr::makeConst(Mask, Bytes, ConstantAddressProvenance::Scalar));
      auto Result = HighExpr::makeBinop(
          E->Op, Selected,
          HighExpr::makeConst(Y->Op == NdOp::INT_AND ? 0 : Mask, Bytes,
                              ConstantAddressProvenance::Scalar));
      Result->Type = E->Type;
      return Result;
    }
  }
  return nullptr;
}

/// Equality observes word bits, so a wrapped difference (including a
/// multiply by all-ones) is zero exactly when its two operands agree. Keep
/// every operand evaluation and its order. Narrowing, floating conversions
/// and ordered accesses are not word views.
static ExprPtr foldDifferenceZeroTest(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_EQUAL && E->Op != NdOp::INT_NOTEQUAL) || !E->Type ||
      E->Type->Kind != NdTypeKind::Int)
    return nullptr;
  const auto Plain = [](const ExprPtr &V) {
    return V && V->Type && V->Type->Kind == NdTypeKind::Int &&
           (V->Type->Size == 1 || V->Type->Size == 2 || V->Type->Size == 4 ||
            V->Type->Size == 8) &&
           !V->IndirectTarget && !V->SourceCallHint &&
           V->IntrinsicId == Intrinsic::None && V->IntrinsicOutputs.empty() &&
           V->MemoryOrdering == NdMemoryOrdering::None &&
           V->MemoryAddressSpace == NdMemoryAddressSpace::Default;
  };
  if (!Plain(E))
    return nullptr;
  for (unsigned I = 0; I != 2; ++I) {
    const auto &Zero = E->Operands[1 - I];
    auto Input = E->Operands[I];
    if (!Plain(Zero) || !isZeroConst(Zero) || !Zero->Operands.empty() ||
        Zero->AddressOwnerVA != InvalidVA ||
        (Zero->ConstProvenance != ConstantAddressProvenance::Scalar &&
         Zero->ConstProvenance != ConstantAddressProvenance::Unknown) ||
        !Plain(Input) || Zero->Type->Size != Input->Type->Size)
      continue;
    // A low slice after mixed zero- and sign-extensions tests exactly
    // its source if the chain reaches the width of the slice. A wider
    // source could instead have zero low bytes and nonzero upper bytes.
    if (Input->Kind == ExprKind::BinOp && Input->Op == NdOp::SUBBYTES &&
        Input->Operands.size() == 2 && isZeroConst(Input->Operands[1])) {
      auto View = Input->Operands[0];
      while (Plain(View) && View->Kind == ExprKind::UnaryOp &&
             (View->Op == NdOp::INT_ZEXT || View->Op == NdOp::INT_SEXT) &&
             View->Operands.size() == 1 && Plain(View->Operands.front()) &&
             View->Operands.front()->Type->Size < View->Type->Size &&
             View->Operands.front()->Type->Size >= Input->Type->Size) {
        View = View->Operands.front();
        if (View->Type->Size == Input->Type->Size) {
          Input = View;
          break;
        }
      }
    }
    // Widening and same-width integer views preserve zero. Stop at a
    // truncation: a nonzero machine word can have an all-zero low part.
    for (unsigned Depth = 0;
         Depth != ::neverd::limits::ir::kHighExprSimplifyZeroTestViewDepthLimit;
         ++Depth) {
      if (!Plain(Input) || Input->Operands.size() != 1 ||
          !Plain(Input->Operands[0]) ||
          Input->Operands[0]->Type->Size > Input->Type->Size)
        break;
      const bool Cast = Input->Kind == ExprKind::Cast && Input->CastTo &&
                        Input->CastTo->Kind == NdTypeKind::Int &&
                        Input->CastTo->Size == Input->Type->Size &&
                        Input->CastTo->IsSigned == Input->Type->IsSigned;
      const bool BitCast = Input->Kind == ExprKind::BitCast &&
                           Input->Operands[0]->Type->Size == Input->Type->Size;
      const bool Extension =
          Input->Kind == ExprKind::UnaryOp &&
          (Input->Op == NdOp::INT_ZEXT || Input->Op == NdOp::INT_SEXT);
      if (!Cast && !BitCast && !Extension)
        break;
      Input = Input->Operands[0];
    }
    ExprPtr ViewOnly;
    if (Input != E->Operands[I]) {
      auto NarrowZero = HighExpr::makeConst(0, Input->Type->Size,
                                            ConstantAddressProvenance::Scalar);
      NarrowZero->Type = Input->Type;
      ViewOnly = HighExpr::makeBinop(E->Op, Input, NarrowZero);
      ViewOnly->Type = E->Type;
    }
    const auto Bytes = Input->Type->Size;
    const auto Word = [&](const ExprPtr &V) {
      return V && V->Type && V->Type->Kind == NdTypeKind::Int &&
             V->Type->Size == Bytes;
    };
    const auto Bits = [&](ExprPtr V) -> ExprPtr {
      for (unsigned Depth = 0;
           Depth !=
           ::neverd::limits::ir::kHighExprSimplifyZeroTestViewDepthLimit;
           ++Depth) {
        if (!Plain(V) || !Word(V))
          return nullptr;
        if (V->Kind != ExprKind::Cast && V->Kind != ExprKind::BitCast)
          return V;
        if (V->Operands.size() != 1 || !Word(V->Operands[0]) ||
            (V->Kind == ExprKind::Cast &&
             (!V->CastTo || V->CastTo->Kind != NdTypeKind::Int ||
              V->CastTo->Size != Bytes ||
              V->CastTo->IsSigned != V->Type->IsSigned)))
          return nullptr;
        V = V->Operands[0];
      }
      return nullptr;
    };
    auto Difference = Bits(Input);
    if (!Difference || Difference->Kind != ExprKind::BinOp ||
        Difference->Operands.size() != 2)
      return ViewOnly;
    ExprPtr Terms[] = {Difference->Operands[0], Difference->Operands[1]};
    // An immediate may be narrower than the word it is taken from. Without a
    // sign bit both extensions give the same number.
    if (Word(Terms[0]) && isScalarLiteral(Terms[1]) && Plain(Terms[1]) &&
        Terms[1]->Type->Size < Bytes &&
        !(Terms[1]->ConstVal >> (8 * Terms[1]->Type->Size - 1))) {
      Terms[1] = HighExpr::makeConst(Terms[1]->ConstVal, Bytes,
                                     Terms[1]->ConstProvenance);
      Terms[1]->Type = Terms[0]->Type;
    }
    if (!Word(Terms[0]) || !Word(Terms[1]))
      return ViewOnly;
    ExprPtr Left, Right;
    if (Difference->Op == NdOp::INT_SUB || Difference->Op == NdOp::INT_XOR) {
      Left = Terms[0];
      Right = Terms[1];
    } else if (Difference->Op == NdOp::INT_ADD) {
      for (unsigned J = 0; J != 2 && !Left; ++J) {
        const auto Negative = Bits(Terms[J]);
        if (!Negative)
          continue;
        ExprPtr Value;
        if (Negative->Kind == ExprKind::UnaryOp &&
            Negative->Op == NdOp::INT_NEG2 && Negative->Operands.size() == 1 &&
            Word(Negative->Operands[0])) {
          Value = Negative->Operands[0];
        } else if (Negative->Kind == ExprKind::BinOp &&
                   Negative->Op == NdOp::INT_MULT &&
                   Negative->Operands.size() == 2) {
          const uint64_t Mask =
              Bytes == 8 ? ~uint64_t(0) : (uint64_t(1) << (Bytes * 8)) - 1;
          for (unsigned K = 0; K != 2; ++K) {
            const auto &Factor = Negative->Operands[K];
            if (Plain(Factor) && Word(Factor) &&
                Factor->Kind == ExprKind::Const && Factor->Operands.empty() &&
                Factor->AddressOwnerVA == InvalidVA &&
                (Factor->ConstProvenance == ConstantAddressProvenance::Scalar ||
                 Factor->ConstProvenance ==
                     ConstantAddressProvenance::Unknown) &&
                (Factor->ConstVal & Mask) == Mask &&
                Word(Negative->Operands[1 - K]))
              Value = Negative->Operands[1 - K];
          }
        }
        if (Value) {
          Left = J == 0 ? Value : Terms[0];
          Right = J == 0 ? Terms[1] : Value;
        }
      }
    }
    if (Left && Right) {
      const auto Unsigned = NdType::makeInt(Bytes, false);
      // Byte and halfword operands promote to int in C. Mixed signedness
      // there needs a common unsigned word view (-1 and 255 have equal byte
      // bits). Word-sized operands already compare those bits under C's
      // usual arithmetic conversions; equal signedness and zero also need
      // no extra casts.
      const bool NeedsUnsigned =
          Bytes < 4 && Left->Type->IsSigned != Right->Type->IsSigned &&
          !isZeroConst(Left) && !isZeroConst(Right);
      auto Result = HighExpr::makeBinop(
          E->Op, NeedsUnsigned ? asIntegerType(Left, Unsigned) : Left,
          NeedsUnsigned ? asIntegerType(Right, Unsigned) : Right);
      Result->Type = E->Type;
      return Result;
    }
    return ViewOnly;
  }
  return nullptr;
}

/// The cases a pair of floating values P and Q may be in: P less than Q,
/// greater or equal, or unordered because P alone, Q alone or both are NaNs.
enum : unsigned {
  RelationLess = 1,
  RelationGreater = 2,
  RelationEqual = 4,
  RelationLeftNaN = 8,
  RelationRightNaN = 16,
  RelationBothNaN = 32,
  RelationUnordered = RelationLeftNaN | RelationRightNaN | RelationBothNaN,
  RelationAll =
      RelationLess | RelationGreater | RelationEqual | RelationUnordered,
};

/// The floating pair the comparisons of one truth share: P, and Q once a
/// comparison or a NaN test names another value. A truth that names one value
/// alone is of the pair that value makes with itself.
struct FloatPair {
  ExprPtr P, Q;
};

/// The cases of \p Pair for which truth value \p E holds, where E compares the
/// pair's values, tests one for a NaN, or combines such truths with the
/// boolean operations or the bitwise ones of truths; nullopt otherwise. The
/// first value met names P. \p Nodes counts the comparisons and operations E
/// is written with. With \p Words it reads through the locals holding such
/// truths, each counted as the one name it is written as.
static std::optional<unsigned>
floatRelation(const ExprPtr &E, FloatPair &Pair, unsigned &Nodes,
              const HighSSAWords *Words = nullptr, bool Counted = true,
              unsigned Depth = 0) {
  if (!E ||
      Depth > ::neverd::limits::ir::kHighExprSimplifyFloatRelationDepthLimit)
    return std::nullopt;
  if (Words)
    if (const ExprPtr Truth = Words->truthOf(*E)) {
      Nodes += Counted;
      return floatRelation(Truth, Pair, Nodes, Words, false, Depth + 1);
    }
  const auto Floating = [](const ExprPtr &X) {
    return X && X->Type && X->Type->Kind == NdTypeKind::Float;
  };
  // Whether \p X is P (true) or Q (false), naming the one not yet known.
  const auto IsLeft = [&](const ExprPtr &X) -> std::optional<bool> {
    if (!Floating(X))
      return std::nullopt;
    const auto Same = [&](const ExprPtr &Y) {
      return Floating(Y) && Y->Type->Size == X->Type->Size &&
             Y->structuralEq(*X);
    };
    if (!Pair.P) {
      Pair.P = X;
      return true;
    }
    if (Same(Pair.P))
      return true;
    if (!Pair.Q && Pair.P->Type->Size == X->Type->Size) {
      Pair.Q = X;
      return false;
    }
    return Pair.Q && Same(Pair.Q) ? std::optional<bool>(false) : std::nullopt;
  };
  Nodes += Counted;
  // A constant truth holds in every case or in none.
  if (E->Kind == ExprKind::Const && E->Operands.empty() && zeroOrOne(E))
    return unsigned(E->ConstVal ? RelationAll : 0);
  // A truth extended or viewed at another width is that truth.
  if (E->Operands.size() == 1 && E->Type && E->Type->Kind == NdTypeKind::Int &&
      ((E->Kind == ExprKind::UnaryOp && E->Op == NdOp::INT_ZEXT) ||
       E->Kind == ExprKind::Cast) &&
      zeroOrOne(E->Operands[0]))
    return floatRelation(E->Operands[0], Pair, Nodes, Words, Counted,
                         Depth + 1);
  if (E->Kind == ExprKind::UnaryOp && E->Operands.size() == 1) {
    if (E->Op == NdOp::BOOL_NOT) {
      const auto Inner =
          floatRelation(E->Operands[0], Pair, Nodes, Words, Counted, Depth + 1);
      return Inner ? std::optional<unsigned>(RelationAll & ~*Inner)
                   : std::nullopt;
    }
    if (E->Op != NdOp::FLOAT_ISNAN)
      return std::nullopt;
    const auto Left = IsLeft(E->Operands[0]);
    if (!Left)
      return std::nullopt;
    return unsigned(*Left ? RelationLeftNaN | RelationBothNaN
                          : RelationRightNaN | RelationBothNaN);
  }
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
    return std::nullopt;
  switch (E->Op) {
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL: {
    const auto First = IsLeft(E->Operands[0]);
    const auto Second = First ? IsLeft(E->Operands[1]) : std::nullopt;
    if (!Second)
      return std::nullopt;
    // A value compared with itself is less than nothing, and equal to itself
    // unless it is a NaN.
    if (*First == *Second) {
      const unsigned NaN = *First ? RelationLeftNaN | RelationBothNaN
                                  : RelationRightNaN | RelationBothNaN;
      return E->Op == NdOp::FLOAT_LESS       ? 0u
             : E->Op == NdOp::FLOAT_NOTEQUAL ? NaN
                                             : RelationAll & ~NaN;
    }
    const unsigned Order = *First ? RelationLess : RelationGreater;
    switch (E->Op) {
    case NdOp::FLOAT_LESS:
      return Order;
    case NdOp::FLOAT_LESSEQUAL:
      return Order | RelationEqual;
    case NdOp::FLOAT_EQUAL:
      return unsigned(RelationEqual);
    default:
      return RelationAll & ~RelationEqual;
    }
  }
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
    // Integer comparisons and bitwise operations on two truths.
    if (!zeroOrOne(E->Operands[0]) || !zeroOrOne(E->Operands[1]))
      return std::nullopt;
    // Equality can remove an independent evaluation of each flag
    // (e.g. N == V after a VFP comparison). Do not merge observations,
    // even where the two predicates share the same load node.
    if ((E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL) &&
        !canCompareIntegerTree(
            E, ::neverd::limits::ir::kHighExprSimplifyIsEffectFreeBudget))
      return std::nullopt;
    [[fallthrough]];
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR: {
    const auto Left =
        floatRelation(E->Operands[0], Pair, Nodes, Words, Counted, Depth + 1);
    if (!Left)
      return std::nullopt;
    const auto Right =
        floatRelation(E->Operands[1], Pair, Nodes, Words, Counted, Depth + 1);
    if (!Right)
      return std::nullopt;
    // Inequality is XOR on zero and one. Equality is its complement
    // over all six outcomes, including all three unordered cases.
    if (E->Op == NdOp::INT_EQUAL)
      return RelationAll & ~(*Left ^ *Right);
    return E->Op == NdOp::BOOL_AND || E->Op == NdOp::INT_AND ? *Left & *Right
           : E->Op == NdOp::BOOL_OR || E->Op == NdOp::INT_OR ? *Left | *Right
                                                             : *Left ^ *Right;
  }
  default:
    return std::nullopt;
  }
}

/// Whether \p E is a floating constant no NaN: a literal of the image's own,
/// whose bits are its value.
static bool nonNaNFloatConstant(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::Const || !E->Operands.empty() || !E->Type ||
      E->Type->Kind != NdTypeKind::Float)
    return false;
  const uint64_t Bits = E->ConstVal;
  switch (E->Type->Size) {
  case 4:
    return (Bits & 0x7f800000) != 0x7f800000 || !(Bits & 0x007fffff);
  case 8:
    return (Bits & UINT64_C(0x7ff0000000000000)) !=
               UINT64_C(0x7ff0000000000000) ||
           !(Bits & UINT64_C(0x000fffffffffffff));
  default:
    return false;
  }
}

/// The fewest comparisons and NaN tests that hold for exactly the cases
/// \p Mask of \p Pair, of those the pair can be in, each of type \p Truth,
/// and how many they are; nullopt where C writes the cases with no such test
/// of the pair. A constant that is no NaN leaves out the cases of its NaN.
static std::optional<std::pair<ExprPtr, unsigned>>
floatRelationExpr(unsigned Mask, const FloatPair &Pair, const TypeRef &Truth) {
  const auto Typed = [&](ExprPtr X) {
    X->Type = Truth;
    return X;
  };
  const auto Op = [&](NdOp Opcode, const ExprPtr &A, const ExprPtr &B) {
    return Typed(HighExpr::makeBinop(Opcode, A, B));
  };
  const auto Not = [&](const ExprPtr &A) {
    return Typed(HighExpr::makeUnary(NdOp::BOOL_NOT, A));
  };
  const auto IsNaN = [&](const ExprPtr &A) {
    return Typed(HighExpr::makeUnary(NdOp::FLOAT_ISNAN, A));
  };
  const auto Constant = [&](bool Holds) {
    return std::pair{Typed(HighExpr::makeConst(Holds, Truth->Size)), 1u};
  };
  const ExprPtr &P = Pair.P;
  // A value is equal to itself unless it is a NaN.
  if (!Pair.Q) {
    Mask &= RelationEqual | RelationBothNaN;
    if (Mask == RelationEqual)
      return std::pair{Not(IsNaN(P)), 2u};
    if (Mask == RelationBothNaN)
      return std::pair{IsNaN(P), 1u};
    return Constant(Mask != 0);
  }
  const ExprPtr &Q = Pair.Q;
  unsigned Possible = RelationAll;
  if (nonNaNFloatConstant(P))
    Possible &= ~(RelationLeftNaN | RelationBothNaN);
  if (nonNaNFloatConstant(Q))
    Possible &= ~(RelationRightNaN | RelationBothNaN);
  Mask &= Possible;
  constexpr unsigned L = RelationLess, G = RelationGreater, E = RelationEqual,
                     U = RelationUnordered, A = RelationAll,
                     PNaN = RelationLeftNaN | RelationBothNaN,
                     QNaN = RelationRightNaN | RelationBothNaN;
  const auto Unordered = [&] { return Op(NdOp::BOOL_OR, IsNaN(P), IsNaN(Q)); };
  const auto LessOrGreater = [&] {
    return Op(NdOp::BOOL_OR, Op(NdOp::FLOAT_LESS, P, Q),
              Op(NdOp::FLOAT_LESS, Q, P));
  };
  // The forms C has, cheapest first: the first that holds for the same
  // possible cases is the one written.
  const std::pair<unsigned, std::function<std::pair<ExprPtr, unsigned>()>>
      Forms[] = {
          {0, [&] { return Constant(false); }},
          {A, [&] { return Constant(true); }},
          {L, [&] { return std::pair{Op(NdOp::FLOAT_LESS, P, Q), 1u}; }},
          {G, [&] { return std::pair{Op(NdOp::FLOAT_LESS, Q, P), 1u}; }},
          {E, [&] { return std::pair{Op(NdOp::FLOAT_EQUAL, P, Q), 1u}; }},
          {L | E,
           [&] { return std::pair{Op(NdOp::FLOAT_LESSEQUAL, P, Q), 1u}; }},
          {G | E,
           [&] { return std::pair{Op(NdOp::FLOAT_LESSEQUAL, Q, P), 1u}; }},
          {A & ~E,
           [&] { return std::pair{Op(NdOp::FLOAT_NOTEQUAL, P, Q), 1u}; }},
          {PNaN, [&] { return std::pair{IsNaN(P), 1u}; }},
          {QNaN, [&] { return std::pair{IsNaN(Q), 1u}; }},
          {A & ~L,
           [&] { return std::pair{Not(Op(NdOp::FLOAT_LESS, P, Q)), 2u}; }},
          {A & ~G,
           [&] { return std::pair{Not(Op(NdOp::FLOAT_LESS, Q, P)), 2u}; }},
          {A & ~(L | E),
           [&] { return std::pair{Not(Op(NdOp::FLOAT_LESSEQUAL, P, Q)), 2u}; }},
          {A & ~(G | E),
           [&] { return std::pair{Not(Op(NdOp::FLOAT_LESSEQUAL, Q, P)), 2u}; }},
          {A & ~PNaN, [&] { return std::pair{Not(IsNaN(P)), 2u}; }},
          {A & ~QNaN, [&] { return std::pair{Not(IsNaN(Q)), 2u}; }},
          {U, [&] { return std::pair{Unordered(), 3u}; }},
          {L | G, [&] { return std::pair{LessOrGreater(), 3u}; }},
          {A & ~U, [&] { return std::pair{Not(Unordered()), 4u}; }},
          {E | U, [&] { return std::pair{Not(LessOrGreater()), 4u}; }},
      };
  for (const auto &[Holds, Write] : Forms)
    if ((Holds & Possible) == Mask)
      return Write();
  return std::nullopt;
}

/// A boolean combination of comparisons and NaN tests of one floating pair as
/// the fewest that hold for the same cases: x86's `ja` after UCOMISD reads
/// !CF && !ZF, which is `a > b`, and Go's `==` reads ZF && !PF as SETE, SETNP
/// and an AND of the two bytes. With \p Words it reads through the locals that
/// hold such truths, as a SETA and a JBE of one comparison test them, and
/// folds where that writes fewer names and operations than the expression
/// has. Where no comparison is left, the pair itself goes unevaluated, which
/// it must allow.
static ExprPtr foldFloatRelation(const ExprPtr &E,
                                 const HighSSAWords *Words = nullptr) {
  if (!E || !E->Type || E->Type->Kind != NdTypeKind::Int || !E->Type->Size)
    return nullptr;
  const bool Boolean =
      (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT) ||
      (E->Kind == ExprKind::BinOp &&
       (E->Op == NdOp::BOOL_AND || E->Op == NdOp::BOOL_OR ||
        E->Op == NdOp::BOOL_XOR));
  // An integer holding such a truth: a view or extension of one, or a
  // bitwise operation or comparison of two.
  const bool Integer =
      ((E->Kind == ExprKind::UnaryOp && E->Op == NdOp::INT_ZEXT) ||
       E->Kind == ExprKind::Cast ||
       (E->Kind == ExprKind::BinOp &&
        (E->Op == NdOp::INT_AND || E->Op == NdOp::INT_OR ||
         E->Op == NdOp::INT_XOR || E->Op == NdOp::INT_EQUAL ||
         E->Op == NdOp::INT_NOTEQUAL))) &&
      zeroOrOne(E);
  if (!Boolean && !Integer)
    return nullptr;
  FloatPair Pair;
  unsigned Nodes = 0;
  const auto Mask = floatRelation(E, Pair, Nodes, Words);
  if (!Mask || !Pair.P)
    return nullptr;
  // An integer of more than a byte holds the truth extended.
  const TypeRef Truth =
      Integer && E->Type->Size > 1 ? NdType::makeInt(1, false) : E->Type;
  auto Built = floatRelationExpr(*Mask, Pair, Truth);
  // The extension back to the integer's width is written too.
  if (!Built || Built->second + (Truth != E->Type) >= Nodes ||
      (Built->first->Kind == ExprKind::Const &&
       (!isEffectFree(Pair.P) || (Pair.Q && !isEffectFree(Pair.Q)))))
    return nullptr;
  if (Truth == E->Type)
    return std::move(Built->first);
  auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(Built->first));
  Extended->Type = E->Type;
  return Extended;
}

/// Whether truth \p E tests floating values: a comparison or NaN test of
/// floats, or a boolean operation, equality, bitwise operation or view of such
/// truths, as deep as a relation is read (floatRelation).
static bool testsFloats(const HighExpr *E, unsigned Depth = 0) {
  if (!E ||
      Depth > ::neverd::limits::ir::kHighExprSimplifyFloatRelationDepthLimit)
    return false;
  const auto Operand = [&](size_t I) {
    return I < E->Operands.size() ? E->Operands[I].get() : nullptr;
  };
  switch (E->Kind) {
  case ExprKind::BinOp:
    switch (E->Op) {
    case NdOp::FLOAT_LESS:
    case NdOp::FLOAT_LESSEQUAL:
    case NdOp::FLOAT_EQUAL:
    case NdOp::FLOAT_NOTEQUAL:
      return true;
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
      return testsFloats(Operand(0), Depth + 1) ||
             testsFloats(Operand(1), Depth + 1);
    default:
      return false;
    }
  case ExprKind::UnaryOp:
    return E->Op == NdOp::FLOAT_ISNAN ||
           ((E->Op == NdOp::BOOL_NOT || E->Op == NdOp::INT_ZEXT) &&
            testsFloats(Operand(0), Depth + 1));
  case ExprKind::Cast:
    return testsFloats(Operand(0), Depth + 1);
  default:
    return false;
  }
}

/// Exact word identities that need no search. Require equal integer widths
/// and discardable operands: identical-looking loads or calls are separate
/// observations, and a narrowing conversion cannot be erased by absorption.
HighSSAWords::HighSSAWords(const std::vector<HighStmt> &Stmts) {
  // Most functions assign no local a pair or its extension, and no truth of
  // floating tests: then nothing else needs reading.
  const auto Candidate = [](const HighStmt &S) {
    if (S.Kind != StmtKind::Assign || S.IsPhiCopy || !S.Val || !S.Dst ||
        S.Dst->Kind != ExprKind::Var)
      return false;
    const auto Kind = S.Dst->Var.Kind;
    // A flag holds such a truth too.
    if ((Kind == MedVar::Reg || Kind == MedVar::Temp || Kind == MedVar::Flag) &&
        testsFloats(S.Val.get()))
      return true;
    if (Kind != MedVar::Reg && Kind != MedVar::Temp)
      return false;
    const HighExpr *V = S.Val.get();
    while (V->Operands.size() == 1 && V->Operands[0] &&
           (V->Kind == ExprKind::Cast ||
            (V->Kind == ExprKind::UnaryOp &&
             (V->Op == NdOp::INT_ZEXT || V->Op == NdOp::INT_SEXT))))
      V = V->Operands[0].get();
    return V->Kind == ExprKind::BinOp &&
           (V->Op == NdOp::INT_AND || V->Op == NdOp::INT_OR ||
            V->Op == NdOp::INT_XOR);
  };
  bool Any = false;
  walkStmts(Stmts, [&](const HighStmt &S) { Any = Any || Candidate(S); });
  if (!Any)
    return;
  VarKeyMap<unsigned> Writes;
  VarKeySet Escaped;
  std::vector<std::pair<VarKey, const HighStmt *>> Assigned;
  // A node is read once as a value and once under an address.
  HighExprSet Seen, SeenAddressed;
  walkStmts(Stmts, [&](const HighStmt &S) {
    if (S.Dst && S.Dst->Kind == ExprKind::Var) {
      ++Writes[varKey(S.Dst->Var)];
      if (S.Kind == StmtKind::Assign && !S.IsPhiCopy && S.Val)
        Assigned.emplace_back(varKey(S.Dst->Var), &S);
    }
    forEachExpr(S, [&](const ExprPtr &Root) {
      llvm::SmallVector<std::pair<const HighExpr *, bool>, 16> Work{
          {Root.get(), false}};
      while (!Work.empty()) {
        const auto [E, Addressed] = Work.pop_back_val();
        if (!E || !(Addressed ? SeenAddressed : Seen).insert(E).second)
          continue;
        for (const MedVar &Output : E->IntrinsicOutputs)
          Writes[varKey(Output)] += 2;
        if (E->Kind == ExprKind::Var && Addressed)
          Escaped.insert(varKey(E->Var));
        const bool Inner = Addressed || E->Kind == ExprKind::Addr;
        E->forEachChildExpr([&](const ExprPtr &Child) {
          Work.push_back({Child.get(), Inner});
        });
      }
    });
  });
  // A constant, or a register, temporary or parameter written at most once
  // whose address nothing takes.
  const auto StableLeaf = [&](const HighExpr *V) {
    if (!V)
      return false;
    if (V->Kind == ExprKind::Const)
      return V->Operands.empty() && V->AddressOwnerVA == InvalidVA &&
             !isAddressProvenance(V->ConstProvenance);
    if (V->Kind != ExprKind::Var || !V->Operands.empty() ||
        (V->Var.Kind != MedVar::Reg && V->Var.Kind != MedVar::Temp &&
         V->Var.Kind != MedVar::Param))
      return false;
    const auto Key = varKey(V->Var);
    const auto Count = Writes.find(Key);
    return !Escaped.count(Key) && (Count == Writes.end() || Count->second <= 1);
  };
  const auto Stable = [&](const ExprPtr &Leaf) {
    const HighExpr *V = Leaf.get();
    while (V && V->Kind == ExprKind::Cast && V->Operands.size() == 1 &&
           V->Type && V->Operands[0] && V->Operands[0]->Type &&
           V->Type->Kind == NdTypeKind::Int &&
           V->Operands[0]->Type->Kind == NdTypeKind::Int &&
           V->Type->Size == V->Operands[0]->Type->Size)
      V = V->Operands[0].get();
    return StableLeaf(V);
  };
  // A plain AND, OR or XOR of two stable leaves, none of them \p Key.
  const auto StablePair = [&](const ExprPtr &Value, const VarKey &Key) {
    const HighExpr *P = Value.get();
    while (P && P->Kind == ExprKind::Cast && P->Operands.size() == 1 &&
           P->Type && P->Operands[0] && P->Operands[0]->Type &&
           P->Type->Kind == NdTypeKind::Int &&
           P->Operands[0]->Type->Kind == NdTypeKind::Int &&
           P->Type->Size == P->Operands[0]->Type->Size)
      P = P->Operands[0].get();
    if (!P || !P->Type || P->Type->Kind != NdTypeKind::Int ||
        P->Kind != ExprKind::BinOp || P->Operands.size() != 2 ||
        (P->Op != NdOp::INT_AND && P->Op != NdOp::INT_OR &&
         P->Op != NdOp::INT_XOR) ||
        !P->IntrinsicOutputs.empty() || P->IndirectTarget ||
        P->MemoryOrdering != NdMemoryOrdering::None ||
        P->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    // A local reading itself holds no one value of its leaves.
    for (const auto &Leaf : P->Operands)
      if (!Stable(Leaf) ||
          (Leaf->Kind == ExprKind::Var && varKey(Leaf->Var) == Key))
        return false;
    return true;
  };
  for (const auto &[Key, S] : Assigned) {
    const auto &Local = S->Dst->Var;
    const ExprPtr &Value = S->Val;
    if ((Local.Kind != MedVar::Reg && Local.Kind != MedVar::Temp) ||
        Writes.at(Key) != 1 || Escaped.count(Key) || !Value->Type ||
        Value->Type->Kind != NdTypeKind::Int || !S->Dst->Type ||
        S->Dst->Type->Kind != NdTypeKind::Int ||
        S->Dst->Type->Size != Value->Type->Size)
      continue;
    // The pair itself, or a pair extended to the local's width, as a 32-bit
    // operation leaves an x86-64 register.
    const bool Extended =
        Value->Operands.size() == 1 && Value->Operands[0] &&
        Value->Operands[0]->Type &&
        Value->Operands[0]->Type->Kind == NdTypeKind::Int &&
        Value->Operands[0]->Type->Size < Value->Type->Size &&
        ((Value->Kind == ExprKind::UnaryOp &&
          (Value->Op == NdOp::INT_ZEXT || Value->Op == NdOp::INT_SEXT)) ||
         Value->Kind == ExprKind::Cast);
    if (StablePair(Extended ? Value->Operands[0] : Value, Key))
      Words.emplace(Key, Value);
  }
  // A float a comparison reads: views of the bits of stable leaves (casts,
  // reinterpretations and constant byte slices), none of them the local
  // \p Key itself.
  const auto StableFloat = [&](const ExprPtr &Operand, const VarKey &Key) {
    llvm::SmallVector<const HighExpr *, 8> Work{Operand.get()};
    while (!Work.empty()) {
      const HighExpr *V = Work.pop_back_val();
      if (!V || !V->Type)
        return false;
      if (V->Kind == ExprKind::Var || V->Kind == ExprKind::Const) {
        if ((V->Kind == ExprKind::Var && varKey(V->Var) == Key) ||
            !StableLeaf(V))
          return false;
        continue;
      }
      const bool View =
          ((V->Kind == ExprKind::Cast || V->Kind == ExprKind::BitCast) &&
           V->Operands.size() == 1) ||
          (V->Kind == ExprKind::BinOp && V->Op == NdOp::SUBBYTES &&
           V->Operands.size() == 2 && V->Operands[1] &&
           V->Operands[1]->Kind == ExprKind::Const);
      if (!View || !V->Operands[0] || !V->IntrinsicOutputs.empty() ||
          V->MemoryOrdering != NdMemoryOrdering::None)
        return false;
      Work.push_back(V->Operands[0].get());
    }
    return true;
  };
  for (const auto &[Key, S] : Assigned) {
    const auto &Local = S->Dst->Var;
    const ExprPtr &Value = S->Val;
    // Flags are such locals too: CF and ZF of one comparison.
    if ((Local.Kind != MedVar::Reg && Local.Kind != MedVar::Temp &&
         Local.Kind != MedVar::Flag) ||
        Writes.at(Key) != 1 || Escaped.count(Key) || !Value->Type ||
        Value->Type->Kind != NdTypeKind::Int || !S->Dst->Type ||
        S->Dst->Type->Kind != NdTypeKind::Int ||
        S->Dst->Type->Size != Value->Type->Size || Words.count(Key))
      continue;
    // Reading through the truths of the locals before it, as a flag holds
    // the temporary its comparison was written to.
    FloatPair Pair;
    unsigned Nodes = 0;
    if (floatRelation(Value, Pair, Nodes, this) && Pair.P &&
        StableFloat(Pair.P, Key) && (!Pair.Q || StableFloat(Pair.Q, Key)))
      Truths.emplace(Key, Value);
  }
}

ExprPtr HighSSAWords::truthOf(const HighExpr &Local) const {
  if (Local.Kind != ExprKind::Var || !Local.Operands.empty())
    return nullptr;
  const auto It = Truths.find(varKey(Local.Var));
  return It == Truths.end() ? nullptr : It->second;
}

ExprPtr HighSSAWords::wordOf(const HighExpr &Local) const {
  if (Local.Kind != ExprKind::Var || !Local.Operands.empty())
    return nullptr;
  const auto It = Words.find(varKey(Local.Var));
  return It == Words.end() ? nullptr : It->second;
}

static ExprPtr foldWordIdentity(const ExprPtr &E, const HighSSAWords *Words) {
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_OR && E->Op != NdOp::INT_AND &&
       E->Op != NdOp::INT_XOR && E->Op != NdOp::INT_SUB &&
       E->Op != NdOp::INT_ADD) ||
      !E->Type || E->Type->Kind != NdTypeKind::Int || !E->Type->Size ||
      E->Type->Size > 8)
    return nullptr;
  const auto Word = [&](const ExprPtr &V) {
    return V && V->Type && V->Type->Kind == NdTypeKind::Int &&
           V->Type->Size == E->Type->Size;
  };
  const auto &A = E->Operands[0], &B = E->Operands[1];
  if (!Word(A) || !Word(B))
    return nullptr;

  // Most arithmetic has no matching identity. Check the two input shapes
  // first, but prove the full expanded tree safe before looking through a
  // cast or SSA name, comparing recursively, or dropping an operand.
  std::optional<bool> Comparable;
  const auto CanCompare = [&] {
    if (!Comparable)
      Comparable = canCompareIntegerTree(
          E, ::neverd::limits::ir::kHighExprSimplifyIsEffectFreeBudget);
    return *Comparable;
  };
  if ((Words || A->Kind == ExprKind::Cast || B->Kind == ExprKind::Cast) &&
      !CanCompare())
    return nullptr;
  // The value without conversions between integers of the word's width.
  const auto Plain = [&](ExprPtr V) {
    while (Word(V) && V->Kind == ExprKind::Cast && V->CastTo &&
           V->CastTo->Kind == NdTypeKind::Int &&
           V->CastTo->Size == E->Type->Size && V->Operands.size() == 1 &&
           Word(V->Operands[0]))
      V = V->Operands[0];
    return V;
  };
  // The word-wide pair a wider extension extends, if it extends one.
  const auto Extended = [&](const ExprPtr &Wide) -> ExprPtr {
    if (!Wide || Wide->Operands.size() != 1 ||
        !((Wide->Kind == ExprKind::UnaryOp &&
           (Wide->Op == NdOp::INT_ZEXT || Wide->Op == NdOp::INT_SEXT)) ||
          Wide->Kind == ExprKind::Cast))
      return nullptr;
    return Word(Wide->Operands[0]) ? Wide->Operands[0] : nullptr;
  };
  // The local whose low word \p V reads, if it reads one.
  const auto LowWordOf = [&](const ExprPtr &V) -> const HighExpr * {
    if (!Word(V))
      return nullptr;
    const HighExpr *Read = nullptr;
    if (V->Kind == ExprKind::Cast && V->Operands.size() == 1)
      Read = V->Operands[0].get();
    else if (V->Kind == ExprKind::BinOp && V->Op == NdOp::SUBBYTES &&
             V->Operands.size() == 2 && V->Operands[1] &&
             V->Operands[1]->Kind == ExprKind::Const &&
             V->Operands[1]->ConstVal == 0)
      Read = V->Operands[0].get();
    return Read && Read->Kind == ExprKind::Var && Read->Type &&
                   Read->Type->Kind == NdTypeKind::Int &&
                   Read->Type->Size > E->Type->Size
               ? Read
               : nullptr;
  };
  // What the rules match: also the word a local holds, or the pair whose
  // extension it holds read at the pair's width, while names are still
  // SSA. A rule that keeps an operand keeps it Plain, so no local's
  // definition comes back into its readers.
  const auto Bits = [&](ExprPtr V) {
    for (V = Plain(std::move(V)); Words;) {
      ExprPtr Held = Word(V) ? Words->wordOf(*V) : nullptr;
      if (!Held)
        if (const HighExpr *Local = LowWordOf(V))
          Held = Extended(Words->wordOf(*Local));
      if (!Held || !Word(Held))
        return V;
      V = Plain(std::move(Held));
    }
    return V;
  };
  // A nested match may then compare operands, follow their casts, or
  // combine offsets. Admit the pair only after the whole tree is safe.
  const auto Pair = [&](const ExprPtr &V, NdOp Op) {
    return Word(V) && V->Kind == ExprKind::BinOp && V->Op == Op &&
           V->Operands.size() == 2 && Word(V->Operands[0]) &&
           Word(V->Operands[1]) && CanCompare();
  };
  const auto Same = [&](const ExprPtr &A, const ExprPtr &B) {
    return Word(A) && Word(B) && Bits(A)->structuralEq(*Bits(B));
  };
  // Resolve each input through same-width casts and SSA names once.
  // A successful rule still returns the original spelling of a kept value.
  const ExprPtr Inputs[] = {Bits(A), Bits(B)};
  if (E->Op != NdOp::INT_ADD && Inputs[0]->Kind == Inputs[1]->Kind &&
      Inputs[0]->Op == Inputs[1]->Op && CanCompare() &&
      Inputs[0]->structuralEq(*Inputs[1])) {
    if (E->Op == NdOp::INT_OR || E->Op == NdOp::INT_AND)
      return asIntegerType(A, E->Type);
    if (E->Op == NdOp::INT_XOR || E->Op == NdOp::INT_SUB) {
      auto Zero = HighExpr::makeConst(0, E->Type->Size,
                                      ConstantAddressProvenance::Scalar);
      Zero->Type = E->Type;
      return Zero;
    }
  }
  if (E->Op == NdOp::INT_OR || E->Op == NdOp::INT_AND) {
    const NdOp Inner = E->Op == NdOp::INT_OR ? NdOp::INT_AND : NdOp::INT_OR;
    for (unsigned I = 0; I < 2; ++I) {
      const auto &Nested = Inputs[I];
      const auto &Value = E->Operands[1 - I];
      if (Pair(Nested, Inner) && (Same(Nested->Operands[0], Value) ||
                                  Same(Nested->Operands[1], Value)))
        return asIntegerType(Value, E->Type);
    }
  }
  const auto SamePair = [&](const ExprPtr &L, const ExprPtr &R) {
    return (Same(L->Operands[0], R->Operands[0]) &&
            Same(L->Operands[1], R->Operands[1])) ||
           (Same(L->Operands[0], R->Operands[1]) &&
            Same(L->Operands[1], R->Operands[0]));
  };
  // Fold scalar offsets in the word domain before reconstructing a source
  // address. Address-bearing constants keep their identity and are not numeric
  // offsets; changing widths between the two operations also stops this rule.
  if (E->Op == NdOp::INT_ADD || E->Op == NdOp::INT_SUB) {
    const auto ScalarConstant = [&](const ExprPtr &V) {
      return Word(V) && V->Kind == ExprKind::Const && V->Operands.empty() &&
             V->ConstProvenance == ConstantAddressProvenance::Scalar;
    };
    for (unsigned I = 0; I < 2; ++I) {
      if (E->Op == NdOp::INT_SUB && I != 0)
        continue;
      const auto &Nested = Inputs[I];
      const auto &Offset = Inputs[1 - I];
      if (!ScalarConstant(Offset) ||
          (!Pair(Nested, NdOp::INT_ADD) && !Pair(Nested, NdOp::INT_SUB)))
        continue;
      for (unsigned J = 0; J < 2; ++J) {
        if (Nested->Op == NdOp::INT_SUB && J != 1)
          continue;
        const auto Earlier = Bits(Nested->Operands[J]);
        if (!ScalarConstant(Earlier))
          continue;
        const auto Base = Plain(Nested->Operands[1 - J]);
        const uint64_t Mask = E->Type->Size == 8
                                  ? ~uint64_t(0)
                                  : (uint64_t(1) << (E->Type->Size * 8)) - 1;
        const uint64_t Delta =
            ((Nested->Op == NdOp::INT_SUB ? uint64_t(0) - Earlier->ConstVal
                                          : Earlier->ConstVal) +
             (E->Op == NdOp::INT_SUB ? uint64_t(0) - Offset->ConstVal
                                     : Offset->ConstVal)) &
            Mask;
        auto Value = asIntegerType(Base, E->Type);
        if (!Delta)
          return Value;
        auto Constant = HighExpr::makeConst(Delta, E->Type->Size,
                                            ConstantAddressProvenance::Scalar);
        Constant->Type = E->Type;
        auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, Value, Constant);
        Sum->Type = E->Type;
        return Sum;
      }
    }
  }
  // Twice the AND of a pair, however the doubling is spelled: (a & b) << 1,
  // (a & b) * 2 or (a & b) + (a & b).  The AND it doubles, if any.
  const auto Doubled = [&](const ExprPtr &V) -> ExprPtr {
    const auto D = Bits(V);
    if (!Word(D) || D->Kind != ExprKind::BinOp || D->Operands.size() != 2)
      return nullptr;
    const auto Literal = [&](const ExprPtr &K, uint64_t Value) {
      return K->Kind == ExprKind::Const && K->Operands.empty() &&
             isScalarLiteral(K) && K->ConstVal == Value;
    };
    for (unsigned J = 0; J < 2; ++J) {
      const auto X = Bits(D->Operands[J]), K = Bits(D->Operands[1 - J]);
      if (!Pair(X, NdOp::INT_AND))
        continue;
      if ((D->Op == NdOp::INT_LEFT && J == 0 && Literal(K, 1)) ||
          (D->Op == NdOp::INT_MULT && Literal(K, 2)) ||
          (D->Op == NdOp::INT_ADD && Same(X, K)))
        return X;
    }
    return nullptr;
  };
  const auto Binary = [&](NdOp Op, const ExprPtr &L, const ExprPtr &R) {
    auto Result = HighExpr::makeBinop(Op, L, R);
    Result->Type = E->Type;
    return Result;
  };
  for (unsigned I = 0; I < 2; ++I) {
    const auto &L = Inputs[I], &R = Inputs[1 - I];
    // (a | b) + (a & b) = a + b, modulo the word width.
    if (E->Op == NdOp::INT_ADD && Pair(L, NdOp::INT_OR) &&
        Pair(R, NdOp::INT_AND) && SamePair(L, R))
      return Binary(NdOp::INT_ADD, L->Operands[0], L->Operands[1]);
    // (a ^ b) + 2 * (a & b) = a + b: the sum without its carries, then the
    // carries, as an adder computes it.
    if (E->Op == NdOp::INT_ADD && Pair(L, NdOp::INT_XOR))
      if (const auto Carries = Doubled(R); Carries && SamePair(L, Carries))
        return Binary(NdOp::INT_ADD, L->Operands[0], L->Operands[1]);
    // XOR's set bits are already contained in OR of the same words.
    if (E->Op == NdOp::INT_AND && Pair(L, NdOp::INT_OR) &&
        Pair(R, NdOp::INT_XOR) && SamePair(L, R))
      return asIntegerType(Plain(E->Operands[1 - I]), E->Type);
  }
  // The bits both words set, and those only one sets, partition their OR:
  // (a | b) - (a & b) = a ^ b and (a | b) - (a ^ b) = a & b.
  if (E->Op == NdOp::INT_SUB) {
    const auto &L = Inputs[0], &R = Inputs[1];
    if (Pair(L, NdOp::INT_OR) &&
        (Pair(R, NdOp::INT_AND) || Pair(R, NdOp::INT_XOR)) && SamePair(L, R))
      return Binary(R->Op == NdOp::INT_AND ? NdOp::INT_XOR : NdOp::INT_AND,
                    L->Operands[0], L->Operands[1]);
  }
  return nullptr;
}

/// \p Val truncated to \p Ty, where that is an identity of one pair the
/// locals of \p Words hold at that width: an x86-64 `lea` adds 32-bit words
/// at 64 bits and keeps the low half. Null otherwise, and then nothing is
/// narrowed: the low bytes of a sum, difference, product, shift or bitwise
/// word read only the low bytes of their operands.
static ExprPtr foldTruncatedWordIdentity(const ExprPtr &Val, const TypeRef &Ty,
                                         const HighSSAWords &Words) {
  if (!Val || !Ty || Ty->Kind != NdTypeKind::Int || !Ty->Size ||
      Val->Kind != ExprKind::BinOp || Val->Operands.size() != 2 ||
      (Val->Op != NdOp::INT_ADD && Val->Op != NdOp::INT_SUB &&
       Val->Op != NdOp::INT_AND) ||
      !Val->Type || Val->Type->Kind != NdTypeKind::Int ||
      Val->Type->Size <= Ty->Size || Val->Type->Size > 8)
    return nullptr;
  const uint64_t Mask = (uint64_t(1) << (Ty->Size * 8)) - 1;
  const auto Typed = [&](ExprPtr V) {
    V->Type = Ty;
    return V;
  };
  std::function<ExprPtr(const ExprPtr &, unsigned)> Narrow =
      [&](const ExprPtr &X, unsigned Depth) -> ExprPtr {
    if (!X || !X->Type || X->Type->Kind != NdTypeKind::Int ||
        X->Type->Size < Ty->Size || X->IntrinsicId != Intrinsic::None ||
        !X->IntrinsicOutputs.empty() || X->IndirectTarget ||
        X->MemoryOrdering != NdMemoryOrdering::None ||
        X->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return nullptr;
    if (X->Type->Size == Ty->Size)
      return X;
    if (isScalarLiteral(X))
      return Typed(HighExpr::makeConst(X->ConstVal & Mask, Ty->Size,
                                       X->ConstProvenance));
    if (X->Operands.size() == 1 && X->Operands[0] && X->Operands[0]->Type &&
        X->Operands[0]->Type->Kind == NdTypeKind::Int &&
        X->Operands[0]->Type->Size == Ty->Size &&
        ((X->Kind == ExprKind::UnaryOp &&
          (X->Op == NdOp::INT_ZEXT || X->Op == NdOp::INT_SEXT)) ||
         X->Kind == ExprKind::Cast))
      return X->Operands[0];
    // A local holding an extended pair: its low word, which the identities
    // read as the pair.
    if (X->Kind == ExprKind::Var && X->Operands.empty())
      if (const ExprPtr Held = Words.wordOf(*X);
          Held && Held->Operands.size() == 1 && Held->Operands[0] &&
          Held->Operands[0]->Type &&
          Held->Operands[0]->Type->Size == Ty->Size) {
        auto Low = std::make_shared<HighExpr>();
        Low->Kind = ExprKind::Cast;
        Low->CastTo = Ty;
        Low->Operands = {X};
        return Typed(std::move(Low));
      }
    if (!Depth || X->Kind != ExprKind::BinOp || X->Operands.size() != 2)
      return nullptr;
    switch (X->Op) {
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_MULT:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      break;
    case NdOp::INT_LEFT:
      // The amount is a count, not a word of the operand's width.
      if (!isScalarLiteral(X->Operands[1]) ||
          X->Operands[1]->ConstVal >= Ty->Size * 8u)
        return nullptr;
      if (const ExprPtr Low = Narrow(X->Operands[0], Depth - 1))
        return Typed(HighExpr::makeBinop(NdOp::INT_LEFT, Low, X->Operands[1]));
      return nullptr;
    default:
      return nullptr;
    }
    const ExprPtr L = Narrow(X->Operands[0], Depth - 1);
    const ExprPtr R = L ? Narrow(X->Operands[1], Depth - 1) : nullptr;
    if (!R)
      return nullptr;
    return Typed(HighExpr::makeBinop(X->Op, L, R));
  };
  const ExprPtr L = Narrow(Val->Operands[0], 2);
  const ExprPtr R = L ? Narrow(Val->Operands[1], 2) : nullptr;
  if (!R)
    return nullptr;
  return foldWordIdentity(Typed(HighExpr::makeBinop(Val->Op, L, R)), &Words);
}

/// A constant mask observes only these bits. In particular, a masked status
/// word must not evaluate unknown incoming bits that the machine never reads.
/// This is local bit projection, independent of optional symbolic rewriting.
/// Copy changed paths because another use of a shared node may read more bits.
static ExprPtr demandMaskedBits(const ExprPtr &E, uint64_t Demand,
                                size_t &Budget,
                                DiscardableIntegerValues &Discardability) {
  if (!E || !Budget || !E->Type || E->Type->Kind != NdTypeKind::Int ||
      !E->Type->Size || E->Type->Size > 8 ||
      E->IntrinsicId != Intrinsic::None || !E->IntrinsicOutputs.empty() ||
      E->MemoryOrdering != NdMemoryOrdering::None ||
      E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return E;
  --Budget;
  // A relocatable leaf identifies its complete symbol even when this use
  // observes only some bits. Its old numeric payload is neither a mask nor
  // a stable value to trim; the surrounding operation reads the rebuilt bits.
  if (E->Kind == ExprKind::Const && !isScalarLiteral(E))
    return E;
  const auto Mask = [](unsigned Bytes) {
    return Bytes == 8 ? UINT64_MAX : (uint64_t{1} << (Bytes * 8)) - 1;
  };
  Demand &= Mask(E->Type->Size);
  if (zeroOrOne(E))
    Demand &= 1;
  if (!Demand) {
    if (!Discardability.canDiscard(E))
      return E;
    auto Zero = HighExpr::makeConst(0, E->Type->Size,
                                    ConstantAddressProvenance::Scalar);
    Zero->Type = E->Type;
    return isZeroConst(E) ? E : Zero;
  }
  if (E->Kind == ExprKind::Const) {
    if (!E->Operands.empty())
      return E;
    if ((E->ConstVal & Demand) == E->ConstVal)
      return E;
    auto Copy = std::make_shared<HighExpr>(*E);
    Copy->ConstVal &= Demand;
    return Copy;
  }
  const bool Cast = E->Kind == ExprKind::Cast && E->CastTo &&
                    E->CastTo->Kind == NdTypeKind::Int &&
                    E->CastTo->Size == E->Type->Size &&
                    E->CastTo->IsSigned == E->Type->IsSigned;
  const bool Extend = E->Kind == ExprKind::UnaryOp &&
                      (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT);
  if ((Cast || Extend) && E->Operands.size() == 1) {
    const auto &In = E->Operands[0];
    if (!In || !In->Type || In->Type->Kind != NdTypeKind::Int ||
        !In->Type->Size || In->Type->Size > 8 ||
        (Extend && In->Type->Size > E->Type->Size))
      return E;
    const uint64_t InputMask = Mask(In->Type->Size);
    uint64_t InputDemand = Demand & InputMask;
    const bool Signed = Cast ? In->Type->IsSigned : E->Op == NdOp::INT_SEXT;
    if (Signed && (Demand & ~InputMask))
      InputDemand |= uint64_t{1} << (In->Type->Size * 8 - 1);
    auto Projected = demandMaskedBits(In, InputDemand, Budget, Discardability);
    if (Projected == In)
      return E;
    auto Copy = std::make_shared<HighExpr>(*E);
    Copy->Operands = {std::move(Projected)};
    return Copy;
  }
  // A view of bytes at an offset reads those bits of its operand.
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
      E->Operands.size() == 2 && E->Operands[0] && E->Operands[1] &&
      isScalarLiteral(E->Operands[1]) && E->Operands[0]->Type &&
      E->Operands[0]->Type->Kind == NdTypeKind::Int &&
      E->Operands[0]->Type->Size <= 8 &&
      E->Operands[1]->ConstVal <= E->Operands[0]->Type->Size &&
      E->Type->Size <= E->Operands[0]->Type->Size - E->Operands[1]->ConstVal) {
    const auto &In = E->Operands[0];
    auto Projected = demandMaskedBits(
        In, Demand << (E->Operands[1]->ConstVal * 8), Budget, Discardability);
    if (Projected == In)
      return E;
    auto Copy = std::make_shared<HighExpr>(*E);
    Copy->Operands[0] = std::move(Projected);
    return Copy;
  }
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT &&
      E->Operands.size() == 3 && E->Operands[0] && E->Operands[1] &&
      E->Operands[2] && E->Operands[1]->Type && E->Operands[2]->Type &&
      E->Operands[1]->Type->Kind == NdTypeKind::Int &&
      E->Operands[2]->Type->Kind == NdTypeKind::Int &&
      E->Operands[1]->Type->Size == E->Type->Size &&
      E->Operands[2]->Type->Size == E->Type->Size) {
    auto Taken =
        demandMaskedBits(E->Operands[1], Demand, Budget, Discardability);
    auto Otherwise =
        demandMaskedBits(E->Operands[2], Demand, Budget, Discardability);
    if (Taken == E->Operands[1] && Otherwise == E->Operands[2])
      return E;
    auto Copy = std::make_shared<HighExpr>(*E);
    Copy->Operands = {E->Operands[0], std::move(Taken), std::move(Otherwise)};
    return Copy;
  }
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
    return E;
  const auto &L = E->Operands[0], &R = E->Operands[1];
  if (L && R && L->Type && R->Type && L->Type->Kind == NdTypeKind::Int &&
      R->Type->Kind == NdTypeKind::Int && L->Type->Size == E->Type->Size &&
      isScalarLiteral(R) &&
      (E->Op == NdOp::INT_LEFT || E->Op == NdOp::INT_RIGHT ||
       E->Op == NdOp::INT_ASHR) &&
      R->ConstVal < unsigned(E->Type->Size * 8)) {
    const unsigned Shift = R->ConstVal;
    const unsigned Width = E->Type->Size * 8;
    uint64_t InputDemand =
        E->Op == NdOp::INT_LEFT ? Demand >> Shift : Demand << Shift;
    if (E->Op == NdOp::INT_ASHR && Shift &&
        (Demand & (Mask(E->Type->Size) << (Width - Shift))))
      InputDemand |= uint64_t{1} << (Width - 1);
    auto Projected = demandMaskedBits(L, InputDemand, Budget, Discardability);
    if (Projected == L)
      return E;
    auto Copy = std::make_shared<HighExpr>(*E);
    Copy->Operands[0] = std::move(Projected);
    return Copy;
  }
  if (!L || !R || !L->Type || !R->Type || L->Type->Kind != NdTypeKind::Int ||
      R->Type->Kind != NdTypeKind::Int || L->Type->Size != E->Type->Size ||
      R->Type->Size != E->Type->Size)
    return E;
  if (E->Op == NdOp::INT_MULT) {
    for (unsigned I = 0; I < 2; ++I) {
      const auto &Factor = E->Operands[I];
      if (!isScalarLiteral(Factor))
        continue;
      const auto Value = Factor->ConstVal & Mask(E->Type->Size);
      if (!std::has_single_bit(Value))
        continue;
      auto Projected = demandMaskedBits(E->Operands[1 - I],
                                        Demand >> std::countr_zero(Value),
                                        Budget, Discardability);
      if (Projected == E->Operands[1 - I])
        return E;
      auto Copy = std::make_shared<HighExpr>(*E);
      Copy->Operands[1 - I] = std::move(Projected);
      return Copy;
    }
    return E;
  }
  if (E->Op != NdOp::INT_AND && E->Op != NdOp::INT_OR && E->Op != NdOp::INT_XOR)
    return E;
  auto ChildDemand = [&](const ExprPtr &Other) {
    // Two constants must not each give the other responsibility for a set
    // OR bit and then both erase it.
    if (!isScalarLiteral(Other) ||
        (L->Kind == ExprKind::Const && R->Kind == ExprKind::Const))
      return Demand;
    if (E->Op == NdOp::INT_AND)
      return Demand & Other->ConstVal;
    if (E->Op == NdOp::INT_OR)
      return Demand & ~Other->ConstVal;
    return Demand;
  };
  auto Left = demandMaskedBits(L, ChildDemand(R), Budget, Discardability);
  auto Right = demandMaskedBits(R, ChildDemand(L), Budget, Discardability);
  if (Left == L && Right == R)
    return E;
  // An AND with an operand the projection made zero is zero.
  if (E->Op == NdOp::INT_AND)
    for (const auto &[Zero, Other] :
         {std::pair{&Left, &Right}, std::pair{&Right, &Left}})
      if (isScalarLiteral(*Zero) && (*Zero)->ConstVal == 0 &&
          Discardability.canDiscard(*Other)) {
        auto Result = HighExpr::makeConst(0, E->Type->Size,
                                          ConstantAddressProvenance::Scalar);
        Result->Type = E->Type;
        return Result;
      }
  auto Copy = std::make_shared<HighExpr>(*E);
  Copy->Operands = {std::move(Left), std::move(Right)};
  return Copy;
}

ExprPtr projectHighIntegerBits(const ExprPtr &Value, uint64_t Demand) {
  size_t Budget = limits::ir::kHighExpressionDemandedMaskWork;
  DiscardableIntegerValues Discardability;
  return demandMaskedBits(Value, Demand, Budget, Discardability);
}

/// Rewrite \p X knowing only its low \p Bytes bytes are read (the operand
/// of a low SUBBYTES).  A partial x86 register write keeps the stale upper
/// bytes as `(old & ~0xFF) | new`; a byte read of that never sees `old`, and
/// the low bytes of a sum, difference, product or left shift never see the
/// operands' upper bytes.  Operand widths are unchanged; only subexpressions
/// that cannot affect the demanded bytes and have no effect are removed.
static ExprPtr demandLowBytes(const ExprPtr &X, unsigned Bytes) {
  if (!X || !X->Type || Bytes == 0 || Bytes >= 8 || X->Type->Size > 8)
    return X;
  auto WithOperands = [&](std::vector<ExprPtr> Operands) {
    auto Copy = std::make_shared<HighExpr>(*X);
    Copy->Operands = std::move(Operands);
    return Copy;
  };
  const bool Integer = X->Type->Kind == NdTypeKind::Int;
  // An extension's low bytes are its operand's, and so are those of an
  // integer view of another width that keeps them.
  if (Integer &&
      ((X->Kind == ExprKind::UnaryOp &&
        (X->Op == NdOp::INT_ZEXT || X->Op == NdOp::INT_SEXT)) ||
       X->Kind == ExprKind::Cast) &&
      X->Operands.size() == 1 && X->Operands[0] && X->Operands[0]->Type &&
      X->Operands[0]->Type->Kind == NdTypeKind::Int &&
      X->Operands[0]->Type->Size >= Bytes) {
    ExprPtr In = demandLowBytes(X->Operands[0], Bytes);
    return In == X->Operands[0] ? X : WithOperands({In});
  }
  if (X->Kind != ExprKind::BinOp || X->Operands.size() != 2)
    return X;
  const uint64_t Mask = (uint64_t(1) << (Bytes * 8)) - 1;
  const ExprPtr &L = X->Operands[0];
  const ExprPtr &R = X->Operands[1];
  auto Zero = [&] { return HighExpr::makeConst(0, X->Type->Size); };
  switch (X->Op) {
  case NdOp::INT_AND: {
    for (const auto &[C, Other] : {std::pair{R, L}, std::pair{L, R}})
      if (isScalarLiteral(C)) {
        if ((C->ConstVal & Mask) == 0 && Other && isEffectFree(Other))
          return Zero();
        if ((C->ConstVal & Mask) == Mask)
          return demandLowBytes(Other, Bytes);
      }
    ExprPtr NL = demandLowBytes(L, Bytes);
    ExprPtr NR = demandLowBytes(R, Bytes);
    if (NL == L && NR == R)
      return X;
    return WithOperands({NL, NR});
  }
  case NdOp::INT_OR:
  case NdOp::INT_XOR: {
    ExprPtr NL = demandLowBytes(L, Bytes);
    ExprPtr NR = demandLowBytes(R, Bytes);
    if (isScalarLiteral(NL) && isZeroConst(NL))
      return NR;
    if (isScalarLiteral(NR) && isZeroConst(NR))
      return NL;
    if (NL == L && NR == R)
      return X;
    return WithOperands({NL, NR});
  }
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT: {
    if (!Integer)
      return X;
    ExprPtr NL = demandLowBytes(L, Bytes);
    ExprPtr NR = demandLowBytes(R, Bytes);
    if (NL == L && NR == R)
      return X;
    return WithOperands({NL, NR});
  }
  case NdOp::INT_LEFT: {
    if (!Integer || !isScalarLiteral(R))
      return X;
    // Every demanded byte comes from below the shift amount: all zero.
    if (R->ConstVal >= uint64_t{Bytes} * 8 && L && isEffectFree(L))
      return Zero();
    ExprPtr NL = demandLowBytes(L, Bytes);
    return NL == L ? X : WithOperands({NL, R});
  }
  case NdOp::CONCAT: {
    // Only the low operand supplies the demanded bytes.  A high operand that
    // cannot be observed is not read at all, even an undefined one.
    if (!Integer || !L || !R || !R->Type || R->Type->Size < Bytes)
      return X;
    ExprPtr NR = demandLowBytes(R, Bytes);
    size_t Budget = ::neverd::limits::ir::kHighExprSimplifyDemandLowBytesBudget;
    if (discardableIntegerValue(L, Budget)) {
      auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, NR);
      Extended->Type = X->Type;
      return Extended;
    }
    return NR == R ? X : WithOperands({L, NR});
  }
  default:
    return X;
  }
}

/// `x OP y` truncated to \p Ty, computed at that width instead.  The low
/// bytes of a sum, difference, product or bitwise combination read only the
/// low bytes of the operands, so an extension from exactly that width, or a
/// constant, supplies them directly -- the same operation a native narrow
/// instruction lifts to.
static ExprPtr narrowTruncatedOp(const ExprPtr &Val, const TypeRef &Ty) {
  if (!Val || !Ty || Ty->Kind != NdTypeKind::Int || !Ty->Size ||
      Val->Kind != ExprKind::BinOp || !Val->Type ||
      Val->Type->Kind != NdTypeKind::Int || Val->Type->Size <= Ty->Size ||
      Val->Type->Size > 8 || Val->IntrinsicId != Intrinsic::None ||
      !Val->IntrinsicOutputs.empty() ||
      Val->MemoryOrdering != NdMemoryOrdering::None ||
      Val->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return nullptr;
  const bool Choice = Val->Op == NdOp::SELECT;
  if (Val->Operands.size() != (Choice ? 3u : 2u))
    return nullptr;
  switch (Val->Op) {
  case NdOp::SELECT:
    if (!Val->Operands[0] || Ty->IsEnum || isSourceBooleanType(Ty))
      return nullptr;
    break;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
    break;
  default:
    return nullptr;
  }
  const uint64_t Mask = (uint64_t(1) << (Ty->Size * 8)) - 1;
  auto Narrow = [&](const ExprPtr &Operand) -> ExprPtr {
    if (!Operand)
      return nullptr;
    if (Choice) {
      // A selected register may only exist on the edge that consumes it.
      // Keep the low view on that arm: evaluating a wide payload before
      // the choice would observe an unavailable value even on a dead edge.
      if (!Operand->Type || Operand->Type->Kind != NdTypeKind::Int ||
          Operand->Type->Size != Val->Type->Size)
        return nullptr;
      if (Operand->Kind == ExprKind::Var || Operand->Kind == ExprKind::Phi) {
        auto Slice = HighExpr::makeBinop(
            NdOp::SUBBYTES, Operand,
            HighExpr::makeConst(0, 4, ConstantAddressProvenance::Scalar));
        Slice->Type = Ty;
        return Slice;
      }
    }
    if (Operand->Kind == ExprKind::Const && Operand->Operands.empty() &&
        (Operand->ConstProvenance == ConstantAddressProvenance::Unknown ||
         Operand->ConstProvenance == ConstantAddressProvenance::Scalar))
      return HighExpr::makeConst(Operand->ConstVal & Mask, Ty->Size,
                                 Operand->ConstProvenance);
    if (Operand->Kind == ExprKind::UnaryOp &&
        (Operand->Op == NdOp::INT_ZEXT || Operand->Op == NdOp::INT_SEXT) &&
        Operand->Operands.size() == 1 && Operand->Operands[0] &&
        Operand->Operands[0]->Type &&
        Operand->Operands[0]->Type->Kind == NdTypeKind::Int &&
        Operand->Operands[0]->Type->Size == Ty->Size)
      return Operand->Operands[0];
    return nullptr;
  };
  const unsigned Start = Choice ? 1 : 0;
  ExprPtr NL = Narrow(Val->Operands[Start]);
  ExprPtr NR = Narrow(Val->Operands[Start + 1]);
  if (!NL || !NR)
    return nullptr;
  auto Result = std::make_shared<HighExpr>(*Val);
  Result->Operands[Start] = std::move(NL);
  Result->Operands[Start + 1] = std::move(NR);
  Result->Type = Ty;
  return Result;
}

// A narrow native result may leave the rest of its register undefined.  If a
// later mask observes only bits supplied by CONCAT's low operand, replace that
// partial-register reconstruction with an explicit zero extension.  This does
// not invent values for the unknown upper bytes: those bytes remain outside
// the mask.  Keep any high expression whose evaluation could be observable.
static bool discardMaskedConcatHigh(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::BinOp || E->Op != NdOp::INT_AND ||
      E->Operands.size() != 2 || !E->Type || E->Type->Kind != NdTypeKind::Int ||
      !E->Type->Size || E->Type->Size > 8 ||
      E->IntrinsicId != Intrinsic::None || !E->IntrinsicOutputs.empty() ||
      E->MemoryOrdering != NdMemoryOrdering::None ||
      E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;

  const auto &Mask = E->Operands[1];
  if (!Mask || Mask->Kind != ExprKind::Const || !Mask->Operands.empty() ||
      !Mask->Type || Mask->Type->Kind != NdTypeKind::Int || !Mask->Type->Size ||
      Mask->Type->Size > 8)
    return false;

  auto Joined = E->Operands[0];
  // A zero-bit logical shift does not change the bits observed by the mask.
  // AArch64 TBZ lowering can place this shift between a narrow call result
  // and its bit-zero test, even when the register's upper bytes are unknown.
  if (Joined && Joined->Kind == ExprKind::BinOp &&
      Joined->Op == NdOp::INT_RIGHT && Joined->Operands.size() == 2 &&
      Joined->Type && Joined->Type->Kind == NdTypeKind::Int &&
      Joined->Operands[0] && Joined->Operands[0]->Type &&
      Joined->Type->Size == Joined->Operands[0]->Type->Size &&
      Joined->Operands[1] && Joined->Operands[1]->Kind == ExprKind::Const &&
      Joined->Operands[1]->ConstVal == 0 &&
      Joined->IntrinsicId == Intrinsic::None &&
      Joined->IntrinsicOutputs.empty() &&
      Joined->MemoryOrdering == NdMemoryOrdering::None &&
      Joined->MemoryAddressSpace == NdMemoryAddressSpace::Default)
    Joined = Joined->Operands[0];
  if (Joined && Joined->Kind == ExprKind::Cast &&
      Joined->Operands.size() == 1 && Joined->Type && Joined->CastTo &&
      Joined->Type->Kind == NdTypeKind::Int &&
      Joined->CastTo->Kind == NdTypeKind::Int &&
      Joined->Type->Size == E->Type->Size &&
      Joined->CastTo->Size == E->Type->Size &&
      Joined->IntrinsicId == Intrinsic::None &&
      Joined->IntrinsicOutputs.empty() &&
      Joined->MemoryOrdering == NdMemoryOrdering::None &&
      Joined->MemoryAddressSpace == NdMemoryAddressSpace::Default)
    Joined = Joined->Operands[0];
  else if (Joined && Joined->Kind == ExprKind::BinOp &&
           Joined->Op == NdOp::SUBBYTES && Joined->Operands.size() == 2 &&
           Joined->Type && Joined->Type->Kind == NdTypeKind::Int &&
           Joined->Type->Size == E->Type->Size && Joined->Operands[1] &&
           Joined->Operands[1]->Kind == ExprKind::Const &&
           Joined->Operands[1]->ConstVal == 0 &&
           Joined->IntrinsicId == Intrinsic::None &&
           Joined->IntrinsicOutputs.empty() &&
           Joined->MemoryOrdering == NdMemoryOrdering::None &&
           Joined->MemoryAddressSpace == NdMemoryAddressSpace::Default)
    Joined = Joined->Operands[0];

  if (!Joined || Joined->Kind != ExprKind::BinOp ||
      Joined->Op != NdOp::CONCAT || Joined->Operands.size() != 2 ||
      !Joined->Type || Joined->Type->Kind != NdTypeKind::Int ||
      !Joined->Type->Size || Joined->Type->Size > 8 ||
      Joined->Type->Size < E->Type->Size ||
      Joined->IntrinsicId != Intrinsic::None ||
      !Joined->IntrinsicOutputs.empty() ||
      Joined->MemoryOrdering != NdMemoryOrdering::None ||
      Joined->MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;

  const auto &High = Joined->Operands[0], &Low = Joined->Operands[1];
  if (!High || !Low || !High->Type || !Low->Type ||
      High->Type->Kind != NdTypeKind::Int ||
      Low->Type->Kind != NdTypeKind::Int || !High->Type->Size ||
      !Low->Type->Size || Low->Type->Size > E->Type->Size ||
      High->Type->Size + Low->Type->Size != Joined->Type->Size)
    return false;

  const unsigned LowBits = Low->Type->Size * 8;
  const uint64_t LowMask =
      LowBits == 64 ? UINT64_MAX : (uint64_t{1} << LowBits) - uint64_t{1};
  size_t Budget =
      ::neverd::limits::ir::kHighExprSimplifyDiscardMaskedConcatHighBudget;
  if ((Mask->ConstVal & ~LowMask) != 0 ||
      !discardableIntegerValue(High, Budget))
    return false;

  auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Low);
  Extended->Type = E->Type;
  E->Operands[0] = std::move(Extended);
  return true;
}

/// Whether \p A and \p B are one integer value: the same expression,
/// possibly behind same-width integer views (a signedness cast or the full
/// low slice), as flag tests of one compare read it.
static bool sameIntegerValue(const ExprPtr &A, const ExprPtr &B) {
  auto Peel = [](ExprPtr E) {
    for (unsigned Depth = 0;
         E && Depth < ::neverd::limits::ir::
                          kHighExprSimplifySameIntegerValuePeelPeelDepthLimit;
         ++Depth) {
      const bool View =
          E->Operands.size() >= 1 && E->Operands[0] && E->Type &&
          E->Operands[0]->Type &&
          E->Operands[0]->Type->Kind == NdTypeKind::Int &&
          E->Type->Kind == NdTypeKind::Int &&
          E->Operands[0]->Type->Size == E->Type->Size &&
          ((E->Kind == ExprKind::Cast && E->Operands.size() == 1) ||
           (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
            E->Operands.size() == 2 && E->Operands[1] &&
            E->Operands[1]->Kind == ExprKind::Const &&
            E->Operands[1]->ConstVal == 0));
      if (!View)
        break;
      E = E->Operands[0];
    }
    return E;
  };
  if (!A || !B || !A->Type || !B->Type || A->Type->Size != B->Type->Size)
    return false;
  const ExprPtr PA = Peel(A), PB = Peel(B);
  return PA && PB && PA->structuralEq(*PB);
}

/// `c <= x && x != c` is `c < x`, and `x < c || x == c` is `x <= c`: the
/// unsigned or signed above / below-or-equal tests of one compare, which x86
/// spells as two flag tests (`ja` reads !CF && !ZF).
static ExprPtr mergeOrderAndEquality(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::BOOL_AND && E->Op != NdOp::BOOL_OR))
    return nullptr;
  const bool And = E->Op == NdOp::BOOL_AND;
  for (unsigned I = 0; I < 2; ++I) {
    const ExprPtr &Order = E->Operands[I], &Equality = E->Operands[1 - I];
    if (!Order || !Equality || Order->Kind != ExprKind::BinOp ||
        Equality->Kind != ExprKind::BinOp || Order->Operands.size() != 2 ||
        Equality->Operands.size() != 2 ||
        Equality->Op != (And ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL))
      continue;
    NdOp Merged = NdOp::NOP;
    if (And && Order->Op == NdOp::INT_LESSEQUAL)
      Merged = NdOp::INT_LESS;
    else if (And && Order->Op == NdOp::INT_SLESSEQUAL)
      Merged = NdOp::INT_SLESS;
    else if (!And && Order->Op == NdOp::INT_LESS)
      Merged = NdOp::INT_LESSEQUAL;
    else if (!And && Order->Op == NdOp::INT_SLESS)
      Merged = NdOp::INT_SLESSEQUAL;
    if (Merged == NdOp::NOP)
      continue;
    const ExprPtr &L = Order->Operands[0], &R = Order->Operands[1];
    const ExprPtr &P = Equality->Operands[0], &Q = Equality->Operands[1];
    if (!(sameIntegerValue(L, P) && sameIntegerValue(R, Q)) &&
        !(sameIntegerValue(L, Q) && sameIntegerValue(R, P)))
      continue;
    auto Result = std::make_shared<HighExpr>(*Order);
    Result->Op = Merged;
    return Result;
  }
  return nullptr;
}

/// `(a - b < 0) != sborrow(a, b)` is `a < b`, and `==` is `b <= a`: the
/// sign and signed-overflow flags of one subtraction, as AArch64's `b.lt`
/// (N != V) and x86's `jl` (SF != OF) test them.
ExprPtr signedOrderFromFlags(const ExprPtr &E) {
  if (!E || E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_NOTEQUAL && E->Op != NdOp::INT_EQUAL))
    return nullptr;
  for (unsigned I = 0; I < 2; ++I) {
    const ExprPtr &Sign = E->Operands[I], &Borrow = E->Operands[1 - I];
    if (!Sign || !Borrow || Sign->Kind != ExprKind::BinOp ||
        Sign->Op != NdOp::INT_SLESS || Sign->Operands.size() != 2 ||
        !isZeroConst(Sign->Operands[1]) || Borrow->Kind != ExprKind::BinOp ||
        Borrow->Op != NdOp::INT_SBOR || Borrow->Operands.size() != 2)
      continue;
    const ExprPtr &Difference = Sign->Operands[0];
    if (!Difference || Difference->Kind != ExprKind::BinOp ||
        Difference->Op != NdOp::INT_SUB || Difference->Operands.size() != 2 ||
        !Difference->Type || !Borrow->Operands[0] ||
        !Borrow->Operands[0]->Type ||
        Difference->Type->Size != Borrow->Operands[0]->Type->Size ||
        !sameIntegerValue(Difference->Operands[0], Borrow->Operands[0]) ||
        !sameIntegerValue(Difference->Operands[1], Borrow->Operands[1]))
      continue;
    const bool Less = E->Op == NdOp::INT_NOTEQUAL;
    auto Order =
        HighExpr::makeBinop(Less ? NdOp::INT_SLESS : NdOp::INT_SLESSEQUAL,
                            Less ? Borrow->Operands[0] : Borrow->Operands[1],
                            Less ? Borrow->Operands[1] : Borrow->Operands[0]);
    Order->Type = E->Type;
    return Order;
  }
  return nullptr;
}

static void simplifyExprNode(ExprPtr &E,
                             DiscardableIntegerValues &Discardability,
                             bool &Changed) {
  auto Replace = [&](ExprPtr Value) {
    Changed |= E != Value;
    E = std::move(Value);
  };

  auto Comparison = foldMaskedWordEquality(E);
  if (!Comparison)
    Comparison = foldDifferenceZeroTest(E);
  if (Comparison) {
    // A comparison may have several users. Keep its stable node (and source
    // metadata), updating its operands without modifying the shared word
    // expression from which they were recovered.
    E->Operands = std::move(Comparison->Operands);
    Changed = true;
    return;
  }

  if (auto Joined = joinLocalSlices(E)) {
    Replace(std::move(Joined));
    return;
  }

  if (auto Joined = joinUpdatedSlices(E)) {
    Replace(std::move(Joined));
    return;
  }

  if (auto Joined = joinSelectedBytes(E, Discardability)) {
    Replace(std::move(Joined));
    return;
  }

  if (auto Relation = foldFloatRelation(E)) {
    Replace(std::move(Relation));
    return;
  }

  // Machine sign extension is often lowered as (x << k) >>s k. Preserve the
  // low-byte truncation and the signed narrow interpretation explicitly.
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_ASHR &&
      E->Operands.size() == 2 && E->Type && E->Type->Kind == NdTypeKind::Int &&
      E->Type->Size <= 8 && E->Operands[0] && E->Operands[1] &&
      E->Operands[1]->Kind == ExprKind::Const) {
    const auto &Shift = E->Operands[0];
    const uint64_t Bits = E->Type->Size * 8;
    const uint64_t Amount = E->Operands[1]->ConstVal;
    if (Shift->Kind == ExprKind::BinOp && Shift->Op == NdOp::INT_LEFT &&
        Shift->Operands.size() == 2 && Shift->Type &&
        Shift->Type->Kind == NdTypeKind::Int &&
        Shift->Type->Size == E->Type->Size && Shift->Operands[0] &&
        Shift->Operands[0]->Type &&
        Shift->Operands[0]->Type->Kind == NdTypeKind::Int &&
        Shift->Operands[0]->Type->Size == E->Type->Size && Shift->Operands[1] &&
        Shift->Operands[1]->Kind == ExprKind::Const &&
        Shift->Operands[1]->ConstVal == Amount && Amount && Amount < Bits &&
        (Bits - Amount == 8 || Bits - Amount == 16 || Bits - Amount == 32)) {
      auto Narrow = std::make_shared<HighExpr>();
      Narrow->Kind = ExprKind::Cast;
      Narrow->Type = Narrow->CastTo =
          NdType::makeInt((Bits - Amount) / 8, true);
      Narrow->Operands = {Shift->Operands[0]};
      auto Extended = HighExpr::makeUnary(NdOp::INT_SEXT, Narrow);
      Extended->Type = E->Type;
      Replace(std::move(Extended));
      return;
    }
  }

  if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
      E->Operands.size() == 1 && E->Operands[0] && zeroOrOne(E->Operands[0])) {
    const auto &View = E->Operands[0];
    if (View->Operands.size() == 1 && View->Operands[0] &&
        (View->Kind == ExprKind::Cast ||
         (View->Kind == ExprKind::UnaryOp &&
          (View->Op == NdOp::INT_ZEXT || View->Op == NdOp::INT_SEXT)))) {
      auto Truth = std::make_shared<HighExpr>(*E);
      Truth->Operands = {View->Operands[0]};
      Replace(std::move(Truth));
      return;
    }
  }

  // A widened predicate still contains only zero or one. Negating its low
  // bit is logical negation, with the original result width kept explicitly.
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_AND &&
      E->Operands.size() == 2 && E->Type && E->Type->Kind == NdTypeKind::Int)
    for (unsigned I = 0; I < 2; ++I) {
      const auto &Mask = E->Operands[I];
      const auto &Not = E->Operands[1 - I];
      if (!isScalarLiteral(Mask) || Mask->ConstVal != 1 || !Not ||
          Not->Kind != ExprKind::UnaryOp || Not->Op != NdOp::INT_NOT ||
          Not->Operands.size() != 1 || !Not->Type ||
          Not->Type->Size != E->Type->Size || !zeroOrOne(Not->Operands[0]))
        continue;
      auto Truth = HighExpr::makeUnary(NdOp::BOOL_NOT, Not->Operands[0]);
      Truth->Type = NdType::makeInt(1, false);
      auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Truth);
      Extended->Type = E->Type;
      Replace(std::move(Extended));
      return;
    }

  // Re-reading the low part of a partially defined register does not read
  // its upper padding. Keep the original CONCAT for any other, wider uses,
  // and never discard a call, memory access, or potentially trapping value.
  const bool IntegerCast = E->Kind == ExprKind::Cast &&
                           E->Operands.size() == 1 && E->CastTo &&
                           E->CastTo->Kind == NdTypeKind::Int && E->Type &&
                           E->CastTo->Size == E->Type->Size &&
                           E->CastTo->IsSigned == E->Type->IsSigned;
  const bool LowSlice = E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
                        E->Operands.size() == 2 && E->Operands[1] &&
                        E->Operands[1]->Kind == ExprKind::Const &&
                        E->Operands[1]->ConstVal == 0;
  if ((IntegerCast || LowSlice) && E->Type &&
      E->Type->Kind == NdTypeKind::Int && E->Type->Size &&
      E->IntrinsicId == Intrinsic::None && E->IntrinsicOutputs.empty() &&
      E->MemoryOrdering == NdMemoryOrdering::None &&
      E->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    const auto &Joined = E->Operands[0];
    if (Joined && Joined->Kind == ExprKind::BinOp &&
        Joined->Op == NdOp::CONCAT && Joined->Operands.size() == 2 &&
        Joined->Type && Joined->Type->Kind == NdTypeKind::Int &&
        Joined->Type->Size <= 16 && Joined->IntrinsicId == Intrinsic::None &&
        Joined->IntrinsicOutputs.empty() &&
        Joined->MemoryOrdering == NdMemoryOrdering::None &&
        Joined->MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      const auto &High = Joined->Operands[0], &Low = Joined->Operands[1];
      size_t Budget = ::neverd::limits::ir::kHighExpressionDiscardedConcatWork;
      if (High && Low && High->Type && Low->Type &&
          High->Type->Kind == NdTypeKind::Int &&
          Low->Type->Kind == NdTypeKind::Int && High->Type->Size &&
          Low->Type->Size == E->Type->Size &&
          High->Type->Size + Low->Type->Size == Joined->Type->Size &&
          discardableIntegerValue(High, Budget)) {
        if (Low->Type->IsSigned == E->Type->IsSigned) {
          Replace(Low);
        } else {
          auto Cast = std::make_shared<HighExpr>();
          Cast->Kind = ExprKind::Cast;
          Cast->Type = Cast->CastTo = E->Type;
          Cast->Operands = {Low};
          Replace(std::move(Cast));
        }
        return;
      }
    }
  }

  // A slice within one part of a join reads that part: a lane of a vector
  // the expression has just assembled.  Printed whole, the join repeats at
  // every lane read, and again at every level that slices it.  The other
  // part is not evaluated, so it must be a value nothing would miss.
  for (bool Narrowed = true; Narrowed;) {
    Narrowed = false;
    if (E->Kind != ExprKind::BinOp || E->Op != NdOp::SUBBYTES ||
        E->Operands.size() != 2 || !E->Operands[0] || !E->Operands[1] ||
        E->Operands[1]->Kind != ExprKind::Const || !E->Type ||
        E->Type->Kind != NdTypeKind::Int || !E->Type->Size ||
        E->IntrinsicId != Intrinsic::None || !E->IntrinsicOutputs.empty() ||
        E->MemoryOrdering != NdMemoryOrdering::None ||
        E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      break;
    const auto &Joined = E->Operands[0];
    if (Joined->Kind != ExprKind::BinOp || Joined->Op != NdOp::CONCAT ||
        Joined->Operands.size() != 2 || !Joined->Type ||
        Joined->Type->Kind != NdTypeKind::Int ||
        Joined->IntrinsicId != Intrinsic::None ||
        !Joined->IntrinsicOutputs.empty() ||
        Joined->MemoryOrdering != NdMemoryOrdering::None ||
        Joined->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      break;
    const ExprPtr High = Joined->Operands[0], Low = Joined->Operands[1];
    if (!High || !Low || !High->Type || !Low->Type ||
        High->Type->Kind != NdTypeKind::Int ||
        Low->Type->Kind != NdTypeKind::Int ||
        High->Type->Size + Low->Type->Size != Joined->Type->Size)
      break;
    const uint64_t Offset = E->Operands[1]->ConstVal;
    const uint64_t Bytes = E->Type->Size, LowBytes = Low->Type->Size;
    size_t Budget = ::neverd::limits::ir::kHighExpressionPointerReadWork;
    ExprPtr Part;
    uint64_t PartOffset = 0;
    if (Offset + Bytes <= LowBytes && harmlessIntegerValue(High, Budget)) {
      Part = Low;
      PartOffset = Offset;
    } else if (Offset >= LowBytes &&
               Offset + Bytes <= LowBytes + High->Type->Size &&
               harmlessIntegerValue(Low, Budget)) {
      Part = High;
      PartOffset = Offset - LowBytes;
    }
    if (!Part)
      break;
    if (PartOffset == 0 && Part->Type->Size == Bytes) {
      if (Part->Type->IsSigned == E->Type->IsSigned) {
        Replace(Part);
      } else {
        auto Cast = std::make_shared<HighExpr>();
        Cast->Kind = ExprKind::Cast;
        Cast->Type = Cast->CastTo = E->Type;
        Cast->Operands = {Part};
        Replace(std::move(Cast));
      }
      return;
    }
    // Rewrite a copy: another parent may read the join itself.
    auto Slice = std::make_shared<HighExpr>(*E);
    Slice->Operands = {
        Part, HighExpr::makeConst(PartOffset, E->Operands[1]->Type
                                                  ? E->Operands[1]->Type->Size
                                                  : 4)};
    Replace(std::move(Slice));
    Narrowed = true;
  }

  if (auto Folded = foldTruthLiteral(E, Discardability)) {
    Replace(std::move(Folded));
    return;
  }

  if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
      !E->Operands.empty() && E->Operands[0]->Kind == ExprKind::BinOp &&
      E->Operands[0]->Operands.size() == 2) {
    const ExprPtr &InnerExpr = E->Operands[0];
    NdOp NegOp = NdOp::NOP;
    bool SwapOperands = false;
    switch (InnerExpr->Op) {
    case NdOp::INT_EQUAL:
      NegOp = NdOp::INT_NOTEQUAL;
      break;
    case NdOp::INT_NOTEQUAL:
      NegOp = NdOp::INT_EQUAL;
      break;
    case NdOp::INT_LESS:
      NegOp = NdOp::INT_LESSEQUAL;
      SwapOperands = true;
      break;
    case NdOp::INT_SLESS:
      NegOp = NdOp::INT_SLESSEQUAL;
      SwapOperands = true;
      break;
    case NdOp::INT_LESSEQUAL:
      NegOp = NdOp::INT_LESS;
      SwapOperands = true;
      break;
    case NdOp::INT_SLESSEQUAL:
      NegOp = NdOp::INT_SLESS;
      SwapOperands = true;
      break;
    default:
      break;
    }
    if (NegOp != NdOp::NOP) {
      // The negated comparison replaces `!(cmp)` and only `!(cmp)`.  Every
      // other rewrite in this file holds wherever its node appears, so writing
      // through the pointer is safe for them; this one holds only under this
      // parent.  HighIR is a graph, so the comparison may well have another
      // parent that has no negation to cancel it, and turning `<` into `<=` in
      // place would silently flip that other reading of the same test.
      auto Negated = std::make_shared<HighExpr>(*InnerExpr);
      Negated->Op = NegOp;
      if (SwapOperands)
        std::swap(Negated->Operands[0], Negated->Operands[1]);
      Replace(std::move(Negated));
    }
  }

  if (E->Kind == ExprKind::Cast && E->Type &&
      E->Type->Kind == NdTypeKind::Int && E->Operands.size() == 1 &&
      E->Operands[0] && E->Operands[0]->Type &&
      E->Operands[0]->Type->Size > E->Type->Size) {
    if (ExprPtr Demanded = demandLowBytes(E->Operands[0], E->Type->Size);
        Demanded != E->Operands[0]) {
      auto Copy = std::make_shared<HighExpr>(*E);
      Copy->Operands[0] = std::move(Demanded);
      Replace(std::move(Copy));
    }
    if (ExprPtr Narrowed = narrowTruncatedOp(E->Operands[0], E->Type))
      Replace(std::move(Narrowed));
    return;
  }

  // A selection on a constant reads one arm.
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT &&
      E->Operands.size() == 3 && isScalarLiteral(E->Operands[0]) &&
      E->Operands[0]->Type->Size <= sizeof(uint64_t) && E->Operands[1] &&
      E->Operands[2] && E->Type && E->Type->Kind == NdTypeKind::Int) {
    const bool Taken = literalBits(E->Operands[0]) != 0;
    const ExprPtr Kept = E->Operands[Taken ? 1 : 2];
    size_t Budget = ::neverd::limits::ir::kHighExpressionMemoryReadWork;
    if (Kept->Type && Kept->Type->Kind == NdTypeKind::Int &&
        Kept->Type->Size == E->Type->Size &&
        harmlessIntegerValue(E->Operands[Taken ? 2 : 1], Budget)) {
      if (Kept->Type->IsSigned == E->Type->IsSigned) {
        Replace(Kept);
      } else {
        auto Cast = std::make_shared<HighExpr>();
        Cast->Kind = ExprKind::Cast;
        Cast->Type = Cast->CastTo = E->Type;
        Cast->Operands = {Kept};
        Replace(std::move(Cast));
      }
      return;
    }
  }

  // A truth value selects one or zero as itself: -O0 AArch64 materializes
  // `a == b` as `cset w8, eq`, which reads `a == b ? 1 : 0`.  A condition
  // that may hold another value selects as `c != 0` does, and stays.
  if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT &&
      E->Operands.size() == 3 && E->Type && E->Type->Kind == NdTypeKind::Int &&
      isScalarLiteral(E->Operands[1]) && isScalarLiteral(E->Operands[2]) &&
      E->Operands[1]->ConstVal + E->Operands[2]->ConstVal == 1 &&
      E->Operands[1]->ConstVal <= 1 && zeroOrOne(E->Operands[0]) &&
      E->Operands[0]->Type->Size <= E->Type->Size) {
    ExprPtr Truth = E->Operands[0];
    if (E->Operands[1]->ConstVal == 0)
      Truth = HighExpr::makeUnary(NdOp::BOOL_NOT, Truth);
    if (Truth->Type->Size == E->Type->Size) {
      Replace(asIntegerType(Truth, E->Type));
    } else {
      auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Truth);
      Extended->Type = E->Type;
      Replace(std::move(Extended));
    }
    return;
  }

  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2)
    return;

  if (ExprPtr Identity = foldWordIdentity(E, nullptr)) {
    Replace(std::move(Identity));
    return;
  }

  // Mask projection can leave two literals. Compute in the machine word,
  // retaining the result's signed interpretation even for a set high bit.
  if (isScalarLiteral(E->Operands[0]) && isScalarLiteral(E->Operands[1]) &&
      E->Operands[0]->Type->Size == E->Operands[1]->Type->Size &&
      E->Operands[0]->Type->Size <= sizeof(uint64_t) && isPlainInteger(E)) {
    const unsigned Bits = E->Operands[0]->Type->Size * 8;
    const uint64_t A = literalBits(E->Operands[0]);
    const uint64_t B = literalBits(E->Operands[1]);
    auto Signed = [&](uint64_t V) {
      return Bits == 64 ? static_cast<int64_t>(V)
                        : static_cast<int64_t>(V << (64 - Bits)) >> (64 - Bits);
    };
    std::optional<uint64_t> Result;
    switch (E->Op) {
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      if (E->Type->Size == E->Operands[0]->Type->Size)
        Result = E->Op == NdOp::INT_AND  ? A & B
                 : E->Op == NdOp::INT_OR ? A | B
                                         : A ^ B;
      break;
    case NdOp::INT_EQUAL:
      Result = A == B;
      break;
    case NdOp::INT_NOTEQUAL:
      Result = A != B;
      break;
    case NdOp::INT_LESS:
      Result = A < B;
      break;
    case NdOp::INT_LESSEQUAL:
      Result = A <= B;
      break;
    case NdOp::INT_SLESS:
      Result = Signed(A) < Signed(B);
      break;
    case NdOp::INT_SLESSEQUAL:
      Result = Signed(A) <= Signed(B);
      break;
    default:
      break;
    }
    if (Result) {
      auto Literal = HighExpr::makeConst(*Result, E->Type->Size,
                                         ConstantAddressProvenance::Scalar);
      Literal->Type = E->Type;
      Replace(std::move(Literal));
      return;
    }
  }

  if (ExprPtr Merged = mergeOrderAndEquality(E)) {
    Replace(std::move(Merged));
    return;
  }
  if (ExprPtr Order = signedOrderFromFlags(E)) {
    Replace(std::move(Order));
    return;
  }

  Changed |= discardMaskedConcatHigh(E);

  if (E->Op == NdOp::INT_AND && E->Type && E->Type->Kind == NdTypeKind::Int &&
      E->Type->Size && E->Type->Size <= 8 &&
      E->IntrinsicId == Intrinsic::None && E->IntrinsicOutputs.empty() &&
      E->MemoryOrdering == NdMemoryOrdering::None &&
      E->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
      E->Operands[0] && E->Operands[1])
    for (unsigned I = 0; I < 2; ++I)
      if (isScalarLiteral(E->Operands[I]) && E->Operands[1 - I]->Type &&
          E->Operands[1 - I]->Type->Size == E->Type->Size) {
        size_t Budget = ::neverd::limits::ir::kHighExpressionDemandedMaskWork;
        auto Projected =
            demandMaskedBits(E->Operands[1 - I], E->Operands[I]->ConstVal,
                             Budget, Discardability);
        if (Projected != E->Operands[1 - I]) {
          auto Copy = std::make_shared<HighExpr>(*E);
          Copy->Operands[1 - I] = std::move(Projected);
          Replace(std::move(Copy));
        }
        break;
      }

  // Sub-piece identity elimination.  SUBBYTES(x, 0) that extracts x's full
  // width, or the low bytes of a zero/sign-extended value back to its
  // original width, is a no-op.  Such chains arise from modelling x86-64
  // sub-register writes (an EAX write zero-extends into RAX, then the low
  // half is re-read); leaving them in place would block store-forwarding and
  // the RDTSC hi/lo collapse.
  if (E->Op == NdOp::SUBBYTES && E->Operands[0]->Kind == ExprKind::Undef &&
      !Win64CallStackInput::from(E->Operands[0]->Var) &&
      E->Operands[1]->Kind == ExprKind::Const && E->Type && E->Type->Size &&
      E->Operands[0]->Type && E->Type->Size <= E->Operands[0]->Type->Size &&
      E->Operands[1]->ConstVal <=
          unsigned(E->Operands[0]->Type->Size - E->Type->Size)) {
    // Taking bytes of an unknown word transports an unknown slice. It is
    // not yet an observation: a later join may select a known definition.
    auto Slice = HighExpr::makeUndef(E->Type->Size);
    Slice->Type = E->Type;
    Replace(std::move(Slice));
    return;
  }
  if (E->Op == NdOp::SUBBYTES && E->Operands[1]->Kind == ExprKind::Const &&
      E->Operands[1]->ConstVal == 0 && E->Type) {
    if (ExprPtr Demanded = demandLowBytes(E->Operands[0], E->Type->Size);
        Demanded != E->Operands[0]) {
      // Rewrite a copy: HighIR shares nodes, and another parent may read
      // the whole register value.
      auto Copy = std::make_shared<HighExpr>(*E);
      Copy->Operands[0] = std::move(Demanded);
      Replace(std::move(Copy));
    }
    if (ExprPtr Narrowed = narrowTruncatedOp(E->Operands[0], E->Type)) {
      Replace(std::move(Narrowed));
      return;
    }
    const auto &Val = E->Operands[0];
    if (Val->Type && Val->Type->Size == E->Type->Size) {
      Replace(Val);
      return;
    }
    if (Val->Kind == ExprKind::UnaryOp &&
        (Val->Op == NdOp::INT_ZEXT || Val->Op == NdOp::INT_SEXT) &&
        !Val->Operands.empty() && Val->Operands[0]->Type &&
        Val->Operands[0]->Type->Size == E->Type->Size) {
      Replace(Val->Operands[0]);
      return;
    }
  }

  // For scalar literals only: subtracting link-time address bits would
  // detach a symbolic operand from its backing when the image moves.
  // (x + c) == k is x == k - c, and likewise !=: the sum wraps at its width
  // and equality compares the bits, so the fold is exact where an ordered
  // comparison's would not be.  `x + 1 == 0` is how a compiler tests for -1.
  // The constant takes the sum's type, a signed one printing -1; the sum,
  // which another expression may share, is left as it is.
  if ((E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL) &&
      E->Operands[0]->Kind == ExprKind::BinOp &&
      E->Operands[0]->Op == NdOp::INT_ADD &&
      E->Operands[0]->Operands.size() == 2 && isScalarLiteral(E->Operands[1]) &&
      isPlainInteger(E->Operands[0]) && isPlainInteger(E)) {
    const ExprPtr Sum = E->Operands[0];
    const unsigned Bytes = Sum->Type->Size;
    const auto SameWidth = [&](const ExprPtr &Operand) {
      return Operand && Operand->Type && Operand->Type->Size == Bytes;
    };
    for (unsigned Index = 0; Index < 2 && Bytes >= 1 && Bytes <= 8; ++Index) {
      const ExprPtr &Addend = Sum->Operands[Index];
      const ExprPtr &Value = Sum->Operands[1 - Index];
      if (!isScalarLiteral(Addend) || !SameWidth(Addend) || !SameWidth(Value) ||
          !SameWidth(E->Operands[1]))
        continue;
      const uint64_t Mask =
          Bytes == 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * Bytes)) - 1;
      auto Folded = HighExpr::makeConst(
          (E->Operands[1]->ConstVal - Addend->ConstVal) & Mask, Bytes,
          ConstantAddressProvenance::Scalar);
      Folded->Type = Sum->Type;
      E->Operands[0] = Value;
      E->Operands[1] = std::move(Folded);
      Changed = true;
      break;
    }
  }

  // Changing the spelling of a negative integer must preserve its scalar
  // evidence. An explicit address, including a high kernel address, is not a
  // negative offset and must keep its original identity. A low-64-bit constant
  // is positive in a wider word; mixed-width additions need their original
  // extension before interpreting its sign.
  if (E->Op == NdOp::INT_ADD && E->Operands[1]->Kind == ExprKind::Const &&
      E->Type && E->Type->Size && E->Type->Size <= sizeof(uint64_t) &&
      E->Operands[1]->Type && E->Operands[1]->Type->Kind == NdTypeKind::Int &&
      E->Operands[1]->Type->Size == E->Type->Size &&
      (E->Operands[1]->ConstProvenance == ConstantAddressProvenance::Scalar ||
       E->Operands[1]->ConstProvenance == ConstantAddressProvenance::Unknown)) {
    int64_t SignedVal = static_cast<int64_t>(E->Operands[1]->ConstVal);
    if (SignedVal < 0) {
      E->Op = NdOp::INT_SUB;
      Changed = true;
      E->Operands[1] = HighExpr::makeConst(
          uint64_t(0) - static_cast<uint64_t>(SignedVal),
          E->Operands[1]->Type ? E->Operands[1]->Type->Size : 8,
          E->Operands[1]->ConstProvenance);
    }
  }

  // A value that is 0 or 1 masked by one is itself (`cset w8, ne; and w8,
  // w8, #1`).
  if (E->Op == NdOp::INT_AND && E->Type && E->Type->Kind == NdTypeKind::Int)
    for (unsigned I = 0; I < 2; ++I)
      if (isScalarLiteral(E->Operands[I]) && E->Operands[I]->ConstVal == 1 &&
          E->Operands[1 - I] && E->Operands[1 - I]->Type &&
          E->Operands[1 - I]->Type->Kind == NdTypeKind::Int &&
          E->Operands[1 - I]->Type->Size == E->Type->Size &&
          zeroOrOne(E->Operands[1 - I])) {
        Replace(asIntegerType(E->Operands[1 - I], E->Type));
        return;
      }

  // `and [mem], 0` lifts as a read of the old value masked to zero.
  if ((E->Op == NdOp::INT_AND || E->Op == NdOp::INT_MULT) && E->Type &&
      E->Type->Size <= 8)
    for (unsigned I = 0; I < 2; ++I)
      if (isZeroConst(E->Operands[I]) && E->Operands[1 - I] &&
          Discardability.canDiscard(E->Operands[1 - I])) {
        auto Zero = HighExpr::makeConst(0, E->Type->Size);
        Zero->Type = E->Type;
        Replace(std::move(Zero));
        return;
      }

  // A zero-based image can place a relocatable address at zero. In
  // ADRP + ADD #0 the scalar addend is the identity, even if both values
  // are zero. Keep the address occurrence and its provenance.
  if ((E->Op == NdOp::INT_SUB || E->Op == NdOp::INT_ADD) &&
      isScalarLiteral(E->Operands[1]) && E->Operands[1]->ConstVal == 0)
    Replace(E->Operands[0]);
  else if (E->Op == NdOp::INT_ADD && isScalarLiteral(E->Operands[0]) &&
           E->Operands[0]->ConstVal == 0)
    Replace(E->Operands[1]);
  else if (E->Op == NdOp::INT_MULT && isScalarLiteral(E->Operands[1]) &&
           E->Operands[1]->ConstVal == 1)
    Replace(E->Operands[0]);
  // A shift by zero, as AArch64's `tbz x, #0` tests bit 0 as `(x >> 0) & 1`.
  else if ((E->Op == NdOp::INT_LEFT || E->Op == NdOp::INT_RIGHT ||
            E->Op == NdOp::INT_ASHR) &&
           isZeroConst(E->Operands[1]) && E->Type && E->Operands[0]->Type &&
           E->Operands[0]->Type->Size == E->Type->Size)
    Replace(E->Operands[0]);
  else if ((E->Op == NdOp::INT_LEFT || E->Op == NdOp::INT_RIGHT ||
            E->Op == NdOp::INT_ASHR) &&
           isZeroConst(E->Operands[0]) && E->Type && E->Type->Size &&
           E->Type->Size <= 8 && isScalarLiteral(E->Operands[1]) &&
           E->Operands[1]->ConstVal < E->Type->Size * 8u) {
    auto Zero = HighExpr::makeConst(0, E->Type->Size);
    Zero->Type = E->Type;
    Replace(std::move(Zero));
  }
}

/// The word identities alone at \p E, reading through the locals of
/// \p Words: at a sum, difference or AND, and at a narrowing view of a wider
/// one (a conversion or its low bytes).
static void foldWordIdentityNode(ExprPtr &E, const HighSSAWords &Words,
                                 bool &Changed) {
  if (!E || !E->Type || E->Type->Kind != NdTypeKind::Int)
    return;
  const bool Narrowing =
      (E->Kind == ExprKind::Cast && E->Operands.size() == 1) ||
      (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
       E->Operands.size() == 2 && E->Operands[1] &&
       E->Operands[1]->Kind == ExprKind::Const &&
       E->Operands[1]->ConstVal == 0);
  ExprPtr Identity;
  if (Narrowing && E->Operands[0] && E->Operands[0]->Type &&
      E->Operands[0]->Type->Size > E->Type->Size)
    Identity = foldTruncatedWordIdentity(E->Operands[0], E->Type, Words);
  else if (E->Kind == ExprKind::BinOp)
    Identity = foldWordIdentity(E, &Words);
  if (!Identity)
    Identity = foldFloatRelation(E, &Words);
  if (Identity) {
    Changed = true;
    E = std::move(Identity);
  }
}

namespace {

// On an operand DAG each child has its final effect when the simplifier
// returns to its parent. Keep that fact with the existing visit mark.
class SimplificationEffects {
  enum class State { Visiting, Plain, Ordered };
  llvm::SmallDenseMap<const HighExpr *, State> Visits;
  const std::vector<HighStmt> &Statements;
  std::optional<HighExprSet> Ancestors;
  HighExprSet TargetNodes;

  // An unfinished ancestor can reach an ordered sibling we have yet to see.
  // Resolve such cycles once with the full graph. Earlier replacements
  // contain only pure operands and preserve every boundary and its ancestors.
  void indexGraph() {
    if (Ancestors)
      return;
    std::vector<const HighExpr *> Roots;
    walkStmts(Statements, [&](const HighStmt &S) {
      forEachRhsExpr(S, [&](const ExprPtr &E) { Roots.push_back(E.get()); });
    });
    Ancestors = findOrderedMemoryAncestors(Roots);
  }

  // Indirect targets are read for effects but are not operand rewrite slots.
  // Share a separate walk across targets. Until a boundary is found, every
  // completed walk proves all its nodes clear, even around a back edge.
  void checkTarget(const HighExpr *Target) {
    llvm::SmallVector<const HighExpr *> Work{Target};
    while (!Work.empty()) {
      const auto *E = Work.pop_back_val();
      if (!TargetNodes.insert(E).second)
        continue;
      if (high_detail::hasOwnMemoryBoundary(*E)) {
        indexGraph();
        return;
      }
      E->forEachChildExpr(
          [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
    }
  }

public:
  explicit SimplificationEffects(const std::vector<HighStmt> &Stmts)
      : Statements(Stmts) {}

  bool enter(const ExprPtr &Node, bool &ParentOrdered) {
    const HighExpr &E = *Node;
    if (E.IndirectTarget && !Ancestors)
      checkTarget(E.IndirectTarget.get());
    if (E.Operands.empty()) {
      ParentOrdered |= high_detail::hasOwnMemoryBoundary(E);
      return false;
    }
    // A repeated path or a cycle first enters a node with several owners.
    // Keep earlier marks visible even after a rewrite dropped an edge.
    if (Node.use_count() == 1 && (Visits.empty() || !Visits.contains(&E)))
      return true;
    const auto [It, Added] = Visits.try_emplace(&E, State::Visiting);
    if (!Added) {
      if (It->second == State::Visiting)
        indexGraph();
      ParentOrdered |= It->second == State::Ordered;
    }
    return Added;
  }

  bool finish(const HighExpr &E, bool OrderedChild) {
    const bool Ordered =
        Ancestors ? Ancestors->contains(&E)
                  : OrderedChild || high_detail::hasOwnMemoryBoundary(E);
    if (!Visits.empty())
      if (const auto It = Visits.find(&E); It != Visits.end())
        It->second = Ordered ? State::Ordered : State::Plain;
    return Ordered;
  }
};

} // namespace

// Preserve operand order and the existing once-per-node visitation without
// placing the large local-rewrite frame on the stack at every expression
// level. A parent is rewritten only after its operand slots have finished;
// those slots remain valid while their parent is waiting in the worklist.
static void
simplifyExprGraph(ExprPtr &Root, SimplificationEffects &Effects,
                  std::unordered_map<ExprPtr, ExprPtr> &Replacements,
                  DiscardableIntegerValues &Discardability,
                  const HighSSAWords *Words, bool &Changed) {
  auto Enter = [&](ExprPtr &E, bool &ParentOrdered) {
    if (!E)
      return false;
    if (Effects.enter(E, ParentOrdered))
      return true;
    if (!E->Operands.empty() && !Replacements.empty())
      if (const auto It = Replacements.find(E); It != Replacements.end()) {
        Changed |= E != It->second;
        E = It->second;
      }
    return false;
  };
  bool RootOrdered = false;
  if (!Enter(Root, RootOrdered))
    return;
  struct Frame {
    ExprPtr *Slot;
    size_t NextOperand;
    bool OrderedChild = false;
  };
  llvm::SmallVector<Frame, 16> Work{{&Root, 0}};
  while (!Work.empty()) {
    auto &Current = Work.back();
    auto &Expr = *Current.Slot;
    if (Current.NextOperand < Expr->Operands.size()) {
      auto &Child = Expr->Operands[Current.NextOperand++];
      if (Enter(Child, Current.OrderedChild))
        Work.push_back({&Child, 0});
      continue;
    }
    auto *Slot = Current.Slot;
    const bool Ordered = Effects.finish(*Expr, Current.OrderedChild);
    Work.pop_back();
    if (Ordered) {
      if (!Work.empty())
        Work.back().OrderedChild = true;
      continue;
    }
    auto Original = *Slot;
    if (!Words)
      simplifyExprNode(*Slot, Discardability, Changed);
    else
      foldWordIdentityNode(*Slot, *Words, Changed);
    // A replacement changes this pointer slot, not the other parents of the
    // shared node. Publish it to every later use, retaining its old identity
    // so allocations made by a rewrite cannot reuse a visited pointer.
    if (*Slot != Original)
      Replacements.emplace(std::move(Original), *Slot);
  }
}

static bool simplifyAllExprs(std::vector<HighStmt> &Stmts,
                             const HighSSAWords *Words);

bool simplifyAllExprs(std::vector<HighStmt> &Stmts) {
  return simplifyAllExprs(Stmts, nullptr);
}

bool foldWordIdentities(std::vector<HighStmt> &Stmts,
                        const HighSSAWords &Words) {
  return !Words.empty() && simplifyAllExprs(Stmts, &Words);
}

static bool simplifyAllExprs(std::vector<HighStmt> &Stmts,
                             const HighSSAWords *Words) {
  SimplificationEffects Effects(Stmts);
  DiscardableIntegerValues Discardability;
  std::unordered_map<ExprPtr, ExprPtr> Replacements;
  bool Changed = false;
  walkStmts(Stmts, [&](HighStmt &S) {
    forEachRhsExpr(S, [&](ExprPtr &EP) {
      simplifyExprGraph(EP, Effects, Replacements, Discardability, Words,
                        Changed);
    });
  });
  return Changed;
}

} // namespace neverd
