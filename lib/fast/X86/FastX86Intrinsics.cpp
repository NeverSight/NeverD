//===- FastX86Intrinsics.cpp - x86 floating intrinsics as operations -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The x86 lifter writes each scalar SSE floating instruction as an intrinsic
/// of its whole effect: its operands and the MXCSR value read before it go
/// in, and its result comes out packed below the MXCSR value it leaves, which
/// the lifter writes back. MXCSR holds the rounding mode, the masks of the
/// exceptions, and the flags the instructions raise. C's environment rounds
/// to the nearest and masks every exception, and C's operations raise the
/// same flags, so a function that leaves MXCSR alone (one with no
/// instruction of its own that reads or writes it) reads as C's operations:
///
/// - Addition, subtraction, multiplication, division and square root of one
///   lane, and the minimum and maximum, which are the choice x86 makes: the
///   first operand where it is the smaller (the larger), the second one
///   otherwise, as for a NaN or two zeros.
/// - Conversions between integers and floating numbers and between the two
///   formats, and conversions to an integer that round toward zero.
/// - Comparisons, whose flags are the outcomes of the comparison: CF where
///   the first operand is less or the two are unordered, ZF where they are
///   equal or unordered, PF where they are unordered; and CMPSS's and
///   CMPSD's masks, all ones where their predicate's comparison holds.
/// - Rounding to an integral value to the nearest even, down or up.
///
/// The MXCSR value such an instruction reads is a value of its own, which the
/// instruction gives back unchanged; the write of it is nothing. Packed
/// instructions, conversions and rounding in MXCSR's mode, rounding toward
/// zero and the fused forms stay intrinsics, and so does every floating
/// instruction of a function that reads or writes MXCSR itself.
///
//===----------------------------------------------------------------------===//

#include "../FastOperation.h"
#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/X86/X86FloatingEnvironment.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/X86/X86Regs.h"

#include <optional>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// MXCSR and x87's control word as C's environment has them: every
/// exception masked, rounding to the nearest; x87's in its 64-bit
/// precision.
constexpr uint64_t kPlainMXCSR = 0x1F80;
constexpr uint64_t kPlainX87Control = 0x037F;

std::optional<uint64_t> constantInput(const WalkOp &Op, unsigned Index) {
  if (Index >= Op.NumInputs || !Op.Inputs[Index].isConst())
    return std::nullopt;
  return Op.Inputs[Index].Offset;
}

/// How \p Op reads as C's operation, where it is a numerical-state
/// intrinsic that does (x86PlainFloating).
std::optional<X86PlainFloating> plainReading(const WalkOp &Op) {
  const std::optional<uint64_t> Name = constantInput(Op, 0);
  if (Op.Opcode != NdOp::INTRINSIC || !Name)
    return std::nullopt;
  return x86PlainFloating(static_cast<Intrinsic>(*Name), Op.NumInputs,
                          [&](unsigned I) { return constantInput(Op, I); });
}

/// The operation of \p Ops that is a floating instruction's whole effect.
const WalkOp *numericalState(llvm::ArrayRef<WalkOp> Ops) {
  for (const WalkOp &Op : Ops)
    if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
        Op.Inputs[0].isConst() &&
        isX86FPNumericalStateIntrinsic(
            static_cast<Intrinsic>(Op.Inputs[0].Offset)))
      return &Op;
  return nullptr;
}

} // namespace

uint8_t
neverd::fast::touchesX86FloatingEnvironment(llvm::ArrayRef<WalkOp> Ops) {
  const auto Named = [](const WalkOp &Op) -> std::optional<Intrinsic> {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst())
      return std::nullopt;
    return static_cast<Intrinsic>(Op.Inputs[0].Offset);
  };
  const bool Numerical = numericalState(Ops) != nullptr;
  const bool X87Rounding = llvm::any_of(Ops, [&](const WalkOp &Op) {
    const std::optional<Intrinsic> Id = Named(Op);
    return Id && x87RoundsByControlWord(*Id);
  });
  uint8_t Touched = 0;
  for (const WalkOp &Op : Ops)
    if (const std::optional<Intrinsic> Id = Named(Op))
      Touched |= x86FloatingEnvironmentUse(*Id, Numerical, X87Rounding);
  return Touched;
}

IntrinsicMeaning neverd::fast::readX86Intrinsic(ValueGraph &Values,
                                                const IntrinsicUse &Use) {
  IntrinsicMeaning Meaning;
  const auto Id = static_cast<Intrinsic>(Use.Which);
  // An environment the function reads or sets itself keeps its
  // operations' intrinsics.
  const bool X87Operation = Id == Intrinsic::X87ReadControl ||
                            Id == Intrinsic::X87LoadConstant ||
                            Id == Intrinsic::X87Wait;
  if (Use.FloatingTouched & (X87Operation ? X87Environment : X86SSEEnvironment))
    return Meaning;
  const Value Plain = Values.constant(kPlainMXCSR, 4);
  const auto Is = [&](Value V) {
    Meaning.Kind = IntrinsicMeaning::IsValue;
    Meaning.V = V;
    return Meaning;
  };
  // x87's control word as C's environment has it, which a function that
  // leaves it alone does not change; and the constants x87 loads that are
  // the same under any rounding of it: one and zero.
  if (Id == Intrinsic::X87ReadControl)
    return Use.OutputBytes == 2 ? Is(Values.constant(kPlainX87Control, 2))
                                : Meaning;
  // A wait for x87's pending exceptions, of which there are none where
  // every exception is masked.
  if (Id == Intrinsic::X87Wait) {
    Meaning.Kind = IntrinsicMeaning::IsNothing;
    return Meaning;
  }
  if (Id == Intrinsic::X87LoadConstant) {
    const std::optional<uint64_t> Selector =
        Use.Operands.empty() ? std::nullopt
                             : Values.asConstant(Use.Operands[0]);
    if (!Selector || Use.OutputBytes != x86reg::FPURegSize)
      return Meaning;
    const uint64_t One = 0x3ff0000000000000, Zero = 0;
    if (*Selector != 0 && *Selector != 6)
      return Meaning;
    return Is(
        Values.operation(NdOp::FLOAT_FLOAT2FLOAT, x86reg::FPURegSize,
                         Values.constant(*Selector == 0 ? One : Zero, 8)));
  }
  // The MXCSR value an instruction read in is the one it gives back.
  if (Id == Intrinsic::X86ReadMXCSR) {
    const WalkOp *State = numericalState(Use.InstructionOps);
    if (Use.OutputBytes != 4 || !State || !plainReading(*State))
      return Meaning;
    return Is(Plain);
  }
  if (Id == Intrinsic::X86WriteMXCSR) {
    if (Use.Operands.size() == 1 && Use.Operands[0] == Plain)
      Meaning.Kind = IntrinsicMeaning::IsNothing;
    return Meaning;
  }
  const WalkOp *Self = nullptr;
  for (const WalkOp &Op : Use.InstructionOps)
    if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
        Op.Inputs[0].isConst() && Op.Inputs[0].Offset == Use.Which)
      Self = &Op;
  const std::optional<X86PlainFloating> Reading =
      Self ? plainReading(*Self) : std::nullopt;
  // The operands follow the intrinsic's name, which is input 0.
  const auto Operand = [&](unsigned Input) {
    return Input && Input <= Use.Operands.size() ? Use.Operands[Input - 1]
                                                 : NoValue;
  };
  // The MXCSR value it reads is C's.
  if (!Reading || Operand(Reading->State) != Plain)
    return Meaning;
  const auto Width = [&](Value V) {
    return V == NoValue ? 0u : unsigned(Values.node(V).Size);
  };
  const Value Left = Operand(Reading->Left);
  Value Right = Operand(Reading->Right);
  if (Reading->Address) {
    // What the memory operand holds, read at the instruction's place.
    const Value Address = Operand(Reading->Address);
    if (!Use.Load || Address == NoValue)
      return Meaning;
    Right = Use.Load(Use.LoadContext, Address, Reading->MemoryBytes, Use.Space);
  }
  const unsigned Bytes = Width(Right);
  if ((Bytes != 4 && Bytes != 8) ||
      (Reading->OperandBytes && Bytes != Reading->OperandBytes) ||
      (Reading->Left && Width(Left) != Bytes))
    return Meaning;
  // The flags of comparing Left with Right, as LAHF's byte has them.
  const auto Compared = [&]() -> Value {
    const Value Carry = Values.operation(
        NdOp::BOOL_NOT, 1,
        Values.operation(NdOp::FLOAT_LESSEQUAL, 1, Right, Left));
    const Value Zero = Values.operation(
        NdOp::BOOL_NOT, 1,
        Values.operation(NdOp::BOOL_OR, 1,
                         Values.operation(NdOp::FLOAT_LESS, 1, Left, Right),
                         Values.operation(NdOp::FLOAT_LESS, 1, Right, Left)));
    const Value Parity = Values.operation(
        NdOp::BOOL_OR, 1, Values.operation(NdOp::FLOAT_ISNAN, 1, Left),
        Values.operation(NdOp::FLOAT_ISNAN, 1, Right));
    const auto Bit = [&](Value Truth, unsigned Shift) {
      const Value Wide = Values.operation(NdOp::INT_ZEXT, 4, Truth);
      return Shift ? Values.operation(NdOp::INT_LEFT, 4, Wide,
                                      Values.constant(Shift, 4))
                   : Wide;
    };
    Value Flags =
        Values.operation(NdOp::INT_OR, 4, Values.constant(2, 4), Bit(Carry, 0));
    Flags = Values.operation(NdOp::INT_OR, 4, Flags, Bit(Parity, 2));
    return Values.operation(NdOp::INT_OR, 4, Flags, Bit(Zero, 6));
  };
  Value Number = NoValue;
  switch (Reading->Operation) {
  case X86PlainOperation::Add:
    Number = Values.operation(NdOp::FLOAT_ADD, Bytes, Left, Right);
    break;
  case X86PlainOperation::Subtract:
    Number = Values.operation(NdOp::FLOAT_SUB, Bytes, Left, Right);
    break;
  case X86PlainOperation::Multiply:
    Number = Values.operation(NdOp::FLOAT_MULT, Bytes, Left, Right);
    break;
  case X86PlainOperation::Divide:
    Number = Values.operation(NdOp::FLOAT_DIV, Bytes, Left, Right);
    break;
  case X86PlainOperation::SquareRoot:
    Number = Values.operation(NdOp::FLOAT_SQRT, Bytes, Right);
    break;
  case X86PlainOperation::Minimum:
    Number = Values.operation(
        NdOp::SELECT, Bytes, Values.operation(NdOp::FLOAT_LESS, 1, Left, Right),
        Left, Right);
    break;
  case X86PlainOperation::Maximum:
    Number = Values.operation(
        NdOp::SELECT, Bytes, Values.operation(NdOp::FLOAT_LESS, 1, Right, Left),
        Left, Right);
    break;
  case X86PlainOperation::ConvertInteger:
    Number =
        Values.operation(NdOp::FLOAT_INT2FLOAT, Reading->ResultBytes, Right);
    break;
  case X86PlainOperation::ConvertFloat:
    Number =
        Values.operation(NdOp::FLOAT_FLOAT2FLOAT, Reading->ResultBytes, Right);
    break;
  case X86PlainOperation::Truncate:
    Number =
        Values.operation(NdOp::FLOAT_FLOAT2INT, Reading->ResultBytes, Right);
    break;
  case X86PlainOperation::Compare:
    Number = Compared();
    break;
  case X86PlainOperation::CompareMask: {
    // The element's bits all set where the predicate's comparison holds.
    using Test = X86ComparePredicate::Test;
    const X86ComparePredicate Form = x86ComparePredicate(Reading->Predicate);
    const Value A = Form.Swapped ? Right : Left;
    const Value B = Form.Swapped ? Left : Right;
    const uint64_t Ones =
        Bytes >= 8 ? ~UINT64_C(0) : (UINT64_C(1) << (Bytes * 8)) - 1;
    Value Truth = NoValue;
    switch (Form.Holds) {
    case Test::Less:
      Truth = Values.operation(NdOp::FLOAT_LESS, 1, A, B);
      break;
    case Test::LessEqual:
      Truth = Values.operation(NdOp::FLOAT_LESSEQUAL, 1, A, B);
      break;
    case Test::Equal:
      Truth = Values.operation(NdOp::FLOAT_EQUAL, 1, A, B);
      break;
    case Test::NotEqual:
      Truth = Values.operation(NdOp::FLOAT_NOTEQUAL, 1, A, B);
      break;
    case Test::Unordered:
      Truth = Values.operation(NdOp::BOOL_OR, 1,
                               Values.operation(NdOp::FLOAT_ISNAN, 1, A),
                               Values.operation(NdOp::FLOAT_ISNAN, 1, B));
      break;
    case Test::LessOrGreater:
      Truth = Values.operation(NdOp::BOOL_OR, 1,
                               Values.operation(NdOp::FLOAT_LESS, 1, A, B),
                               Values.operation(NdOp::FLOAT_LESS, 1, B, A));
      break;
    case Test::False:
    case Test::True:
      Truth = Values.constant(Form.Holds == Test::True, 1);
      break;
    }
    if (Form.Negated)
      Truth = Values.operation(NdOp::BOOL_NOT, 1, Truth);
    Number = Values.operation(NdOp::SELECT, Bytes, Truth,
                              Values.constant(Ones, Bytes),
                              Values.constant(0, Bytes));
    break;
  }
  case X86PlainOperation::RoundEven:
    Number = Values.operation(NdOp::FLOAT_ROUNDEVEN, Bytes, Right);
    break;
  case X86PlainOperation::Floor:
    Number = Values.operation(NdOp::FLOAT_FLOOR, Bytes, Right);
    break;
  case X86PlainOperation::Ceil:
    Number = Values.operation(NdOp::FLOAT_CEIL, Bytes, Right);
    break;
  }
  // The number below the MXCSR value the instruction gives back.
  if (Number == NoValue || Use.OutputBytes != Width(Number) + 4)
    return Meaning;
  return Is(Values.operation(NdOp::CONCAT, Use.OutputBytes, Plain, Number));
}
