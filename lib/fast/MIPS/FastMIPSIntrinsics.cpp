//===- FastMIPSIntrinsics.cpp - MIPS intrinsics as operations ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A division of two words gives LO and HI. Only a zero check on the
/// divisor lets us read each half as an operation in C.
///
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
/// - Comparisons, which set one of COP1's eight condition codes: the model
///   keeps the codes as registers of its own, a comparison writes its code
///   as the comparison of the operands its condition names, and a read of
///   FCCR, through which the branches read the codes, gathers them.
///
/// Conversions that round in the program's mode to an integer or an
/// integral value, the minimum and maximum, the reciprocal approximations
/// and the paired-single forms have no such operation and stay intrinsics;
/// so do the condition codes of a function with a paired-single comparison,
/// which writes two of them. So do the absolute
/// value, negation and the multiply-adds that negate before Release 6:
/// there they are arithmetic unless FCSR's ABS2008 is set, and signal on a
/// NaN, which C's sign operations never do; the lifter writes Release 6's
/// as the bit operations they are. And so does every floating instruction
/// of a function that reads or sets FCSR itself, but for the condition
/// codes alone: it sees what its floating instructions did to the flags,
/// in their order.
///
//===----------------------------------------------------------------------===//

#include "../FastOperation.h"
#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalarFPOperations.h"
#include "neverd/ir/intrinsics/MIPS/MIPSWordDivision.h"

#include "llvm/ADT/SmallVector.h"

#include <optional>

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
neverd::fast::touchesMIPSFloatingEnvironment(llvm::ArrayRef<WalkOp> Ops) {
  // A branch on a comparison reads the condition codes through FCCR, which
  // say nothing of the mode or the flags. A paired-single comparison writes
  // two codes the reader leaves inside it: the codes are then the
  // environment's too.
  return llvm::any_of(Ops, [](const WalkOp &Op) {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst())
      return false;
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    if (mips::isScalarFPArithmetic(Id) &&
        mips::scalarFPOperation(Id).writesCondition())
      return mips::scalarFPOperation(Id).isPairedSingle();
    if (!mips::isScalarFPControl(Id))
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
  if (Op.writesCondition() && !Op.isPairedSingle()) {
    // A comparison writes its condition code: whether comparing fs with ft
    // has an outcome its condition's bits name, unordered, equal and less.
    // The fourth bit says whether it signals on a quiet NaN, which only a
    // function that reads the flags sees, and such a function keeps every
    // floating instruction.
    const std::optional<uint64_t> Code =
        Use.Operands.size() == 3 ? Values.asConstant(Use.Operands[0])
                                 : std::nullopt;
    if (!Code || *Code >= MIPSConditionCodeCount ||
        Values.node(Use.Operands[1]).Size != Op.InputBytes ||
        Values.node(Use.Operands[2]).Size != Op.InputBytes)
      return Meaning;
    const unsigned Condition = Op.Key & 15;
    Meaning.Kind = IntrinsicMeaning::IsRegisterWrite;
    Meaning.Register = MIPSConditionCodes + *Code;
    Meaning.RegisterBytes = 1;
    Meaning.V =
        Values.relation((Condition & 4 ? ValueGraph::RelationLess : 0) |
                            (Condition & 2 ? ValueGraph::RelationEqual : 0) |
                            (Condition & 1 ? ValueGraph::RelationUnordered : 0),
                        Use.Operands[1], Use.Operands[2]);
    return Meaning;
  }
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

namespace {

bool trapsOnZero(llvm::ArrayRef<WalkOp> Ops, const WalkVar &Divisor) {
  if (Ops.size() != 2)
    return false;
  const auto &Equal = Ops[0];
  const auto &Trap = Ops[1];
  if (Equal.Opcode != NdOp::INT_EQUAL || Equal.NumInputs != 2 ||
      !Equal.Output.isTemp() || Equal.Output.Size != 1 ||
      Trap.Opcode != NdOp::INTRINSIC || Trap.NumInputs != 2 ||
      Trap.Output.Size || !Trap.Inputs[0].isConst() ||
      Trap.Inputs[0].Offset != uint64_t(Intrinsic::MIPSTrapIf) ||
      Trap.Inputs[1] != Equal.Output || Equal.InDelaySlot || Trap.InDelaySlot)
    return false;
  const unsigned Zero = Equal.Inputs[1].isConst() ? 1 : 0;
  return Equal.Inputs[Zero].isConst() && !Equal.Inputs[Zero].Offset &&
         Equal.Inputs[Zero].Size == Divisor.Size &&
         Equal.Inputs[1 - Zero] == Divisor;
}

/// The test on either side of DIV sees the same register. On MIPS64 a
/// nonzero register need not have a nonzero low word. Require the lifter's
/// word check and the extraction from that same register.
const WalkVar *wordDivisor(const IntrinsicUse &Use) {
  const WalkVar *Input = nullptr;
  for (const auto &Op : Use.InstructionOps) {
    if (Op.InDelaySlot)
      return nullptr;
    if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 3 &&
        Op.Inputs[0].isConst() && Op.Inputs[0].Offset == Use.Which) {
      if (Input || Op.Inputs[2].Size != 4)
        return nullptr;
      Input = &Op.Inputs[2];
    }
  }
  if (!Input)
    return nullptr;
  if (Input->isTemp()) {
    const WalkVar *Wide = nullptr;
    for (const auto &Op : Use.InstructionOps) {
      if (Op.Output != *Input)
        continue;
      if (Wide || Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
          Op.Inputs[0].Size != 8 || !Op.Inputs[1].isConst() ||
          Op.Inputs[1].Offset)
        return nullptr;
      Wide = &Op.Inputs[0];
    }
    if (!Wide || !llvm::any_of(Use.InstructionOps, [&](const WalkOp &Op) {
          return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 2 &&
                 Op.Inputs[0].isConst() &&
                 Op.Inputs[0].Offset == uint64_t(Intrinsic::MIPSRequireWord) &&
                 Op.Inputs[1] == *Wide;
        }))
      return nullptr;
    Input = Wide;
  }
  if (!Input->isReg() ||
      llvm::any_of(Use.InstructionOps, [&](const WalkOp &Op) {
        return Op.Output.isReg() && Op.Output.Offset == Input->Offset;
      }))
    return nullptr;
  return Input;
}

IntrinsicMeaning readWordDivision(ValueGraph &Values, const IntrinsicUse &Use) {
  if (Use.Operands.size() != 2 || Use.OutputBytes != 8 || !Use.Adjacent)
    return {};
  const Value A = Use.Operands[0];
  Value B = Use.Operands[1];
  if (Values.node(A).Size != 4 || Values.node(B).Size != 4 ||
      Values.asConstant(B) == 0)
    return {};
  const WalkVar *Input = wordDivisor(Use);
  if (!Input || (!trapsOnZero(Use.Adjacent(Use.FactsContext, false), *Input) &&
                 !trapsOnZero(Use.Adjacent(Use.FactsContext, true), *Input)))
    return {};
  const bool Signed = Use.Which == uint64_t(Intrinsic::MIPSDivWord);
  if (Signed)
    B = mips::checkedSignedWordDivisor(
        A, B, [&](uint32_t N) { return Values.constant(N, 4); },
        [&](NdOp Code, unsigned Size, Value X, Value Y, Value Z = NoValue) {
          return Values.operation(Code, Size, X, Y, Z);
        });
  const auto Q =
      Values.operation(Signed ? NdOp::INT_SDIV : NdOp::INT_DIV, 4, A, B);
  const auto R =
      Values.operation(Signed ? NdOp::INT_SREM : NdOp::INT_REM, 4, A, B);
  IntrinsicMeaning Meaning;
  Meaning.Kind = IntrinsicMeaning::IsValue;
  Meaning.V = Values.joined(R, Q);
  return Meaning;
}

/// FCCR, read where the reader writes the condition codes: each code at its
/// own bit from bit 0 up, gathered in pairs so that a test of one bit finds
/// its code within a few operations. A code is a bit: kept to its lowest,
/// it shows the graph that it sets no other, which a comparison's truth
/// value shows of itself.
IntrinsicMeaning readConditionCodes(ValueGraph &Values,
                                    const IntrinsicUse &Use) {
  IntrinsicMeaning Meaning;
  if (static_cast<Intrinsic>(Use.Which) != Intrinsic::MIPSReadFPControl ||
      Use.FloatingTouched || !Use.ReadRegister || Use.Operands.size() != 1 ||
      Values.asConstant(Use.Operands[0]) !=
          std::optional<uint64_t>(ConditionCodes) ||
      Use.OutputBytes == 0)
    return Meaning;
  const unsigned Bytes = Use.OutputBytes;
  llvm::SmallVector<Value, MIPSConditionCodeCount> Bits;
  for (unsigned Code = 0; Code < MIPSConditionCodeCount; ++Code) {
    Value Bit = Values.operation(
        NdOp::INT_AND, Bytes,
        Values.operation(
            NdOp::INT_ZEXT, Bytes,
            Use.ReadRegister(Use.LoadContext, MIPSConditionCodes + Code, 1)),
        Values.constant(1, Bytes));
    if (Code)
      Bit = Values.operation(NdOp::INT_LEFT, Bytes, Bit,
                             Values.constant(Code, Bytes));
    Bits.push_back(Bit);
  }
  while (Bits.size() > 1) {
    for (size_t I = 0; 2 * I < Bits.size(); ++I)
      Bits[I] = 2 * I + 1 < Bits.size()
                    ? Values.operation(NdOp::INT_OR, Bytes, Bits[2 * I],
                                       Bits[2 * I + 1])
                    : Bits[2 * I];
    Bits.resize((Bits.size() + 1) / 2);
  }
  Meaning.Kind = IntrinsicMeaning::IsValue;
  Meaning.V = Bits.front();
  return Meaning;
}

IntrinsicMeaning readIntrinsic(ValueGraph &Values, const IntrinsicUse &Use,
                               bool Saturates) {
  // After MTHI or MTLO the next half-write has no unread product to
  // invalidate. Its companion is exactly the register just written.
  if (Use.Which == uint64_t(Intrinsic::MIPSAccumulatorAfterWrite) &&
      Use.Operands.size() == 2 &&
      (Use.OutputBytes == 4 || Use.OutputBytes == 8) &&
      Values.node(Use.Operands[0]).Size == 1 &&
      Values.node(Use.Operands[1]).Size == Use.OutputBytes &&
      Values.asConstant(Use.Operands[0]) == 0) {
    IntrinsicMeaning Meaning;
    Meaning.Kind = IntrinsicMeaning::IsValue;
    Meaning.V = Use.Operands[1];
    return Meaning;
  }
  if (mips::isWordDivision(static_cast<Intrinsic>(Use.Which)))
    return readWordDivision(Values, Use);
  if (const IntrinsicMeaning Codes = readConditionCodes(Values, Use);
      Codes.Kind != IntrinsicMeaning::Unknown)
    return Codes;
  return readFloating(Values, Use, Saturates);
}

} // namespace

IntrinsicMeaning neverd::fast::readMIPSIntrinsic(ValueGraph &Values,
                                                 const IntrinsicUse &Use) {
  return readIntrinsic(Values, Use, /*Saturates=*/false);
}

IntrinsicMeaning
neverd::fast::readMIPSIntrinsicNaN2008(ValueGraph &Values,
                                       const IntrinsicUse &Use) {
  return readIntrinsic(Values, Use, /*Saturates=*/true);
}
