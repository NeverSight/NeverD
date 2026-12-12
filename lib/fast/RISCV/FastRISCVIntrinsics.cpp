//===- FastRISCVIntrinsics.cpp - RISC-V intrinsics as operations ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The RISC-V lifter writes each scalar floating instruction as an intrinsic
/// that carries the instruction's form and rounding field, with operands of
/// one format already taken out of their registers' NaN boxes. Where C's
/// operation means the same, the instruction is read as it:
///
/// - Arithmetic and conversions that may round, where the field rounds as
///   the program's mode is set (dyn) or to the nearest, ties to even (rne):
///   C rounds in the mode of its environment, to the nearest unless the
///   program sets another.
/// - Conversions exact in any mode, whatever the field says, as of an
///   integer a floating value was converted to.
/// - Conversions to an integer that round toward zero, as C's do, or that
///   round to an integral value first in a fixed way: down, up, to the
///   nearest away from zero or to the nearest even.
/// - Comparisons: an equality that is quiet, as C's ==, and orderings that
///   signal on a NaN, as C's < and <=.
///
/// The minimum, the maximum and the class of a value, and conversions that
/// round in another fixed way or in the program's mode to an integer, have
/// no such operation and stay intrinsics. So does every floating
/// instruction of a function that reads or sets the floating environment
/// itself: it sees what its floating instructions did to the flags, in
/// their order.
///
//===----------------------------------------------------------------------===//

#include "../FastOperation.h"
#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/RISCV/RISCVFloating.h"

#include "llvm/Support/MathExtras.h"

#include <cmath>
#include <optional>

using namespace neverd;
using namespace neverd::fast;
using namespace neverd::riscv;

namespace {

/// The rounding field's modes (FPRoundingNames).
enum RoundingField : unsigned {
  ToNearestEven = 0,
  TowardZero = 1,
  Down = 2,
  Up = 3,
  ToNearestAway = 4,
  ProgramMode = 7
};

/// The field rounds as C's operations do.
bool roundsAsC(unsigned Field) {
  return Field == ToNearestEven || Field == ProgramMode;
}

bool signedInteger(FPValue V) { return V == FPValue::W || V == FPValue::L; }

} // namespace

uint8_t
neverd::fast::touchesRISCVFloatingEnvironment(llvm::ArrayRef<WalkOp> Ops) {
  return llvm::any_of(Ops, [](const WalkOp &Op) {
    return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
           Op.Inputs[0].isConst() &&
           static_cast<Intrinsic>(Op.Inputs[0].Offset) ==
               Intrinsic::RISCVFPControl;
  });
}

namespace {

/// The reader, for registers of \p XLen bytes: the width of the forms'
/// integers that the machine's registers hold.
IntrinsicMeaning readFloating(ValueGraph &Values, const IntrinsicUse &Use,
                              unsigned XLen) {
  IntrinsicMeaning Meaning;
  if (static_cast<Intrinsic>(Use.Which) != Intrinsic::RISCVFloating ||
      Use.FloatingTouched || Use.Operands.empty())
    return Meaning;
  const std::optional<uint64_t> Selector = Values.asConstant(Use.Operands[0]);
  if (!Selector)
    return Meaning;
  const FPForm *Form = floatingForm(*Selector, XLen);
  if (!Form || Use.Operands.size() != Form->arity() + 1)
    return Meaning;
  // Every operand as wide as the form has it, and the output too.
  for (unsigned I = 0; I < Form->arity(); ++I)
    if (Values.node(Use.Operands[I + 1]).Size != fpBytes(Form->Inputs[I], XLen))
      return Meaning;
  const unsigned Bytes = fpBytes(Form->Result, XLen);
  if (Use.OutputBytes != Bytes)
    return Meaning;
  const unsigned Field = static_cast<unsigned>(*Selector & 7);
  const Value A = Use.Operands[1];
  const Value B = Form->arity() > 1 ? Use.Operands[2] : NoValue;
  const Value C = Form->arity() > 2 ? Use.Operands[3] : NoValue;
  const auto Is = [&](Value V) {
    Meaning.Kind = IntrinsicMeaning::IsValue;
    Meaning.V = V;
    return Meaning;
  };
  const auto Negated = [&](Value V) {
    return Values.operation(NdOp::FLOAT_NEG, Values.node(V).Size, V);
  };
  const auto Compared = [&](NdOp Opcode) {
    return Is(Values.operation(NdOp::INT_ZEXT, Bytes,
                               Values.operation(Opcode, 1, A, B)));
  };
  switch (Form->Operation) {
  case FPOperation::Add:
  case FPOperation::Sub:
  case FPOperation::Mul:
  case FPOperation::Div: {
    if (!roundsAsC(Field))
      return Meaning;
    const NdOp Opcode = Form->Operation == FPOperation::Add   ? NdOp::FLOAT_ADD
                        : Form->Operation == FPOperation::Sub ? NdOp::FLOAT_SUB
                        : Form->Operation == FPOperation::Mul ? NdOp::FLOAT_MULT
                                                              : NdOp::FLOAT_DIV;
    return Is(Values.operation(Opcode, Bytes, A, B));
  }
  case FPOperation::Sqrt:
    if (!roundsAsC(Field))
      return Meaning;
    return Is(Values.operation(NdOp::FLOAT_SQRT, Bytes, A));
  // The fused forms, rounded once: a*b+c, a*b-c, -(a*b)+c and -(a*b)-c.
  // Negating an operand is exact, and so is -(a*b) as (-a)*b.
  case FPOperation::MAdd:
  case FPOperation::MSub:
  case FPOperation::NMSub:
  case FPOperation::NMAdd: {
    if (!roundsAsC(Field))
      return Meaning;
    const bool NegateProduct = Form->Operation == FPOperation::NMSub ||
                               Form->Operation == FPOperation::NMAdd;
    const bool NegateAddend = Form->Operation == FPOperation::MSub ||
                              Form->Operation == FPOperation::NMAdd;
    return Is(Values.operation(NdOp::FLOAT_FMA, Bytes,
                               NegateProduct ? Negated(A) : A, B,
                               NegateAddend ? Negated(C) : C));
  }
  case FPOperation::Eq:
    return Compared(NdOp::FLOAT_EQUAL);
  case FPOperation::Lt:
    return Compared(NdOp::FLOAT_LESS);
  case FPOperation::Le:
    return Compared(NdOp::FLOAT_LESSEQUAL);
  case FPOperation::ToW:
  case FPOperation::ToWU:
  case FPOperation::ToL:
  case FPOperation::ToLU: {
    // The value rounded to an integral one as the field says, then made
    // the integer toward zero, which no longer rounds it.
    Value Integral = A;
    const unsigned Format = Values.node(A).Size;
    switch (Field) {
    case TowardZero:
      break;
    case Down:
      Integral = Values.operation(NdOp::FLOAT_FLOOR, Format, A);
      break;
    case Up:
      Integral = Values.operation(NdOp::FLOAT_CEIL, Format, A);
      break;
    case ToNearestAway:
      Integral = Values.operation(NdOp::FLOAT_ROUND, Format, A);
      break;
    case ToNearestEven:
      Integral = Values.operation(NdOp::FLOAT_ROUNDEVEN, Format, A);
      break;
    default:
      return Meaning;
    }
    // LowIR's conversion saturates and gives zero for a NaN; RISC-V gives
    // the greatest integer the type holds for a NaN, which a test on the
    // way here may rule out.
    const bool Signed = signedInteger(Form->Result);
    const Value Converted = Values.operation(Signed ? NdOp::FLOAT_FLOAT2INT
                                                    : NdOp::FLOAT_FLOAT2UINT,
                                             Bytes, Integral);
    double Below = 0;
    if (Use.Number && Use.Number(Use.FactsContext, A, Below))
      return Is(Converted);
    const uint64_t Greatest =
        llvm::maskTrailingOnes<uint64_t>(8 * Bytes - (Signed ? 1 : 0));
    return Is(Values.operation(NdOp::SELECT, Bytes,
                               Values.operation(NdOp::FLOAT_ISNAN, 1, A),
                               Values.constant(Greatest, Bytes), Converted));
  }
  case FPOperation::FromW:
  case FPOperation::FromWU:
  case FPOperation::FromL:
  case FPOperation::FromLU: {
    // A double holds every integer of four bytes. Compilers round a value
    // to an integral one and back where a test on the way has bounded it:
    // a format holds every integer no larger than two to the power of its
    // precision, and an integral value of a format no wider than its own,
    // which converting to the integer keeps where the integer's range holds
    // it. A NaN, or a value beyond the integer's range, converts to an
    // integer the format need not hold. The integer may come from the only
    // block before this one, converted ahead of the test, its NaN case one
    // the test rules out here.
    const ValueNode *Converted =
        &Values.node(Use.Carried ? Use.Carried(Use.FactsContext, A) : A);
    if (double Below = 0;
        Converted->Kind == ValueKind::Operation &&
        Converted->Opcode == NdOp::SELECT && Use.Number &&
        Values.node(Converted->A).Kind == ValueKind::Operation &&
        Values.node(Converted->A).Opcode == NdOp::FLOAT_ISNAN &&
        Use.Number(Use.FactsContext, Values.node(Converted->A).A, Below))
      Converted = &Values.node(Converted->C);
    const ValueNode &Integer = *Converted;
    const bool SignedInteger = signedInteger(Form->Inputs[0]);
    const unsigned IntegerBits = 8 * fpBytes(Form->Inputs[0], XLen);
    const auto Bounded = [&](Value Number) {
      const ValueNode &Rounded = Values.node(Number);
      if (Rounded.Kind == ValueKind::Operation &&
          (Rounded.Opcode == NdOp::FLOAT_FLOOR ||
           Rounded.Opcode == NdOp::FLOAT_CEIL ||
           Rounded.Opcode == NdOp::FLOAT_ROUND ||
           Rounded.Opcode == NdOp::FLOAT_ROUNDEVEN))
        Number = Rounded.A;
      double Bound = 0;
      if (!Use.Number || !Use.Number(Use.FactsContext, Number, Bound) ||
          Bound == 0)
        return false;
      if (Bound <= (Form->Result == FPValue::D ? 0x1p53 : 0x1p24))
        return true;
      return Values.node(Number).Size <= Bytes &&
             Bound <= std::ldexp(1.0, IntegerBits - (SignedInteger ? 1 : 0));
    };
    const bool FromFloat =
        Integer.Kind == ValueKind::Operation &&
        (Integer.Opcode == NdOp::FLOAT_FLOAT2INT ||
         Integer.Opcode == NdOp::FLOAT_FLOAT2UINT) &&
        (Integer.Opcode == NdOp::FLOAT_FLOAT2INT) == SignedInteger &&
        Bounded(Integer.A);
    const bool Exact = FromFloat || (Form->Result == FPValue::D &&
                                     fpBytes(Form->Inputs[0], XLen) == 4);
    if (!Exact && !roundsAsC(Field))
      return Meaning;
    return Is(Values.operation(signedInteger(Form->Inputs[0])
                                   ? NdOp::FLOAT_INT2FLOAT
                                   : NdOp::FLOAT_UINT2FLOAT,
                               Bytes, A));
  }
  case FPOperation::Convert:
    // A double holds every float.
    if (Form->Result != FPValue::D && !roundsAsC(Field))
      return Meaning;
    return Is(Values.operation(NdOp::FLOAT_FLOAT2FLOAT, Bytes, A));
  case FPOperation::Min:
  case FPOperation::Max:
  case FPOperation::Class:
    return Meaning;
  }
  return Meaning;
}

} // namespace

IntrinsicMeaning neverd::fast::readRISCV32Intrinsic(ValueGraph &Values,
                                                    const IntrinsicUse &Use) {
  return readFloating(Values, Use, 4);
}

IntrinsicMeaning neverd::fast::readRISCV64Intrinsic(ValueGraph &Values,
                                                    const IntrinsicUse &Use) {
  return readFloating(Values, Use, 8);
}
