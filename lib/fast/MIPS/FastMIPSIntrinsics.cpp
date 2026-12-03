//===- FastMIPSIntrinsics.cpp - MIPS intrinsics as operations ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The MIPS lifter writes each scalar floating instruction of COP1 and COP1X
/// as an intrinsic of its own, over the registers' bits. Every one of them
/// rounds as FCSR's mode is set, as C's operations round in the mode of
/// their environment, so where C's operation means the same the instruction
/// is read as it:
///
/// - Arithmetic and the square root.
/// - Conversions between the formats and from an integer, which round in
///   the program's mode where they round at all.
/// - In code of the 2008 NaN encoding, conversions to an integer that round
///   toward zero, as C's do, or that round to an integral value first in a
///   fixed way: down, up or to the nearest even. These saturate, as LowIR's
///   conversions do outside x86, and give zero for a NaN. Legacy code gives
///   the largest integer for a NaN and for every value out of range, which
///   no LowIR conversion does, so there they stay intrinsics.
/// - The multiply-adds that do not negate: Release 6's, fused, and the
///   earlier ones, which round the product before they add.
///
/// Comparisons, which set a condition the branches read, conversions that
/// round in the program's mode to an integer or an integral value, the
/// minimum and maximum, the reciprocal approximations and the paired-single
/// forms have no such operation and stay intrinsics. So do the absolute
/// value, negation and the multiply-adds that negate before Release 6:
/// there they are arithmetic unless FCSR's ABS2008 is set, and signal on a
/// NaN, which C's sign operations never do; the lifter writes Release 6's
/// as the bit operations they are. And so does every floating instruction
/// of a function that reads or sets FCSR itself, but for the condition
/// codes alone: it sees what its floating instructions did to the flags,
/// in their order.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalarFPOperations.h"

using namespace neverd;
using namespace neverd::fast;

namespace {

/// COP1's formats, as an operation's key holds them above its function.
enum COP1Format : unsigned { Single = 16, Double = 17, Word = 20, Long = 21 };

/// COP1's functions of the operations read here.
enum COP1Function : unsigned {
  Add = 0,
  Sub = 1,
  Mul = 2,
  Div = 3,
  Sqrt = 4,
  RoundLong = 8,
  FloorWord = 15,
  MAddF = 24,
  MSubF = 25,
  ToSingle = 32,
  ToDouble = 33
};

/// COP1X's multiply-adds, as its function holds them above the format.
enum COP1XKind : unsigned { MAdd = 4, MSub = 5 };

/// FCCR, the view of FCSR that holds the condition codes and nothing else.
constexpr uint64_t ConditionCodes = 25;

} // namespace

uint8_t
neverd::fast::touchesMIPSFloatingEnvironment(llvm::ArrayRef<LowOp> Ops) {
  // A branch on a comparison reads the condition codes through FCCR, which
  // say nothing of the mode or the flags.
  return llvm::any_of(Ops, [](const LowOp &Op) {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst() ||
        !mips::isScalarFPControl(static_cast<Intrinsic>(Op.Inputs[0].Offset)))
      return false;
    return static_cast<Intrinsic>(Op.Inputs[0].Offset) !=
               Intrinsic::MIPSReadFPControl ||
           Op.NumInputs < 2 || !Op.Inputs[1].isConst() ||
           Op.Inputs[1].Offset != ConditionCodes;
  });
}

namespace {

IntrinsicMeaning readFloating(ValueGraph &Values, const IntrinsicUse &Use,
                              bool Saturates) {
  IntrinsicMeaning Meaning;
  const auto Id = static_cast<Intrinsic>(Use.Which);
  if (Use.FloatingTouched || !mips::isScalarFPArithmetic(Id))
    return Meaning;
  const mips::ScalarFPOperation &Op = mips::scalarFPOperation(Id);
  if (Op.writesCondition() || Op.isPairedSingle() ||
      Use.Operands.size() != Op.Arity || Use.OutputBytes != Op.OutputBytes)
    return Meaning;
  for (const Value Operand : Use.Operands)
    if (Values.node(Operand).Size != Op.InputBytes)
      return Meaning;
  const unsigned Bytes = Op.OutputBytes;
  // The lifter passes fs and ft in that order, after fr or fd where the
  // operation takes three.
  const Value A = Use.Operands[0];
  const Value B = Op.Arity > 1 ? Use.Operands[1] : NoValue;
  const Value C = Op.Arity > 2 ? Use.Operands[2] : NoValue;
  const auto Is = [&](Value V) {
    Meaning.Kind = IntrinsicMeaning::IsValue;
    Meaning.V = V;
    return Meaning;
  };
  if (Op.Key & 0x8000) {
    // COP1X's take fr, fs and ft: fs*ft+fr and fs*ft-fr, the product
    // rounded before the sum.
    const unsigned Kind = (Op.Key & 63) >> 3;
    if (Kind != MAdd && Kind != MSub)
      return Meaning;
    return Is(Values.operation(
        Kind == MSub ? NdOp::FLOAT_SUB : NdOp::FLOAT_ADD, Bytes,
        Values.operation(NdOp::FLOAT_MULT, Bytes, B, C), A));
  }
  const unsigned Format = Op.Key >> 6, Function = Op.Key & 63;
  // Only the conversions to a floating format read an integer: Release 6's
  // comparisons take the integer formats for functions below them.
  const bool Floating = Format == Single || Format == Double;
  if (!Floating && Function != ToSingle && Function != ToDouble)
    return Meaning;
  switch (Function) {
  case Add:
    return Is(Values.operation(NdOp::FLOAT_ADD, Bytes, A, B));
  case Sub:
    return Is(Values.operation(NdOp::FLOAT_SUB, Bytes, A, B));
  case Mul:
    return Is(Values.operation(NdOp::FLOAT_MULT, Bytes, A, B));
  case Div:
    return Is(Values.operation(NdOp::FLOAT_DIV, Bytes, A, B));
  case Sqrt:
    return Is(Values.operation(NdOp::FLOAT_SQRT, Bytes, A));
  case MAddF:
  case MSubF:
    // Release 6's take fd, fs and ft, fused: fd+fs*ft and fd-fs*ft.
    // Negating an operand is exact.
    return Is(Values.operation(
        NdOp::FLOAT_FMA, Bytes,
        Function == MSubF ? Values.operation(NdOp::FLOAT_NEG, Bytes, B) : B, C,
        A));
  case ToSingle:
  case ToDouble:
    if (Floating)
      return Is(Values.operation(NdOp::FLOAT_FLOAT2FLOAT, Bytes, A));
    if (Format == Word || Format == Long)
      return Is(Values.operation(NdOp::FLOAT_INT2FLOAT, Bytes, A));
    return Meaning;
  default:
    break;
  }
  if (!Saturates || Function < RoundLong || Function > FloorWord)
    return Meaning;
  // ROUND, TRUNC, CEIL and FLOOR to a long or a word: the value made
  // integral in the instruction's own way, then the integer toward zero,
  // which no longer rounds it.
  Value Integral = A;
  switch (Function & 3) {
  case 0:
    Integral = Values.operation(NdOp::FLOAT_ROUNDEVEN, Op.InputBytes, A);
    break;
  case 2:
    Integral = Values.operation(NdOp::FLOAT_CEIL, Op.InputBytes, A);
    break;
  case 3:
    Integral = Values.operation(NdOp::FLOAT_FLOOR, Op.InputBytes, A);
    break;
  default:
    break;
  }
  return Is(Values.operation(NdOp::FLOAT_FLOAT2INT, Bytes, Integral));
}

} // namespace

IntrinsicMeaning neverd::fast::readMIPSIntrinsic(ValueGraph &Values,
                                                 const IntrinsicUse &Use) {
  return readFloating(Values, Use, /*Saturates=*/false);
}

IntrinsicMeaning
neverd::fast::readMIPSIntrinsicNaN2008(ValueGraph &Values,
                                       const IntrinsicUse &Use) {
  return readFloating(Values, Use, /*Saturates=*/true);
}
