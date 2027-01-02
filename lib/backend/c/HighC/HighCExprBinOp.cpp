//===- HighCExprBinOp.cpp - HighIR binary expression rendering -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Binary operator rendering and precedence handling for the HighIR C emitter.
///
//===----------------------------------------------------------------------===//

#include "../CDeferredValue.h"
#include "../CLogicalCondition.h"
#include "../UnalignedMemory.h"
#include "../render/X86/X86AtomicRmw.h"
#include "HighCWriter.h"

#include "neverd/Limits.h"
#include "neverd/backend/Limits.h"
#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/high/HighIntegerProjection.h"

#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

namespace neverd {

namespace {

/// The precedence of a cast expression, above every binary operator.
constexpr int kCastPrecedence = 11;

// A linker symbol can reside at VA zero in a flat image. It must still
// participate in the rebuilt arithmetic, unlike a literal zero.
bool isScalarZero(const HighExpr *Value) {
  return Value && Value->Kind == ExprKind::Const && Value->ConstVal == 0 &&
         !isAddressProvenance(Value->ConstProvenance);
}

constexpr int getOpPrecedence(NdOp Op) {
  switch (Op) {
  case NdOp::BOOL_OR:
    return 1;
  case NdOp::BOOL_AND:
    return 2;
  case NdOp::INT_OR:
    return 3;
  case NdOp::INT_XOR:
    return 4;
  case NdOp::INT_AND:
    return 5;
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
    return 6;
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
    return 7;
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
    return 8;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
    return 9;
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV:
    return 10;
  default:
    return 0;
  }
}

/// The type C converts both operands of arithmetic to (C17 6.3.1.8), given
/// each as its byte width and signedness: an operand narrower than int
/// becomes int; of two in one signedness the wider wins; otherwise the
/// unsigned one, unless the signed one is wider.  int is 4 bytes on every
/// target.
std::pair<uint16_t, bool> commonArithmeticType(std::pair<uint16_t, bool> A,
                                               std::pair<uint16_t, bool> B) {
  const auto Promote = [](std::pair<uint16_t, bool> Type) {
    return Type.first < 4 ? std::pair<uint16_t, bool>{4, true} : Type;
  };
  A = Promote(A);
  B = Promote(B);
  if (A.second == B.second)
    return {std::max(A.first, B.first), A.second};
  const auto &Unsigned = A.second ? B : A;
  const auto &Signed = A.second ? A : B;
  return Unsigned.first >= Signed.first ? Unsigned : Signed;
}

/// The type C gives an unsuffixed integer literal (C17 6.4.4.1), as its byte
/// width and signedness: the first of int, long and long long that holds a
/// decimal value, and for a hexadecimal one also each unsigned type after its
/// signed one.  A negated literal has the literal's type.  int is 4 bytes on
/// every target and long long 8, so a value beyond 32 bits is 8 bytes
/// whatever long is.
std::optional<std::pair<uint16_t, bool>> literalType(llvm::StringRef Text) {
  Text.consume_front("-");
  const bool Hex = Text.starts_with("0x") || Text.starts_with("0X");
  uint64_t Value = 0;
  if (Text.getAsInteger(0, Value))
    return std::nullopt;
  if (Value <= uint64_t(std::numeric_limits<int32_t>::max()))
    return std::pair<uint16_t, bool>{4, true};
  if (Hex && Value <= std::numeric_limits<uint32_t>::max())
    return std::pair<uint16_t, bool>{4, false};
  if (Value <= uint64_t(std::numeric_limits<int64_t>::max()))
    return std::pair<uint16_t, bool>{8, true};
  if (Hex)
    return std::pair<uint16_t, bool>{8, false};
  return std::nullopt;
}

/// Whether the integer \p Count is certainly below \p Limit, so a shift by it
/// needs no guard against C's undefined overshift: a constant, a mask by a
/// small constant (x86 masks a variable count to the operand width), or such
/// a value through a conversion that keeps it.
bool countBelow(const HighExpr &Count, uint64_t Limit, unsigned Depth = 0) {
  if (Count.Kind == ExprKind::Const)
    return Count.ConstVal < Limit;
  if (Depth > ::neverd::limits::backend::kHighCExprBinOpCountBelowDepthLimit ||
      !Count.Type || Count.Type->Kind != NdTypeKind::Int ||
      Count.Type->Size == 0)
    return false;
  // A value below Limit keeps it in any width that holds Limit - 1.
  const auto Holds = [&](uint16_t Bytes) {
    return Bytes >= 8 || Limit <= (uint64_t{1} << (Bytes * 8));
  };
  if (!Holds(Count.Type->Size))
    return false;
  if (Count.Kind == ExprKind::BinOp && Count.Op == NdOp::INT_AND &&
      Count.Operands.size() == 2) {
    const uint64_t Mask = Count.Type->Size >= 8
                              ? ~uint64_t{0}
                              : (uint64_t{1} << (Count.Type->Size * 8)) - 1;
    return std::any_of(Count.Operands.begin(), Count.Operands.end(),
                       [&](const ExprPtr &Side) {
                         return Side && Side->Kind == ExprKind::Const &&
                                (Side->ConstVal & Mask) < Limit;
                       });
  }
  const HighExpr *Inner = nullptr;
  if (Count.Kind == ExprKind::BinOp && Count.Op == NdOp::SUBBYTES &&
      Count.Operands.size() == 2 && Count.Operands[1] &&
      Count.Operands[1]->Kind == ExprKind::Const &&
      Count.Operands[1]->ConstVal == 0)
    Inner = Count.Operands[0].get();
  else if (Count.Operands.size() == 1 &&
           (Count.Kind == ExprKind::Cast || Count.Kind == ExprKind::BitCast ||
            (Count.Kind == ExprKind::UnaryOp &&
             (Count.Op == NdOp::INT_ZEXT || Count.Op == NdOp::INT_SEXT))))
    Inner = Count.Operands[0].get();
  if (!Inner || !Inner->Type || Inner->Type->Kind != NdTypeKind::Int ||
      Inner->Type->Size == 0)
    return false;
  // A sign extension keeps only a value whose top bit is clear.
  const bool SignExtends =
      Inner->Type->Size < Count.Type->Size &&
      ((Count.Kind == ExprKind::UnaryOp && Count.Op == NdOp::INT_SEXT) ||
       (Count.Kind == ExprKind::Cast && Inner->Type->IsSigned));
  if (SignExtends && Limit > (uint64_t{1} << (Inner->Type->Size * 8 - 1)))
    return false;
  return countBelow(*Inner, Limit, Depth + 1);
}

} // anonymous namespace

std::optional<c_availability::Predicate>
HighCWriter::availabilityInArm(const HighExpr &E, bool Taken) const {
  const auto Test = SelectTests.find(&E);
  if (Test == SelectTests.end())
    return SelectedArm;
  c_availability::Predicate Known = Test->second;
  if (!Taken)
    Known.Allowed ^= c_availability::Any;
  return Known;
}

std::optional<std::string> HighCWriter::logicalChoiceStr(const HighExpr &E,
                                                         bool Inverted,
                                                         bool Tested,
                                                         int ParentPrec) {
  const auto IsChoice = [](const HighExpr &Value) {
    return Value.Kind == ExprKind::BinOp && Value.Op == NdOp::SELECT &&
           Value.Operands.size() == 3 && Value.Operands[0] &&
           Value.Operands[1] && Value.Operands[2] && Value.Type &&
           Value.Type->Kind == NdTypeKind::Int && !Value.Type->IsEnum;
  };
  const auto IsFixed = [](const HighExpr &Value) {
    return Value.Kind == ExprKind::Const && Value.Operands.empty() &&
           Value.ConstVal <= 1;
  };
  // Whether C yields 0 or 1 for a value, which a choice of such ones does too.
  const auto YieldsTruth = [&](auto &&Self, const HighExpr &Value,
                               unsigned Depth) -> bool {
    const HighExpr *Inner = truthTestedValue(&Value);
    if (!Inner || Depth > limits::kMaxIntegerViewUnwrapDepth)
      return false;
    return IsFixed(*Inner) || printsTruthValue(*Inner) ||
           (IsChoice(*Inner) && Self(Self, *Inner->Operands[1], Depth + 1) &&
            Self(Self, *Inner->Operands[2], Depth + 1));
  };
  if (!IsChoice(E))
    return std::nullopt;
  for (const unsigned Fixed : {2u, 1u}) {
    const HighExpr &Open = *E.Operands[3 - Fixed];
    if (!IsFixed(*E.Operands[Fixed]) || Open.Kind == ExprKind::Const ||
        !(YieldsTruth(YieldsTruth, Open, 0) ||
          (Tested && Open.Type && Open.Type->Kind == NdTypeKind::Int &&
           Open.Type->Size == E.Type->Size)))
      continue;
    // Both `c ? x : 0` and `c ? 1 : x` ask for c, the other two for its
    // inverse, and the inverse of either for the inverse of both conditions.
    const bool Holds = E.Operands[Fixed]->ConstVal != 0;
    const bool Direct = Holds == (Fixed == 1);
    std::string Test = Direct != Inverted ? condStr(*E.Operands[0])
                                          : invertCondStr(*E.Operands[0]);
    llvm::SaveAndRestore<std::optional<c_availability::Predicate>> Scope(
        SelectedArm, availabilityInArm(E, /*Taken=*/Fixed == 2));
    std::string Rest = Inverted ? invertCondStr(Open) : condStr(Open);
    const bool IsAnd = Holds == Inverted;
    std::string Text =
        joinLogicalConditions(std::move(Test), std::move(Rest), IsAnd);
    if (getOpPrecedence(IsAnd ? NdOp::BOOL_AND : NdOp::BOOL_OR) <= ParentPrec)
      Text = "(" + std::move(Text) + ")";
    return Text;
  }
  return std::nullopt;
}

std::string HighCWriter::renderBinOp(const HighExpr &E, int ParentPrec) {
  // A slice of address bits is an integer use as well. Do not extend the
  // view to aggregate results: their slices select named return fields.
  if (E.Op == NdOp::SUBBYTES && E.Type && E.Type->Kind == NdTypeKind::Int &&
      E.Operands[0]->Type && E.Operands[0]->Type->Kind == NdTypeKind::Ptr) {
    const HighExpr *Source = E.Operands[0].get();
    const bool Added = IntegerViewOperands.insert(Source).second;
    std::string Text = renderBinOpOperands(E, ParentPrec);
    if (Added)
      IntegerViewOperands.erase(Source);
    return Text;
  }
  switch (E.Op) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL: {
    const auto &Left = E.Operands[0]->Type;
    const auto &Right = E.Operands[1]->Type;
    if (!Left || !Right ||
        !((Left->Kind == NdTypeKind::Ptr && Right->Kind == NdTypeKind::Int) ||
          (Right->Kind == NdTypeKind::Ptr && Left->Kind == NdTypeKind::Int)))
      return renderBinOpOperands(E, ParentPrec);
    break;
  }
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
    break;
  default:
    return renderBinOpOperands(E, ParentPrec);
  }
  // Only arithmetic and bitwise operators require an integer address for
  // a string literal. Comparisons keep the ordinary literal and null rules.
  const bool Equality = E.Op == NdOp::INT_EQUAL || E.Op == NdOp::INT_NOTEQUAL;
  llvm::SmallVector<const HighExpr *, 2> Added;
  if (!Equality)
    for (const auto &Operand : E.Operands)
      if (Operand && Operand->Kind == ExprKind::Const &&
          LiteralAddressOperands.insert(Operand.get()).second)
        Added.push_back(Operand.get());
  // C has no bitwise, shift, multiplicative or remainder operator on a
  // pointer, so a frame slot address used by one is an integer there.
  llvm::SmallVector<const HighExpr *, 2> IntegerViews;
  for (const auto &Operand : E.Operands) {
    if (!Operand)
      continue;
    const HighExpr *Source = Operand.get();
    if (Equality || E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB) {
      // Keep genuine addresses, but a shifted pointer supplies machine
      // bits, not a C element offset or a pointer to an incomplete record.
      if (!Source->Type || Source->Type->Kind != NdTypeKind::Ptr)
        continue;
      Source = forwardedExpr(Source);
      if (!Source || Source->Kind != ExprKind::BinOp ||
          (Source->Op != NdOp::INT_ASHR && Source->Op != NdOp::INT_RIGHT))
        continue;
    }
    if (IntegerViewOperands.insert(Source).second)
      IntegerViews.push_back(Source);
  }
  std::string Rendered = renderBinOpOperands(E, ParentPrec);
  for (const HighExpr *Operand : Added)
    LiteralAddressOperands.erase(Operand);
  for (const HighExpr *Operand : IntegerViews)
    IntegerViewOperands.erase(Operand);
  return Rendered;
}

std::string HighCWriter::renderBinOpOperands(const HighExpr &E, int ParentPrec,
                                             FoldedRelation Fold) {
  if (E.Op == NdOp::BOOL_XOR) {
    return typedText(E,
                     "(!!(" + condStr(*E.Operands[0]) + ") != !!(" +
                         condStr(*E.Operands[1]) + "))",
                     sizeof(int32_t), true);
  }
  if ((E.Op == NdOp::INT_AND || E.Op == NdOp::INT_OR) && E.Type &&
      E.Type->Kind == NdTypeKind::Int && !E.Type->IsEnum &&
      (E.Type->Size == 1 || E.Type->Size == 2 || E.Type->Size == 4 ||
       E.Type->Size == 8) &&
      E.Operands.size() == 2)
    for (unsigned I = 0; I < 2; ++I) {
      const auto &Unknown = E.Operands[I];
      const auto &Known = E.Operands[1 - I];
      if (!Unknown || !Known || !isUnknownCallOperand(Unknown.get()) ||
          isUnknownCallOperand(Known.get()) ||
          (Known->Kind != ExprKind::Var && Known->Kind != ExprKind::Phi &&
           Known->Kind != ExprKind::Const) ||
          !Known->Type || Known->Type->Size != E.Type->Size)
        continue;
      const std::string Value = exprStr(*Known);
      // A forwarded load/call must keep its native evaluation and effects.
      if (Known->Kind == ExprKind::Const || Value == varName(Known->Var))
        return shortCircuitUnknownBits(
            E.Op == NdOp::INT_AND, E.Type->Size * 8, typeToC(E.Type),
            exprStr(*Unknown), Value,
            Known->Kind == ExprKind::Const ? std::optional(Known->ConstVal)
                                           : std::nullopt);
    }
  auto IsZeroLike = [this](const ExprPtr &Op) {
    if (!Op)
      return false;
    return isScalarZero(unwrapIntegerView(Op.get()));
  };
  if (E.Operands.size() == 2 &&
      (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_OR ||
       E.Op == NdOp::INT_XOR)) {
    if (IsZeroLike(E.Operands[0]) && E.Operands[1])
      return exprStr(*E.Operands[1], ParentPrec);
    if (IsZeroLike(E.Operands[1]) && E.Operands[0])
      return exprStr(*E.Operands[0], ParentPrec);
  }
  if (E.Op == NdOp::INT_SUB && E.Operands.size() == 2 &&
      IsZeroLike(E.Operands[1]) && E.Operands[0])
    return exprStr(*E.Operands[0], ParentPrec);
  if ((E.Op == NdOp::FLOAT_MIN || E.Op == NdOp::FLOAT_MAX) &&
      E.Operands.size() == 2 && E.Operands[0] && E.Operands[1]) {
    std::string Name = E.Op == NdOp::FLOAT_MIN
                           ? "__builtin_elementwise_minimum"
                           : "__builtin_elementwise_maximum";
    if (E.Type && E.Type->Kind == NdTypeKind::Float)
      if (const auto It = FloatExtremaHelpers.find({E.Op, E.Type->Size});
          It != FloatExtremaHelpers.end())
        Name = It->second;
    return Name + "(" + exprStr(*E.Operands[0]) + ", " +
           exprStr(*E.Operands[1]) + ")";
  }
  if ((E.Op == NdOp::FLOAT_MINNUM || E.Op == NdOp::FLOAT_MAXNUM) &&
      E.Operands.size() == 2 && E.Operands[0] && E.Operands[1]) {
    const char *Name = E.Op == NdOp::FLOAT_MINNUM ? "__builtin_elementwise_min"
                                                  : "__builtin_elementwise_max";
    return std::string(Name) + "(" + exprStr(*E.Operands[0]) + ", " +
           exprStr(*E.Operands[1]) + ")";
  }
  // Fold `0 - (0 - value)` only when both zero operands are known constants.
  // Unknown operands must retain their failure at the point of use.
  if (E.Op == NdOp::INT_SUB && E.Operands.size() == 2 &&
      IsZeroLike(E.Operands[0]) && E.Operands[1]) {
    const HighExpr *Inner = unwrapIntegerView(E.Operands[1].get());
    if (Inner && Inner->Kind == ExprKind::BinOp && Inner->Op == NdOp::INT_SUB &&
        Inner->Operands.size() == 2 && IsZeroLike(Inner->Operands[0]) &&
        Inner->Operands[1])
      return exprStr(*Inner->Operands[1], ParentPrec);
  }

  auto IsCompareOp = [](NdOp Op) {
    switch (Op) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::FLOAT_EQUAL:
    case NdOp::FLOAT_NOTEQUAL:
    case NdOp::FLOAT_LESS:
    case NdOp::FLOAT_LESSEQUAL:
      return true;
    default:
      return false;
    }
  };
  if (E.Operands.size() == 2 && E.Operands[0] && E.Operands[1] &&
      (E.Op == NdOp::INT_NOTEQUAL || E.Op == NdOp::INT_EQUAL)) {
    const HighExpr *Cmp =
        IsZeroLike(E.Operands[1])   ? truthTestedValue(E.Operands[0].get())
        : IsZeroLike(E.Operands[0]) ? truthTestedValue(E.Operands[1].get())
                                    : nullptr;
    if (Cmp && Cmp->Kind == ExprKind::BinOp && IsCompareOp(Cmp->Op)) {
      if (E.Op == NdOp::INT_NOTEQUAL)
        return exprStr(*Cmp, ParentPrec);
      return invertedTruthValue(*Cmp, E, ParentPrec);
    }
  }
  if (E.Op == NdOp::BOOL_OR || E.Op == NdOp::INT_OR)
    if (auto NonPositive = nonPositiveComparison(E))
      return renderBinOp(*NonPositive, ParentPrec);
  if ((E.Op == NdOp::BOOL_AND || E.Op == NdOp::BOOL_OR) &&
      E.Operands.size() == 2 && E.Operands[0] && E.Operands[1]) {
    // These operators produce 0 or 1 in both a branch and a value.
    std::string Result = condStrImpl(E);
    if (getOpPrecedence(E.Op) <= ParentPrec)
      Result = "(" + Result + ")";
    return typedText(E, std::move(Result), sizeof(int32_t), true);
  }

  // `(x << n) | (x >> (width-n))` is a rotate.  Print a rotate builtin
  // instead of the nested unsigned-shift casts Hex-Rays beats with `__ROL8__`.
  if (E.Op == NdOp::INT_OR && E.Operands.size() == 2 && E.Operands[0] &&
      E.Operands[1]) {
    auto ShiftCount = [this](const HighExpr *Op, NdOp Kind, uint64_t &Count,
                             const HighExpr *&Src) -> bool {
      Op = unwrapIntegerView(Op);
      if (!Op || Op->Kind != ExprKind::BinOp || Op->Op != Kind ||
          Op->Operands.size() != 2 || !Op->Operands[0] || !Op->Operands[1] ||
          Op->Operands[1]->Kind != ExprKind::Const)
        return false;
      Count = Op->Operands[1]->ConstVal;
      Src = unwrapIntegerView(Op->Operands[0].get());
      return Src != nullptr;
    };
    const HighExpr *LeftSrc = nullptr;
    const HighExpr *RightSrc = nullptr;
    uint64_t LeftCount = 0;
    uint64_t RightCount = 0;
    const bool LeftIsShl =
        ShiftCount(E.Operands[0].get(), NdOp::INT_LEFT, LeftCount, LeftSrc) &&
        ShiftCount(E.Operands[1].get(), NdOp::INT_RIGHT, RightCount, RightSrc);
    const bool LeftIsShr =
        !LeftIsShl &&
        ShiftCount(E.Operands[0].get(), NdOp::INT_RIGHT, RightCount,
                   RightSrc) &&
        ShiftCount(E.Operands[1].get(), NdOp::INT_LEFT, LeftCount, LeftSrc);
    if ((LeftIsShl || LeftIsShr) && LeftSrc && RightSrc &&
        exprStr(*LeftSrc) == exprStr(*RightSrc)) {
      const uint16_t Size = E.Type && E.Type->Kind == NdTypeKind::Int
                                ? E.Type->Size
                                : (LeftSrc->Type ? LeftSrc->Type->Size : 0);
      const uint64_t Bits = static_cast<uint64_t>(Size) * 8u;
      if (Size == 1 || Size == 2 || Size == 4 || Size == 8) {
        if (LeftCount < Bits && RightCount < Bits &&
            LeftCount + RightCount == Bits) {
          return "__builtin_rotateleft" + std::to_string(Bits) + "(" +
                 exprStr(*LeftSrc) + ", " + std::to_string(LeftCount) + ")";
        }
      }
    }
  }

  if (E.Op == NdOp::FLOAT_FMA) {
    const char *Builtin = nullptr;
#define NEVERD_C_FLOAT_TYPE(Bytes, Spelling, FusedMultiplyAdd, ComputesWider)  \
  if (E.Type && E.Type->Size == Bytes)                                         \
    Builtin = FusedMultiplyAdd;
#include "neverd/backend/c/render/CFloatTypes.def"
    if (E.Operands.size() != 3 || !E.Type ||
        E.Type->Kind != NdTypeKind::Float || !Builtin)
      llvm::report_fatal_error(
          "HighC cannot render an invalid fused multiply-add");
    std::string Result = std::string(Builtin) + "(";
    for (unsigned I = 0; I < 3; ++I) {
      const auto &Operand = E.Operands[I];
      if (!Operand || !Operand->Type ||
          Operand->Type->Kind != NdTypeKind::Float ||
          Operand->Type->Size != E.Type->Size)
        llvm::report_fatal_error(
            "HighC fused multiply-add has incompatible operands");
      if (I)
        Result += ", ";
      Result += "(" + typeToC(E.Type) + ")(" + exprStr(*Operand) + ")";
    }
    return Result + ")";
  }
  if (E.Op == NdOp::SELECT && E.Operands.size() == 3) {
    if (std::optional<std::string> Logical = logicalChoiceStr(
            E, /*Inverted=*/false, /*Tested=*/&E == TruthTested, ParentPrec))
      return typedText(E, std::move(*Logical), sizeof(int32_t), true);
    const std::string Condition = condStr(*E.Operands[0]);
    auto Arm = [&](bool Taken, bool Integer) {
      llvm::SaveAndRestore<std::optional<c_availability::Predicate>> Scope(
          SelectedArm, availabilityInArm(E, Taken));
      const auto &Value = *E.Operands[Taken ? 1 : 2];
      auto Text = Integer ? integerView(Value, E.Type, 3) : exprStr(Value);
      Text += selectedAddressNote(Value);
      return Text;
    };
    // C converts both arms to the type their printed types share, which an
    // unsigned local would make unsigned under a signed select: each integer
    // arm takes the select's own type.
    if (E.Type && E.Type->Kind == NdTypeKind::Int && !E.Type->IsEnum &&
        E.Operands[1] && E.Operands[2]) {
      // Even two byte or halfword arms produce an int in C.
      const std::pair ArmType{E.Type->Size, E.Type->IsSigned};
      const auto [Bytes, Signed] = commonArithmeticType(ArmType, ArmType);
      return typedText(E,
                       "(" + Condition + " ? " + Arm(true, true) + " : " +
                           Arm(false, true) + ")",
                       Bytes, Signed);
    }
    return "(" + Condition + " ? " + Arm(true, false) + " : " +
           Arm(false, false) + ")";
  }
  auto atomicMemberAddr = [&](const HighExpr &Atomic) -> std::string {
    if (Atomic.SourceReturnSlotOffset) {
      auto Address = renderX86ReturnSlotAddress(
          MemoryIdentifiers.allocate("llvm_return_slot"));
      if (*Atomic.SourceReturnSlotOffset)
        Address = "((unsigned char *)" + Address + " + " +
                  std::to_string(*Atomic.SourceReturnSlotOffset) + ")";
      return Address;
    }
    if (Atomic.Operands.empty() || !Atomic.Operands[0])
      return {};
    if (Atomic.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      if (auto Member = typedMemberAccess(
              *Atomic.Operands[0], Atomic.Type ? Atomic.Type->Size : 0,
              /*EnterNestedAtZero=*/true, accessClassOf(&Atomic)))
        return "&" + *Member;
    return memoryAddress(*Atomic.Operands[0], Atomic.MemoryAddressSpace);
  };
  auto CompareExchange = [&](const HighExpr &Atomic, bool SuccessOnly) {
    return atomicCompareExchangeExpr(
        Atomic.Type, atomicMemberAddr(Atomic), exprStr(*Atomic.Operands[1]),
        exprStr(*Atomic.Operands[2]), Atomic.MemoryOrdering,
        Atomic.MemoryAddressSpace, SuccessOnly);
  };
  if (E.Op == NdOp::ATOMIC_CMPXCHG && E.Operands.size() == 3)
    return CompareExchange(E, false);
  if (E.Operands.size() != 2)
    return "/* bad binop */";

  // old == expected is exactly the success bit of a strong exchange only
  // for the same unchanged, full-width word. Do not fold loads, stack
  // storage, forwarded expressions or a comparison with a different value.
  if (Fold == FoldedRelation::None &&
      (E.Op == NdOp::INT_EQUAL || E.Op == NdOp::INT_NOTEQUAL)) {
    for (unsigned Side : {0u, 1u}) {
      const auto &CAS = E.Operands[Side];
      const auto &Word = E.Operands[!Side];
      if (!CAS || CAS->Kind != ExprKind::BinOp ||
          CAS->Op != NdOp::ATOMIC_CMPXCHG || CAS->Operands.size() != 3 ||
          !CAS->Type || CAS->Type->Kind != NdTypeKind::Int || !Word ||
          Word->Kind != ExprKind::Var ||
          (Word->Var.Kind != MedVar::Temp && Word->Var.Kind != MedVar::Reg) ||
          !Word->Type || Word->Type->Kind != NdTypeKind::Int ||
          Word->Type->Size != CAS->Type->Size ||
          Word->Var.Size != CAS->Type->Size || !CAS->Operands[1] ||
          CAS->Operands[1]->Kind != ExprKind::Var || !CAS->Operands[1]->Type ||
          CAS->Operands[1]->Type->Kind != NdTypeKind::Int ||
          !sameComparisonValue(Word.get(), CAS->Operands[1].get()))
        continue;
      const auto Name = varName(Word->Var);
      const auto Decl = DeclaredCTypes.find(Name);
      if (Decl == DeclaredCTypes.end() || !Decl->second ||
          Decl->second->Kind != NdTypeKind::Int ||
          Decl->second->Size != CAS->Type->Size || CopyForward.count(Name) ||
          ValueForward.count(Name))
        continue;
      auto Call = CompareExchange(*CAS, true);
      if (SourceRecorder && CurrentFunc)
        Call = SourceRecorder->expression(CurrentFunc->Entry, *CAS,
                                          std::move(Call));
      return E.Op == NdOp::INT_EQUAL ? Call : "!" + Call;
    }
  }

  if (E.Op == NdOp::ATOMIC_XCHG)
    return atomicExchangeExpr(E.Type, atomicMemberAddr(E),
                              exprStr(*E.Operands[1]), E.MemoryOrdering,
                              E.MemoryAddressSpace);
  if (E.Op == NdOp::ATOMIC_ADD)
    return atomicFetchAddExpr(E.Type, atomicMemberAddr(E),
                              exprStr(*E.Operands[1]), E.MemoryOrdering,
                              E.MemoryAddressSpace);

  if ((E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB ||
       E.Op == NdOp::INT_MULT) &&
      E.Type && E.Type->Kind == NdTypeKind::Int) {
    const uint16_t Size = E.Type->Size;
    // A declared uint32_t/uint64_t operand makes the whole C operation
    // unsigned at the machine width, even if HighIR views its result as
    // signed. Keep that readable spelling when the other operand is unsigned
    // at the same width or a small positive C int.
    // Do not apply this to narrow integers (C promotes them to int), signed
    // declarations (overflow is undefined), or two untyped constants.
    // A local printed under a name declared unsigned at \p Width, as the
    // signedness pass leaves most locals that wrapping arithmetic reads.
    auto DeclaredUnsignedLocal = [&](const ExprPtr &Value, uint16_t Width) {
      return declaredLocalInteger(*Value, Width, false);
    };
    if (Size == 4 || Size == 8) {
      auto NaturalUnsignedOperand =
          [&](const ExprPtr &Value) -> std::optional<bool> {
        // A register/temporary may be forwarded to a named stack load. Check
        // both the forwarded source type and the spelling actually printed.
        const HighExpr *Printed = forwardedExpr(Value.get());
        if (!Printed)
          return std::nullopt;
        if (Printed->Kind == ExprKind::Const) {
          if (Printed->ConstVal <= 0x7fffffffULL &&
              exprStr(*Value) == constStr(Printed->ConstVal))
            return false;
          return std::nullopt;
        }
        if (Printed->Kind == ExprKind::Var &&
            Printed->Var.Kind == MedVar::Param) {
          const TypeRef Decl = declaredParamType(Printed->Var);
          if (Decl && Decl->Kind == NdTypeKind::Int && !Decl->IsSigned &&
              !Decl->IsEnum && Decl->Size == Size &&
              exprStr(*Value) == varName(Printed->Var))
            return true;
          return std::nullopt;
        }
        if (DeclaredUnsignedLocal(Value, Size))
          return true;
        if (Printed->Kind == ExprKind::Load &&
            Printed->MemoryOrdering == NdMemoryOrdering::None &&
            Printed->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            !Printed->Operands.empty() && Printed->Operands[0]) {
          const auto Disp = frameDisplacement(*Printed->Operands[0]);
          if (!Disp)
            return std::nullopt;
          const auto Slot = FrameSlots.find(*Disp);
          if (const auto Home = incomingHomeParamName(*Disp);
              Home && Slot != FrameSlots.end() && *Home == Slot->second.Name)
            return std::nullopt;
          if (Slot != FrameSlots.end() && Slot->second.Type &&
              Slot->second.Type->Kind == NdTypeKind::Int &&
              !Slot->second.Type->IsSigned && !Slot->second.Type->IsEnum &&
              Slot->second.Type->Size == Size &&
              exprStr(*Value) == Slot->second.Name)
            return true;
        }
        return std::nullopt;
      };
      const auto LeftUnsigned = NaturalUnsignedOperand(E.Operands[0]);
      const auto RightUnsigned = NaturalUnsignedOperand(E.Operands[1]);
      if (LeftUnsigned && RightUnsigned && (*LeftUnsigned || *RightUnsigned)) {
        const char *Symbol = E.Op == NdOp::INT_ADD   ? " + "
                             : E.Op == NdOp::INT_SUB ? " - "
                                                     : " * ";
        const std::string Value =
            exprStr(*E.Operands[0]) + Symbol + exprStr(*E.Operands[1]);
        if (E.Type->IsSigned)
          return signedCarrierResult(E, Value, getOpPrecedence(E.Op), Size);
        return typedText(
            E, ParentPrec >= getOpPrecedence(E.Op) ? "(" + Value + ")" : Value,
            Size, false);
      }
    }
    const auto IntegerWidth = [](uint16_t Width) {
      return Width >= 1 && Width <= 16;
    };
    if (IntegerWidth(Size) && E.Operands[0]->Type && E.Operands[1]->Type &&
        E.Operands[0]->Type->Kind == NdTypeKind::Int &&
        E.Operands[1]->Type->Kind == NdTypeKind::Int &&
        IntegerWidth(E.Operands[0]->Type->Size) &&
        IntegerWidth(E.Operands[1]->Type->Size)) {
      const auto Unsigned = typeToC(NdType::makeInt(Size, false));
      // Machine arithmetic wraps at its result width. C's signed overflow
      // and integer promotions do not: even uint16_t multiplication can
      // overflow promoted int. Compute in an unsigned carrier, truncate,
      // then restore the signed interpretation of exactly those bits.
      const uint16_t CarrierSize = Size < 4 ? 4 : Size;
      const auto Carrier = typeToC(NdType::makeInt(CarrierSize, false));
      // A literal printed as a plain number converts to the carrier with the
      // other operand, so it needs no cast of its own: only its bits at its
      // own width matter, zero-extended when that is narrower than the
      // result.  The value is that of a signed literal when the widths match.
      auto PlainLiteral = [&](const ExprPtr &Value) -> std::optional<int64_t> {
        const uint16_t Width = Value->Type->Size;
        if (Value->Kind != ExprKind::Const || Width > 8)
          return std::nullopt;
        // A symbol, enumerator or address prints as something else.
        const std::string Printed = exprStr(*Value);
        llvm::StringRef Digits = llvm::StringRef(Printed).ltrim('-');
        const bool Hex = Digits.consume_front("0x");
        if (Digits.empty() || !llvm::all_of(Digits, [Hex](char C) {
              return Hex ? llvm::isHexDigit(C) : llvm::isDigit(C);
            }))
          return std::nullopt;
        const uint64_t Mask =
            Width == 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * Width)) - 1;
        const uint64_t Bits = Value->ConstVal & Mask;
        if (Width != Size || !(Bits >> (8 * Width - 1)))
          return Bits <= uint64_t(std::numeric_limits<int64_t>::max())
                     ? std::optional<int64_t>(static_cast<int64_t>(Bits))
                     : std::nullopt;
        return static_cast<int64_t>(Bits | ~Mask);
      };
      const int OperandPrec = getOpPrecedence(E.Op);
      auto Operand = [&](const ExprPtr &Value) {
        const uint16_t Width = Value->Type->Size;
        // A zero-extension printed as `(T)(uintN_t)x` only needs the carrier
        // in place of T, and a 0 or 1 not even the byte view.
        if (Value->Kind == ExprKind::UnaryOp && Value->Op == NdOp::INT_ZEXT &&
            Width == CarrierSize && !typedCallResult(Value.get()) &&
            !Value->Operands.empty() && Value->Operands[0] &&
            Value->Operands[0]->Kind != ExprKind::Const &&
            Value->Operands[0]->Type &&
            Value->Operands[0]->Type->Size < CarrierSize)
          return "(" + Carrier + ")" +
                 (printsTruthValue(*Value->Operands[0])
                      ? exprStr(*Value->Operands[0], 99)
                      : integerView(*Value->Operands[0],
                                    NdType::makeInt(
                                        Value->Operands[0]->Type->Size, false),
                                    99));
        if (Width == CarrierSize)
          return integerView(*Value, NdType::makeInt(Width, false),
                             OperandPrec);
        return "(" + Carrier + ")" +
               integerView(*Value, NdType::makeInt(Width, false), 99);
      };
      // The literal keeps the carrier's width: a 32-bit carrier must not
      // meet a wider literal type.
      auto LiteralText = [&](int64_t Literal) {
        if (Literal < 0 &&
            Literal >= -static_cast<int64_t>(limits::kDecimalConstThreshold))
          return std::to_string(Literal);
        uint64_t Bits = static_cast<uint64_t>(Literal);
        if (CarrierSize == 4)
          Bits &= 0xFFFFFFFFu;
        return constStr(Bits);
      };
      NdOp Op = E.Op;
      std::string Left, Right;
      const auto LeftLiteral = PlainLiteral(E.Operands[0]);
      const auto RightLiteral = PlainLiteral(E.Operands[1]);
      if (RightLiteral && !LeftLiteral) {
        Left = Operand(E.Operands[0]);
        int64_t Literal = *RightLiteral;
        // `x + -8` reads as the `x - 8` it computes, and the other way round.
        if (Literal < 0 && Literal != std::numeric_limits<int64_t>::min() &&
            (Op == NdOp::INT_ADD || Op == NdOp::INT_SUB)) {
          Op = Op == NdOp::INT_ADD ? NdOp::INT_SUB : NdOp::INT_ADD;
          Literal = -Literal;
        }
        Right = LiteralText(Literal);
      } else if (LeftLiteral && !RightLiteral) {
        Left = LiteralText(*LeftLiteral);
        Right = Operand(E.Operands[1]);
      } else {
        Left = Operand(E.Operands[0]);
        Right = Operand(E.Operands[1]);
      }
      const char *Symbol = Op == NdOp::INT_ADD   ? " + "
                           : Op == NdOp::INT_SUB ? " - "
                                                 : " * ";
      // At a carrier width the unsigned carrier is the result already.
      const bool AtCarrier = CarrierSize == Size;
      std::string Value = Left + Symbol + Right;
      if (!AtCarrier)
        Value = "(" + Unsigned + ")(" + Value + ")";
      if (E.Type->IsSigned)
        return signedCarrierResult(
            E, Value, AtCarrier ? getOpPrecedence(Op) : kCastPrecedence, Size);
      return typedText(E,
                       AtCarrier && getOpPrecedence(Op) <= ParentPrec
                           ? "(" + Value + ")"
                           : Value,
                       Size, false);
    }
  }

  // FJCVTZS exactness compares the original double bit pattern with the
  // signed i32 result converted back to double.  High-C otherwise represents
  // register values as integers, so preserve the bit-cast on the FP operand
  // instead of rendering this particular FLOAT_EQUAL as an integer compare.
  if (E.Op == NdOp::FLOAT_EQUAL) {
    const HighExpr *Converted = nullptr;
    const HighExpr *Raw = nullptr;
    if (E.Operands[0]->Kind == ExprKind::UnaryOp &&
        E.Operands[0]->Op == NdOp::FLOAT_INT2FLOAT) {
      Converted = E.Operands[0].get();
      Raw = E.Operands[1].get();
    } else if (E.Operands[1]->Kind == ExprKind::UnaryOp &&
               E.Operands[1]->Op == NdOp::FLOAT_INT2FLOAT) {
      Converted = E.Operands[1].get();
      Raw = E.Operands[0].get();
    }
    if (Converted && Raw && Converted->Operands.size() == 1 && Raw->Type &&
        Raw->Type->Kind == NdTypeKind::Int && Raw->Type->Size == 8 &&
        Converted->Operands[0]->Type &&
        Converted->Operands[0]->Type->Size == 4) {
      return "__builtin_bit_cast(double, (uint64_t)(" + exprStr(*Raw) +
             ")) == (double)(int32_t)(" + exprStr(*Converted->Operands[0]) +
             ")";
    }
  }

  switch (E.Op) {
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR: {
    const uint16_t Size = E.Operands[0]->Type ? E.Operands[0]->Type->Size : 0;
    if (Size == 0 || Size > 16)
      break;
    const bool Arithmetic = E.Op == NdOp::INT_ASHR;
    const auto SourceType = typeToC(NdType::makeInt(Size, Arithmetic));
    // A pointer can reach the shift through an inferred address difference.
    // In an integer operand it must not turn back into a pointer after the
    // shift. Even an arithmetic shift supplies unsigned bits to a following
    // wrapping multiplication.
    const bool PointerBits = E.Type && E.Type->Kind == NdTypeKind::Ptr &&
                             IntegerViewOperands.count(&E);
    const auto ResultType =
        typeToC(E.Type && !PointerBits ? E.Type : NdType::makeInt(Size, false));
    // A shift of at least an int keeps its source type, so a result of that
    // very type needs no conversion back.
    const bool KeepsType =
        Size >= 4 && E.Type && E.Type->Kind == NdTypeKind::Int &&
        E.Type->Size == Size && E.Type->IsSigned == Arithmetic;
    const auto RestoreType = [&](const std::string &Value) {
      if (PointerBits)
        return typedText(E, "(" + ResultType + ")" + Value, Size, false);
      if (KeepsType)
        return Value;
      return "(" + ResultType + ")" + Value;
    };
    // An operand that already prints with the source type keeps its text.
    const std::string LeftText = exprStr(*E.Operands[0]);
    const auto LeftPrinted = printedIntegerType(*E.Operands[0]);
    const auto Left = (LeftPrinted && LeftPrinted->first == Size &&
                               LeftPrinted->second == Arithmetic
                           ? ""
                           : "(" + SourceType + ")") +
                      c_memory::castOperand(LeftText);
    const auto Limit = std::to_string(Size * 8u);
    // The opcode determines sign extension independently of inferred types.
    // Preserve the count's own width, then guard C's undefined overshifts.
    const auto Fallback =
        Arithmetic ? "(" + Left + " >> " + std::to_string(Size * 8u - 1) + ")"
                   : "0";
    if (E.Operands[1]->Kind == ExprKind::Const) {
      const uint64_t Count = E.Operands[1]->ConstVal;
      return RestoreType(Count < Size * 8u
                             ? "(" + Left + " >> " + std::to_string(Count) + ")"
                             : Fallback);
    }
    // A count masked below the width needs no overshift guard.
    if (countBelow(*E.Operands[1], Size * 8u))
      return RestoreType("(" + Left + " >> " +
                         c_memory::castOperand(exprStr(*E.Operands[1])) + ")");
    const auto CountType = typeToC(NdType::makeInt(
        E.Operands[1]->Type ? E.Operands[1]->Type->Size : 8, false));
    const auto Right =
        "(" + CountType + ")" + c_memory::castOperand(exprStr(*E.Operands[1]));
    return RestoreType("(" + Right + " < " + Limit + " ? " + Left + " >> " +
                       Right + " : " + Fallback + ")");
  }
  case NdOp::INT_LEFT: {
    const uint16_t Size = E.Type ? E.Type->Size : 0;
    if (Size == 0 || Size > 16)
      break;
    const uint16_t SourceSize =
        E.Operands[0]->Type ? E.Operands[0]->Type->Size : Size;
    const auto ResultType = typeToC(NdType::makeInt(Size, false));
    const auto SourceType = typeToC(NdType::makeInt(SourceSize, false));
    // uint8_t/uint16_t still undergo integer promotion in C. Shift in at
    // least unsigned int, then restore the operation's exact result width.
    const auto CarrierType =
        typeToC(NdType::makeInt(Size < 4 ? 4 : Size, false));
    const std::string Left = c_memory::castOperand(exprStr(*E.Operands[0]));
    const std::string Right = c_memory::castOperand(exprStr(*E.Operands[1]));
    // An operand that already prints unsigned at the source width needs no
    // source cast, and at the carrier width no carrier cast either.
    const auto LeftPrinted = printedIntegerType(*E.Operands[0]);
    const bool LeftIsSource =
        LeftPrinted && LeftPrinted->first == SourceSize && !LeftPrinted->second;
    // At a carrier width the shifted carrier is the result already.
    const std::string Shifted =
        (LeftIsSource && SourceType == CarrierType
             ? ""
             : "(" + CarrierType + ")" +
                   (SourceType == CarrierType || LeftIsSource
                        ? ""
                        : "(" + SourceType + ")")) +
        Left + " << " + Right;
    const bool AtCarrier = ResultType == CarrierType;
    const auto Shift = AtCarrier ? "(" + Shifted + ")"
                                 : "(" + ResultType + ")(" + Shifted + ")";
    if (E.Operands[1]->Kind == ExprKind::Const &&
        E.Operands[1]->ConstVal >= Size * 8u)
      return "0";
    // The shift happens in an unsigned carrier and comes back at the
    // operation's width, unsigned, whatever its type says.
    // A constant or masked count below the width needs no overshift guard.
    if (countBelow(*E.Operands[1], Size * 8u))
      return typedText(E,
                       AtCarrier && getOpPrecedence(NdOp::INT_LEFT) > ParentPrec
                           ? Shifted
                           : Shift,
                       Size, /*IsSigned=*/false);
    const auto CountType = typeToC(NdType::makeInt(
        E.Operands[1]->Type ? E.Operands[1]->Type->Size : 8, false));
    std::string Guarded = "((" + CountType + ")" + Right + " < " +
                          std::to_string(Size * 8u) + " ? " + Shift + " : 0)";
    // Below int, the conditional promotes its arms back to int.
    if (Size < 4)
      return Guarded;
    return typedText(E, std::move(Guarded), Size, /*IsSigned=*/false);
  }
  case NdOp::SUBBYTES: {
    if (const HighExpr *Call = typedCallResult(&E))
      return exprStr(*Call, ParentPrec);
    uint64_t ByteOff = 0;
    if (E.Operands[1]->Kind == ExprKind::Const)
      ByteOff = E.Operands[1]->ConstVal;
    // A record a call returns in several registers holds one member per
    // register, packed in order: a slice is the member it starts, which C
    // reads by name, as no record converts to an integer.  A local holding
    // the call's result is declared with the record, though the IR still
    // carries its bytes as an integer.
    TypeRef Record = E.Operands[0]->Type;
    if ((!Record || !Record->RegisterReturnRecord) &&
        (E.Operands[0]->Kind == ExprKind::Var ||
         E.Operands[0]->Kind == ExprKind::Phi)) {
      Record = declaredTypeOf(*E.Operands[0], exprStr(*E.Operands[0]));
      // A result read once prints as its call, which no declaration types:
      // the record is the call's.
      if (!Record || !Record->RegisterReturnRecord)
        if (const auto Forwarded =
                ValueForward.find(copyForwardName(varName(E.Operands[0]->Var)));
            Forwarded != ValueForward.end() && Forwarded->second &&
            Forwarded->second->Kind == ExprKind::Call &&
            Forwarded->second->Type &&
            Forwarded->second->Type->RegisterReturnRecord)
          Record = Forwarded->second->Type;
    }
    if (Record && Record->RegisterReturnRecord && E.Type) {
      uint64_t Packed = 0;
      for (size_t I = 0; I < Record->Fields.size(); ++I) {
        const TypeRef &Member = Record->Fields[I];
        if (Packed == ByteOff && E.Operands[1]->Kind == ExprKind::Const &&
            Member && E.Type->Size <= Member->Size &&
            E.Type->Kind == Member->Kind) {
          std::string Field =
              "(" + exprStr(*E.Operands[0]) + ").field_" + std::to_string(I);
          if (E.Type->Size == Member->Size &&
              E.Type->IsSigned == Member->IsSigned)
            return Field;
          return typedText(E, "(" + typeToC(E.Type) + ")" + Field, E.Type->Size,
                           E.Type->IsSigned);
        }
        Packed += Member ? Member->Size : 0;
      }
      throw std::runtime_error(
          "HighC cannot read a slice across register return members");
    }
    if (E.Operands[1]->Kind == ExprKind::Const && E.Type &&
        E.Type->Kind == NdTypeKind::Int && E.Type->Size && E.Type->Size <= 8 &&
        ByteOff < 8) {
      const uint64_t Mask = E.Type->Size == 8
                                ? UINT64_MAX
                                : (uint64_t{1} << (E.Type->Size * 8)) - 1;
      auto Source =
          projectHighIntegerBits(E.Operands[0], Mask << (ByteOff * 8));
      if (Source != E.Operands[0]) {
        HighExpr Projected = E;
        Projected.Operands[0] = std::move(Source);
        return renderBinOp(Projected, ParentPrec);
      }
    }
    std::string Ty = typeToC(E.Type);
    if (ByteOff == 0 && E.Type && E.Type->Kind == NdTypeKind::Int &&
        !E.Type->IsEnum && E.Operands[0]->Type &&
        E.Operands[0]->Type->Kind == NdTypeKind::Int &&
        E.Type->Size <= E.Operands[0]->Type->Size)
      return typedText(E, integerView(*E.Operands[0], E.Type, ParentPrec),
                       E.Type->Size, E.Type->IsSigned);
    if (ByteOff == 0)
      return "(" + Ty + ")" + exprStr(*E.Operands[0], 99);
    // A slice at or past the operand's last byte reads the zeros it extends
    // with: a literal keeps its C width, as `(uint32_t)0` stands for a
    // 16-byte vector of zeros, and shifting by that width or more is
    // undefined in C.
    if (E.Operands[0]->Type && E.Operands[0]->Type->Kind == NdTypeKind::Int &&
        E.Operands[0]->Type->Size && ByteOff >= E.Operands[0]->Type->Size &&
        E.Type && E.Type->Kind == NdTypeKind::Int)
      return "(" + Ty + ")0";
    // Literals retain their C spelling width, which can be much narrower than
    // their IR carrier. Shift the unsigned source bits at their declared width.
    const unsigned Prefix = ByteOff < 8 && E.Type &&
                                    E.Type->Kind == NdTypeKind::Int &&
                                    E.Type->Size <= 8
                                ? unsigned(ByteOff + E.Type->Size)
                                : 0;
    std::string Src = integerReadText(*E.Operands[0], Prefix, 99);
    if (E.Operands[0]->Type && E.Operands[0]->Type->Kind == NdTypeKind::Int)
      Src = "(" + typeToC(NdType::makeInt(E.Operands[0]->Type->Size, false)) +
            ")" + Src;
    return "(" + Ty + ")(" + Src + " >> " + std::to_string(ByteOff * 8) + ")";
  }
  case NdOp::CONCAT: {
    // V's upper bytes above a new low part, `(V >> 8k) : lo` with lo k bytes
    // wide, keep V and replace its low bytes: `(V & ~mask) | lo`, with no
    // odd-width carrier for the upper part.
    const HighExpr &HiE = *E.Operands[0];
    const HighExpr &LoE = *E.Operands[1];
    // A constant the code holds as an address prints as the object it
    // names, never as its number: `{a, b}` stored as one 64-bit pair.
    auto Number = [&](const HighExpr &C) {
      return C.Kind == ExprKind::Const &&
             (isPlainNumber(C) ||
              (C.ConstProvenance == ConstantAddressProvenance::Unknown &&
               !notesImageObject(C.ConstVal)));
    };
    // The low part zero-extended to the carrier: a constant is its value, and
    // a value already printed at its width converts once.
    auto ZeroExtendedLow = [&](const TypeRef &Carrier) -> std::string {
      const uint16_t LoSize = LoE.Type->Size;
      if (Number(LoE))
        return constStr(LoSize >= 8 ? LoE.ConstVal
                                    : LoE.ConstVal &
                                          ((uint64_t{1} << (8 * LoSize)) - 1),
                        Carrier);
      return "(" + typeToC(Carrier) + ")" +
             integerView(LoE, NdType::makeInt(LoSize, false), 99);
    };
    if (HiE.Kind == ExprKind::BinOp && HiE.Op == NdOp::SUBBYTES &&
        HiE.Operands.size() == 2 && HiE.Operands[1]->Kind == ExprKind::Const &&
        !typedCallResult(&HiE) && E.Type && E.Type->Size <= 8 && LoE.Type &&
        LoE.Type->Size < E.Type->Size &&
        HiE.Operands[1]->ConstVal == LoE.Type->Size && HiE.Operands[0]->Type &&
        HiE.Operands[0]->Type->Kind == NdTypeKind::Int &&
        HiE.Operands[0]->Type->Size >= E.Type->Size) {
      const TypeRef Carrier = NdType::makeInt(E.Type->Size, false);
      const uint64_t Width = E.Type->Size == 8
                                 ? ~uint64_t{0}
                                 : (uint64_t{1} << (8 * E.Type->Size)) - 1;
      const uint64_t Low = (uint64_t{1} << (8 * LoE.Type->Size)) - 1;
      std::string Text = integerView(*HiE.Operands[0], Carrier, 99) + " & " +
                         constStr(Width & ~Low, Carrier);
      // Clearing the low bytes is the whole merge when they become zero.
      if (!(LoE.Kind == ExprKind::Const && (LoE.ConstVal & Low) == 0))
        Text += " | " + ZeroExtendedLow(Carrier);
      return "(" + Text + ")";
    }
    // A constant upper part already fits its width: shift it in the carrier.
    if (Number(HiE) && HiE.Type && E.Type && E.Type->Size <= 8 && LoE.Type &&
        LoE.Type->Size < E.Type->Size) {
      const uint64_t HiMask = (uint64_t{1} << (8 * HiE.Type->Size)) - 1;
      const TypeRef Carrier = NdType::makeInt(E.Type->Size, false);
      const std::string Ty = typeToC(Carrier);
      return "((" + Ty + ")" + constStr(HiE.ConstVal & HiMask, Carrier) +
             " << " + std::to_string(LoE.Type->Size * 8) + " | " +
             ZeroExtendedLow(Carrier) + ")";
    }
    if (Number(LoE) && E.Type && (E.Type->Size == 4 || E.Type->Size == 8) &&
        HiE.Type && HiE.Type->Kind == NdTypeKind::Int && LoE.Type &&
        LoE.Type->Kind == NdTypeKind::Int && HiE.Type->Size && LoE.Type->Size &&
        HiE.Type->Size + LoE.Type->Size == E.Type->Size) {
      // The unsigned result-width shift already discards bits beyond the
      // high slice. Keep the known low literal visible and evaluate the
      // (possibly checked) upper operand once.
      const auto Carrier = NdType::makeInt(E.Type->Size, false);
      return "(" + ZeroExtendedLow(Carrier) + " | ((" + typeToC(Carrier) +
             ")(" + exprStr(HiE) + ") << " +
             std::to_string(8 * LoE.Type->Size) + "))";
    }
    std::string Hi = exprStr(*E.Operands[0], 99);
    std::string Lo = exprStr(*E.Operands[1], 99);
    // Concatenation shifts bit patterns, including a high half whose sign bit
    // is set. Use an unsigned result-width carrier before the left shift.
    std::string Ty = typeToC(NdType::makeInt(E.Type ? E.Type->Size : 8, false));
    int LoBits = E.Operands[1]->Type ? E.Operands[1]->Type->Size * 8 : 32;
    auto unsignedOperandType = [](const ExprPtr &Operand) {
      uint16_t Size = Operand->Type ? Operand->Type->Size : 4;
      return typeToC(NdType::makeInt(Size, false));
    };
    std::string HiTy = unsignedOperandType(E.Operands[0]);
    std::string LoTy = unsignedOperandType(E.Operands[1]);
    return "((" + Ty + ")((" + HiTy + ")(" + Hi + ")) << " +
           std::to_string(LoBits) + " | (" + Ty + ")((" + LoTy + ")(" + Lo +
           ")))";
  }
  case NdOp::INT_CARRY: {
    // The carry out of the unsigned sum at the operand width.  Each operand
    // prints once: a chain of carries would otherwise double at every link.
    const uint16_t Size = E.Operands[0]->Type ? E.Operands[0]->Type->Size : 8;
    const auto OperandType = typeToC(NdType::makeInt(Size, false));
    return "__builtin_add_overflow((" + OperandType + ")(" +
           exprStr(*E.Operands[0]) + "), (" + OperandType + ")(" +
           exprStr(*E.Operands[1]) + "), &(" + OperandType + "){0})";
  }
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR: {
    // Overflow uses the signed interpretation of both inputs at machine width.
    // Convert before the overflow builtin widens its operands.
    const auto SignedType = NdType::makeInt(E.Operands[0]->Type->Size, true);
    return std::string(E.Op == NdOp::INT_SOVF ? "__builtin_add_overflow("
                                              : "__builtin_sub_overflow(") +
           integerView(*E.Operands[0], SignedType, 0) + ", " +
           integerView(*E.Operands[1], SignedType, 0) + ", &(" +
           typeToC(SignedType) + "){0})";
  }
  default:
    break;
  }

  const char *OpSym = nullptr;
  bool NeedsUnsignedCast = false;
  bool NeedsSignedCast = false;
  switch (E.Op) {
  case NdOp::INT_ADD:
    OpSym = " + ";
    break;
  case NdOp::INT_SUB:
    OpSym = " - ";
    break;
  case NdOp::INT_MULT:
    OpSym = " * ";
    break;
  case NdOp::INT_DIV:
    OpSym = " / ";
    NeedsUnsignedCast = true;
    break;
  case NdOp::INT_SDIV:
    NeedsSignedCast = true;
    OpSym = " / ";
    break;
  case NdOp::INT_REM:
    OpSym = " % ";
    NeedsUnsignedCast = true;
    break;
  case NdOp::INT_SREM:
    NeedsSignedCast = true;
    OpSym = " % ";
    break;
  case NdOp::INT_AND:
    OpSym = " & ";
    break;
  case NdOp::INT_OR:
    OpSym = " | ";
    break;
  case NdOp::INT_XOR:
    OpSym = " ^ ";
    break;
  case NdOp::INT_LEFT:
    OpSym = " << ";
    NeedsUnsignedCast = true;
    break;
  case NdOp::INT_RIGHT:
    OpSym = " >> ";
    NeedsUnsignedCast = true;
    break;
  case NdOp::INT_ASHR:
    OpSym = " >> ";
    break;
  case NdOp::INT_EQUAL:
    OpSym = " == ";
    break;
  case NdOp::INT_NOTEQUAL:
    OpSym = " != ";
    break;
  case NdOp::INT_LESS:
    OpSym = " < ";
    NeedsUnsignedCast = true;
    break;
  case NdOp::INT_LESSEQUAL:
    OpSym = " <= ";
    NeedsUnsignedCast = true;
    break;
  case NdOp::INT_SLESS:
    NeedsSignedCast = true;
    OpSym = " < ";
    break;
  case NdOp::INT_SLESSEQUAL:
    NeedsSignedCast = true;
    OpSym = " <= ";
    break;
  case NdOp::FLOAT_ADD:
    OpSym = " + ";
    break;
  case NdOp::FLOAT_SUB:
    OpSym = " - ";
    break;
  case NdOp::FLOAT_MULT:
    OpSym = " * ";
    break;
  case NdOp::FLOAT_DIV:
    OpSym = " / ";
    break;
  case NdOp::FLOAT_EQUAL:
    OpSym = " == ";
    break;
  case NdOp::FLOAT_NOTEQUAL:
    OpSym = " != ";
    break;
  case NdOp::FLOAT_LESS:
    OpSym = " < ";
    break;
  case NdOp::FLOAT_LESSEQUAL:
    OpSym = " <= ";
    break;
  default:
    return "(__builtin_trap(), 0 " +
           failClosedComment("no recovered operator " +
                                 std::to_string(static_cast<int>(E.Op)),
                             EmittingAddr) +
           ")";
  }

  int MyPrec = getOpPrecedence(E.Op);
  // Group comparisons inside bitwise operators and conjunctions inside
  // disjunctions so the reader sees how C parses each operand.
  const bool Bitwise =
      E.Op == NdOp::INT_AND || E.Op == NdOp::INT_OR || E.Op == NdOp::INT_XOR;
  const int OperandPrec =
      Bitwise ? getOpPrecedence(NdOp::INT_LESS)
              : std::max(MyPrec, getOpPrecedence(NdOp::BOOL_AND));
  auto Operand = [&](const HighExpr &Value) {
    return Bitwise ? argumentOperand(E, Value, OperandPrec)
                   : floatOperandStr(Value, OperandPrec);
  };
  std::string LHS = Operand(*E.Operands[0]);
  std::string RHS = Operand(*E.Operands[1]);
  if (E.Op == NdOp::INT_EQUAL || E.Op == NdOp::INT_NOTEQUAL) {
    const HighExpr *A = unwrapIntegerView(E.Operands[0].get());
    const HighExpr *B = unwrapIntegerView(E.Operands[1].get());
    // Inferred record pointers still participate in machine integer
    // comparisons. Preserve a pointer/null comparison, but give a scalar
    // address the pointer's bits instead of comparing an integer to a pointer.
    const bool LeftPointer =
        isStringLiteralText(LHS) || printsPointer(*E.Operands[0], LHS);
    const bool RightPointer =
        isStringLiteralText(RHS) || printsPointer(*E.Operands[1], RHS);
    // Unrelated pointer declarations can still carry the same machine
    // address. Keep direct equality for compatible pointers and void *.
    if (LeftPointer && RightPointer) {
      auto Pointer = [&](const HighExpr &Value, llvm::StringRef Text) {
        std::string Storage;
        bool Unspelled = false;
        return argumentPointerType(Value, plainText(Text, Storage), Unspelled);
      };
      const TypeRef Left = Pointer(*E.Operands[0], LHS);
      const TypeRef Right = Pointer(*E.Operands[1], RHS);
      if (Left && Left->Kind == NdTypeKind::Ptr && Right &&
          Right->Kind == NdTypeKind::Ptr && !pointsToVoid(Left) &&
          !pointsToVoid(Right) && !sameDeclaredType(Left, Right)) {
        LHS = "(uintptr_t)" + castOperandText(LHS);
        RHS = "(uintptr_t)" + castOperandText(RHS);
      }
    }
    if (LeftPointer && !RightPointer && !isScalarZero(B))
      LHS = "(uintptr_t)(" + LHS + ")";
    if (RightPointer && !LeftPointer && !isScalarZero(A))
      RHS = "(uintptr_t)(" + RHS + ")";
    auto ApplyEnum = [&](const HighExpr *Typed, const HighExpr *Const,
                         bool ConstOnRight) {
      if (!Typed || !Const || Const->Kind != ExprKind::Const)
        return false;
      if (auto Name =
              enumeratorDisplay(enumTypeOfExpr(*Typed), Const->ConstVal)) {
        if (ConstOnRight)
          RHS = *Name;
        else
          LHS = *Name;
        return true;
      }
      return false;
    };
    bool Enumerator = false;
    if (const auto *Text = comparisonConstant(E)) {
      const bool Left = E.Operands[0]->Kind == ExprKind::Const;
      const auto &Literal = *E.Operands[Left ? 0 : 1];
      (Left ? LHS : RHS) =
          SourceRecorder && CurrentFunc
              ? SourceRecorder->expression(CurrentFunc->Entry, Literal, *Text)
              : *Text;
    } else {
      Enumerator = ApplyEnum(A, B, true) || ApplyEnum(B, A, false);
    }
    // Below int, C promotes each operand by its own signedness: a signed
    // char holding 0xC8 is -56, an unsigned one 200.  The machine compares
    // the bits, so both compare in the unsigned type of their width.
    // The width is the left operand's, as the casts below take it.
    const TypeRef &Width = E.Operands[0]->Type;
    if (!Enumerator && Width && Width->Kind == NdTypeKind::Int &&
        Width->Size < sizeof(int))
      NeedsUnsignedCast = true;
    // The same width is what a name declared wider must be read at: `cmp $1,
    // %esi` of an `int64_t arg1` says nothing about the upper half.
    if (!Enumerator && (printsWiderThanItsValue(*E.Operands[0]) ||
                        printsWiderThanItsValue(*E.Operands[1])))
      NeedsUnsignedCast = true;
  }

  if (NeedsUnsignedCast || NeedsSignedCast) {
    uint16_t CmpSize = E.Operands[0]->Type ? E.Operands[0]->Type->Size
                                           : (E.Type ? E.Type->Size : 4);
    // An inverted comparison can put a narrow immediate before its wider
    // machine operand. Preserve the common width before simplifying views.
    const bool Comparison =
        E.Op == NdOp::INT_LESS || E.Op == NdOp::INT_LESSEQUAL ||
        E.Op == NdOp::INT_SLESS || E.Op == NdOp::INT_SLESSEQUAL;
    if (Comparison && E.Operands[1]->Type)
      CmpSize = std::max(CmpSize, E.Operands[1]->Type->Size);
    auto PeelView = [&](const ExprPtr &Op) -> const HighExpr * {
      const HighExpr *Cur = Op.get();
      unsigned Depth = 0;
      while (
          Cur &&
          Depth++ <
              ::neverd::limits::backend::
                  kHighCExprBinOpHighCWriterRenderBinOpOperandsPeelViewDepthLimit) {
        const HighExpr *Inner = nullptr;
        if ((Cur->Kind == ExprKind::Cast || Cur->Kind == ExprKind::BitCast) &&
            !Cur->Operands.empty())
          Inner = Cur->Operands[0].get();
        else if (Cur->Kind == ExprKind::UnaryOp && !Cur->Operands.empty() &&
                 (Cur->Op == NdOp::INT_ZEXT || Cur->Op == NdOp::INT_SEXT))
          Inner = Cur->Operands[0].get();
        else if (Cur->Kind == ExprKind::BinOp && Cur->Op == NdOp::SUBBYTES &&
                 Cur->Operands.size() >= 2 && Cur->Operands[1] &&
                 Cur->Operands[1]->Kind == ExprKind::Const &&
                 Cur->Operands[1]->ConstVal == 0 && !Cur->Operands.empty())
          Inner = Cur->Operands[0].get();
        if (!Inner)
          break;
        // The cast below converts the peeled operand's value.  A floating
        // value's view is its bits (BitCast) or its own conversion (Cast),
        // neither of which a C integer cast of the floating text is.
        if (Inner->Type && Inner->Type->Kind == NdTypeKind::Float)
          break;
        const uint16_t InnerSize =
            Inner->Type ? Inner->Type->Size
                        : (Inner->Kind == ExprKind::Var ? Inner->Var.Size : 0);
        const uint16_t CurSize = Cur->Type ? Cur->Type->Size : CmpSize;
        if (CurSize && CurSize != CmpSize)
          break;
        if (InnerSize && InnerSize < CmpSize)
          break;
        Cur = Inner;
      }
      return Cur ? Cur : Op.get();
    };
    auto UTy = typeToC(NdType::makeInt(CmpSize ? CmpSize : 4, NeedsSignedCast));
    const HighExpr *L = PeelView(E.Operands[0]);
    const HighExpr *R = PeelView(E.Operands[1]);
    auto DisplayInt = [&](auto &&Self, const HighExpr *Op,
                          unsigned Depth) -> TypeRef {
      if (!Op ||
          Depth >
              ::neverd::limits::backend::
                  kHighCExprBinOpHighCWriterRenderBinOpOperandsDisplayIntDepthLimit)
        return {};
      if ((Op->Kind == ExprKind::Cast || Op->Kind == ExprKind::BitCast ||
           (Op->Kind == ExprKind::UnaryOp &&
            (Op->Op == NdOp::INT_ZEXT || Op->Op == NdOp::INT_SEXT)) ||
           (Op->Kind == ExprKind::BinOp && Op->Op == NdOp::SUBBYTES)) &&
          !Op->Operands.empty() && Op->Operands[0])
        return Self(Self, Op->Operands[0].get(), Depth + 1);
      if (Op->Kind == ExprKind::Load && !Op->Operands.empty() &&
          Op->Operands[0])
        if (TypeRef Ty = typedMemberType(*Op->Operands[0]);
            Ty && (Ty->Kind == NdTypeKind::Int || Ty->IsEnum))
          return Ty;
      if (Op->Kind == ExprKind::Var || Op->Kind == ExprKind::Phi) {
        const std::string Raw = varName(Op->Var);
        const std::string Name = copyForwardName(Raw);
        if (auto It = FieldForwardTypes.find(Raw);
            It != FieldForwardTypes.end() && It->second &&
            (It->second->Kind == NdTypeKind::Int || It->second->IsEnum))
          return It->second;
        if (Name != Raw)
          if (auto It = FieldForwardTypes.find(Name);
              It != FieldForwardTypes.end() && It->second &&
              (It->second->Kind == NdTypeKind::Int || It->second->IsEnum))
            return It->second;
        if (auto Fwd = ValueForward.find(Raw);
            Fwd != ValueForward.end() && Fwd->second && Fwd->second != Op)
          return Self(Self, peelIntegerViewOps(Fwd->second), Depth + 1);
        if (auto Fwd = ValueForward.find(Name);
            Fwd != ValueForward.end() && Fwd->second && Fwd->second != Op)
          return Self(Self, peelIntegerViewOps(Fwd->second), Depth + 1);
        if (TypeRef DbgTy = debugParamType(Op->Var);
            DbgTy && (DbgTy->Kind == NdTypeKind::Int || DbgTy->IsEnum))
          return DbgTy;
        if (Dbg && CurrentFunc) {
          if (const auto &FS = resolvedFunction(*CurrentFunc); FS) {
            const std::string Printed = copyForwardName(Raw);
            for (const auto &[PName, PTy] : FS->Params) {
              if (PName == Printed && PTy &&
                  (PTy->Kind == NdTypeKind::Int || PTy->IsEnum)) {
                Dbg->completeType(PTy);
                return PTy;
              }
            }
          }
        }
        if (TypeRef Decl = declaredParamType(Op->Var);
            Decl && (Decl->Kind == NdTypeKind::Int || Decl->IsEnum))
          return Decl;
        if (Op->Type && Op->Type->IsEnum)
          return Op->Type;
      }
      return {};
    };
    auto CastOp = [&](const HighExpr *Op, const std::string &OperandText) {
      // Machine comparisons zero-extend narrower operands before applying
      // their signedness, matching the MedLLVM interpretation.
      const uint16_t OpSize =
          Op->Type ? Op->Type->Size
                   : (Op->Kind == ExprKind::Var ? Op->Var.Size : 0);
      // A word can print as a pointer local or record member. Order its
      // address bits even for unrelated pointers, taking the machine width
      // before applying the comparison's signedness.
      const bool Address =
          Comparison &&
          (Op->Kind == ExprKind::Var || Op->Kind == ExprKind::Phi ||
           Op->Kind == ExprKind::Load) &&
          printsPointer(*Op, OperandText);
      const bool Widen = Comparison && OpSize && OpSize < CmpSize;
      if (Address || Widen) {
        std::string Bits = Address
                               ? "(uintptr_t)" + castOperandText(OperandText)
                               : exprStr(*Op, 99);
        if (Widen)
          Bits = "(" + typeToC(NdType::makeInt(OpSize, false)) + ")" + Bits;
        return "(" + UTy + ")" + Bits;
      }
      if (isScalarZero(Op))
        return std::string("0");
      // A signed division's literal reads as the number its word holds, as
      // source spells it: `x / -7`, not a cast of 0xFFFFFFF9.
      if ((E.Op == NdOp::INT_SDIV || E.Op == NdOp::INT_SREM) &&
          Op->Kind == ExprKind::Const && Op->Operands.empty() &&
          Op->ConstProvenance == ConstantAddressProvenance::Scalar && CmpSize &&
          CmpSize <= 8) {
        const int64_t Value =
            CmpSize == 8 ? static_cast<int64_t>(Op->ConstVal)
                         : llvm::SignExtend64(Op->ConstVal, 8u * CmpSize);
        if (Value > std::numeric_limits<int32_t>::min() &&
            Value <= std::numeric_limits<int32_t>::max())
          return constStr(static_cast<uint64_t>(Value),
                          NdType::makeInt(CmpSize, true));
      }
      // A constant of the narrow width an equality compares in reads as the
      // int it is promoted to.
      if (Op->Kind == ExprKind::Const &&
          (E.Op == NdOp::INT_EQUAL || E.Op == NdOp::INT_NOTEQUAL) &&
          CmpSize < sizeof(int))
        return constStr(Op->ConstVal & ((uint64_t{1} << (8 * CmpSize)) - 1),
                        NdType::makeInt(CmpSize, false));
      // What the text certainly prints as decides over the IR's type: a
      // declared local or parameter can read in the other signedness, and
      // arithmetic printed in a variable's place reads as C converts it.
      if (Op->Kind == ExprKind::Var || Op->Kind == ExprKind::Phi ||
          (Comparison && Op->Kind == ExprKind::Call &&
           Op->IntrinsicId == Intrinsic::None)) {
        std::string Text = exprStr(*Op, 99);
        auto Printed = printedIntegerType(*Op);
        // A call can print with a different signedness from its IR use.
        // Consult its C declaration, including when forwarded through a
        // variable. An unknown call's signed fallback cannot establish
        // unsigned ordering, even against a negative literal.
        if (!Printed && Comparison) {
          const auto *Call = forwardedExpr(Op);
          if (Call && Call->Kind == ExprKind::Call &&
              Call->IntrinsicId == Intrinsic::None) {
            const auto Ret = Call->SourceCallHint ? callResultType(*Call)
                                                  : knownCallReturnType(*Call);
            if (Ret && Ret->Kind == NdTypeKind::Int)
              Printed.emplace(Ret->Size, Ret->IsSigned);
            else if (!Ret && NeedsUnsignedCast)
              return "(" + UTy + ")" + Text;
          }
        }
        if (Printed)
          return Printed->first == CmpSize && Printed->second == NeedsSignedCast
                     ? Text
                     : "(" + UTy + ")" + Text;
        if (UntypedArithmeticTexts.count(Op))
          return "(" + UTy + ")" + Text;
      }
      // So does an operation's text: a shift happens in an unsigned carrier
      // whatever its type says, and `x << 24 < y << 24` compares unsigned.
      if (Op->Kind != ExprKind::Call && !typedCallResult(Op)) {
        std::string Text = exprStr(*Op, 99);
        if (const auto Printed = printedIntegerType(*Op))
          return Printed->first == CmpSize && Printed->second == NeedsSignedCast
                     ? Text
                     : "(" + UTy + ")" + Text;
        // Arithmetic of no known printed type compares as C converts its
        // operands, not as its IR type says, like a forwarded variable's.
        // An address read as a number is unsigned.
        if (printsIntegerArithmetic(*Op) ||
            (NeedsSignedCast && AddressNumberTexts.count(Op)))
          return "(" + UTy + ")" + Text;
      }
      if (Op->Type && Op->Type->Kind == NdTypeKind::Int &&
          Op->Type->Size == CmpSize && Op->Type->IsSigned == NeedsSignedCast)
        return exprStr(*Op, 99);
      if (const HighExpr *Call = typedCallResult(Op)) {
        TypeRef Ret = knownCallReturnType(*Call);
        if (!Ret)
          Ret = Call->Type;
        if (Ret && Ret->Kind == NdTypeKind::Int && Ret->Size == CmpSize &&
            Ret->IsSigned == NeedsSignedCast)
          return exprStr(*Call, 99);
      }
      if (TypeRef Ty = DisplayInt(DisplayInt, Op, 0);
          Ty && ((Ty->Kind == NdTypeKind::Int && Ty->Size == CmpSize &&
                  Ty->IsSigned == NeedsSignedCast) ||
                 (Ty->IsEnum && Ty->IsSigned == NeedsSignedCast &&
                  Ty->Size == CmpSize)))
        return exprStr(*Op, 99);
      // Text that prints as the compared type already, such as a pointer read
      // as `(uintptr_t)p`, compares as it is.
      std::string Text = exprStr(*Op, 99);
      if (const auto Printed = printedIntegerType(*Op);
          Printed && Printed->first == CmpSize &&
          Printed->second == NeedsSignedCast)
        return Text;
      return "(" + UTy + ")" + Text;
    };
    LHS = CastOp(L, LHS);
    RHS = CastOp(R, RHS);
  }

  // Keep the signedness, width and source markers produced by CastOp when a
  // pair of comparisons becomes one. A two-arm guard uses its opposite arm.
  if (Fold == FoldedRelation::GreaterEqual)
    OpSym = " >= ";
  else if (Fold == FoldedRelation::SwappedGreater) {
    std::swap(LHS, RHS);
    OpSym = " > ";
  } else {
    // A constant compares from the right, as a reader expects: `x >= 0` for
    // `0 <= x`.  Both operands are evaluated either way.
    const llvm::StringRef Sym(OpSym);
    const bool Ordering =
        Sym == " < " || Sym == " <= " || Sym == " == " || Sym == " != ";
    if (Ordering) {
      const HighExpr *Left = unwrapIntegerView(E.Operands[0].get());
      if (Left && Left->Kind == ExprKind::Const) {
        const HighExpr *Right = unwrapIntegerView(E.Operands[1].get());
        if (Right && Right->Kind != ExprKind::Const) {
          std::swap(LHS, RHS);
          OpSym = Sym == " < " ? " > " : Sym == " <= " ? " >= " : OpSym;
        }
      }
    }
  }
  std::string Result = LHS + OpSym + RHS;
  if (MyPrec > 0 && MyPrec <= ParentPrec)
    Result = "(" + Result + ")";
  // C converts the operands of arithmetic to a common type, so when both
  // operands' printed types are known, so is this text's.  An unsuffixed
  // literal has the type C gives it: `0xC0000000` is an unsigned int.
  if (E.Op == NdOp::INT_ADD || E.Op == NdOp::INT_SUB ||
      E.Op == NdOp::INT_MULT || E.Op == NdOp::INT_AND || E.Op == NdOp::INT_OR ||
      E.Op == NdOp::INT_XOR) {
    const auto OperandType =
        [&](const HighExpr &Operand,
            llvm::StringRef Text) -> std::optional<std::pair<uint16_t, bool>> {
      if (const auto Printed = printedIntegerType(Operand))
        return Printed;
      if (Operand.Kind == ExprKind::Const)
        return literalType(Text);
      return std::nullopt;
    };
    const auto Left = OperandType(*E.Operands[0], LHS);
    const auto Right = OperandType(*E.Operands[1], RHS);
    if (Left && Right) {
      const auto [Bytes, Signed] = commonArithmeticType(*Left, *Right);
      return typedText(E, std::move(Result), Bytes, Signed);
    }
    // One operand printed wider than the operation widens the text whatever
    // the other prints as: `(uint32_t)a | slot` over a `uint64_t slot`.
    if (const auto &Known = Left ? Left : Right;
        Known && Known->first > sizeof(int) && E.Type &&
        E.Type->Kind == NdTypeKind::Int && Known->first > E.Type->Size)
      return typedText(E, std::move(Result), Known->first, Known->second);
  }
  return Result;
}

} // namespace neverd
