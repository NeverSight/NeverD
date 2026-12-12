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
///   equal or unordered, PF where they are unordered.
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

/// The rounding of ROUNDSS and ROUNDSD's immediate: its low two bits, unless
/// the third says MXCSR's mode, and no bits above, which would keep fewer
/// bits of the fraction.
enum class Rounding { Even, Down, Up, Other };
Rounding immediateRounding(uint64_t Immediate) {
  if (Immediate & ~UINT64_C(0xb))
    return Rounding::Other;
  switch (Immediate & 3) {
  case 0:
    return Rounding::Even;
  case 1:
    return Rounding::Down;
  case 2:
    return Rounding::Up;
  default:
    return Rounding::Other;
  }
}

/// The constant input \p Index of \p Op, counting the intrinsic's name as
/// input 0.
std::optional<uint64_t> constantInput(const WalkOp &Op, unsigned Index) {
  if (Index >= Op.NumInputs || !Op.Inputs[Index].isConst())
    return std::nullopt;
  return Op.Inputs[Index].Offset;
}

/// Whether \p Op is an intrinsic this reads as plain operations, from what
/// the operation itself says: its name, controls and widths.
bool readsAsPlain(const WalkOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC)
    return false;
  const std::optional<uint64_t> Name = constantInput(Op, 0);
  if (!Name)
    return false;
  const auto Id = static_cast<Intrinsic>(*Name);
  // The scalar arithmetic's control: one lane, no fused form.
  const auto ScalarArith = [&](unsigned Index) {
    const std::optional<uint64_t> Control = constantInput(Op, Index);
    return Control && x86FPArithStateIsScalar(unsigned(*Control)) &&
           (*Control & 7) != unsigned(X86FPArithKind::FusedMultiplyAdd) &&
           (*Control & ~UINT64_C(31)) == 0;
  };
  const auto ScalarRound = [&](unsigned Control, unsigned Immediate) {
    const std::optional<uint64_t> C = constantInput(Op, Control);
    const std::optional<uint64_t> I = constantInput(Op, Immediate);
    return C && I && (*C & ~UINT64_C(6)) == 0 && (*C & 4) &&
           immediateRounding(*I) != Rounding::Other;
  };
  switch (Id) {
  case Intrinsic::X86FPAddState:
  case Intrinsic::X86FPSubState:
  case Intrinsic::X86FPMulState:
  case Intrinsic::X86FPDivState:
    return Op.NumInputs == 4;
  case Intrinsic::X86FPArithState:
    return Op.NumInputs == 5 && ScalarArith(1);
  case Intrinsic::X86FPArithMemoryState:
    return Op.NumInputs == 5 && ScalarArith(2);
  case Intrinsic::X86FPScalarConvertState: {
    const std::optional<uint64_t> Control = constantInput(Op, 2);
    return Op.NumInputs == 4 && Control &&
           x86FPScalarConvertControlIsValid(*Control);
  }
  case Intrinsic::X86FPScalarConvertMemoryState: {
    const std::optional<uint64_t> Control = constantInput(Op, 2);
    return Op.NumInputs == 4 && Control &&
           x86FPScalarConvertControlIsValid(*Control);
  }
  case Intrinsic::X86FPTruncToIntState:
    return Op.NumInputs == 4;
  case Intrinsic::X86FPComiState: {
    const std::optional<uint64_t> Control = constantInput(Op, 1);
    return Op.NumInputs == 5 && Control && x86FPComiControlIsValid(*Control);
  }
  case Intrinsic::X86FPComiMemoryState: {
    const std::optional<uint64_t> Control = constantInput(Op, 2);
    return Op.NumInputs == 5 && Control && x86FPComiControlIsValid(*Control);
  }
  case Intrinsic::X86FPRoundState:
    return Op.NumInputs == 5 && ScalarRound(1, 3);
  case Intrinsic::X86FPRoundMemoryState:
    return Op.NumInputs == 5 && ScalarRound(2, 3);
  default:
    return false;
  }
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
  // SSE's by LDMXCSR and STMXCSR, and by a read or write of MXCSR that is
  // no part of a floating instruction's effect; x87's by a write of its
  // control word, and the loads, saves and resets of its environment; and
  // both by the saves and restores of the whole floating state.
  // An x87 instruction that rounds by the control word reads it as part of
  // its own effect; FNSTCW reads it for the program.
  const auto X87Rounds = [&] {
    return llvm::any_of(Ops, [](const WalkOp &Op) {
      if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
          !Op.Inputs[0].isConst())
        return false;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
      return Id == Intrinsic::X87LoadConstant ||
             Id == Intrinsic::X87LoadPackedBCD ||
             Id == Intrinsic::X87StorePackedBCD;
    });
  };
  uint8_t Touched = 0;
  for (const WalkOp &Op : Ops) {
    if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
        !Op.Inputs[0].isConst())
      continue;
    switch (static_cast<Intrinsic>(Op.Inputs[0].Offset)) {
    case Intrinsic::Ldmxcsr:
    case Intrinsic::Stmxcsr:
      Touched |= X86SSEEnvironment;
      break;
    case Intrinsic::X86ReadMXCSR:
    case Intrinsic::X86WriteMXCSR:
      if (!numericalState(Ops))
        Touched |= X86SSEEnvironment;
      break;
    case Intrinsic::X87ReadControl:
      if (!X87Rounds())
        Touched |= X87Environment;
      break;
    case Intrinsic::X87WriteControl:
    case Intrinsic::X87Fninit:
    case Intrinsic::X87Fldenv:
    case Intrinsic::X87Fldenv16:
    case Intrinsic::X87Fnstenv:
    case Intrinsic::X87Frstor:
    case Intrinsic::X87Fnsave:
      Touched |= X87Environment;
      break;
    case Intrinsic::Fxsave:
    case Intrinsic::Fxrstor:
    case Intrinsic::Fxsave64Mem:
    case Intrinsic::Fxrstor64Mem:
    case Intrinsic::Xsave:
    case Intrinsic::Xsavec:
    case Intrinsic::Xsaves:
    case Intrinsic::Xsaveopt:
    case Intrinsic::Xrstor:
    case Intrinsic::Xrstors:
    case Intrinsic::Xsave64:
    case Intrinsic::Xsavec64:
    case Intrinsic::Xsaves64:
    case Intrinsic::Xsaveopt64:
    case Intrinsic::Xrstor64:
    case Intrinsic::Xrstors64:
      Touched |= X86SSEEnvironment | X87Environment;
      break;
    default:
      break;
    }
  }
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
    if (Use.OutputBytes != 4 || !State || !readsAsPlain(*State))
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
  // The MXCSR value it reads, which comes last but for a truncation's,
  // which the integer's width follows.
  if (!Self || !readsAsPlain(*Self) || Use.Operands.size() < 2 ||
      (Id == Intrinsic::X86FPTruncToIntState ? Use.Operands[1]
                                             : Use.Operands.back()) != Plain)
    return Meaning;
  const auto Width = [&](Value V) { return Values.node(V).Size; };
  const auto Constant = [&](unsigned Index) -> std::optional<uint64_t> {
    return Index < Use.Operands.size() ? Values.asConstant(Use.Operands[Index])
                                       : std::nullopt;
  };
  // What the memory operand holds, read at the instruction's place.
  const auto Load = [&](unsigned Index, unsigned Bytes) -> Value {
    if (!Use.Load || Index >= Use.Operands.size())
      return NoValue;
    return Use.Load(Use.LoadContext, Use.Operands[Index], Bytes, Use.Space);
  };
  // The number below the MXCSR value the instruction gives back.
  const auto Gives = [&](Value Number) {
    if (Number == NoValue || Use.OutputBytes != Values.node(Number).Size + 4)
      return Meaning;
    return Is(Values.operation(NdOp::CONCAT, Use.OutputBytes, Plain, Number));
  };
  const auto Arithmetic = [&](unsigned Kind, Value Left, Value Right) {
    const unsigned Bytes = Width(Right);
    if ((Bytes != 4 && Bytes != 8) || Width(Left) != Bytes)
      return NoValue;
    switch (static_cast<X86FPArithKind>(Kind)) {
    case X86FPArithKind::Add:
      return Values.operation(NdOp::FLOAT_ADD, Bytes, Left, Right);
    case X86FPArithKind::Subtract:
      return Values.operation(NdOp::FLOAT_SUB, Bytes, Left, Right);
    case X86FPArithKind::Multiply:
      return Values.operation(NdOp::FLOAT_MULT, Bytes, Left, Right);
    case X86FPArithKind::Divide:
      return Values.operation(NdOp::FLOAT_DIV, Bytes, Left, Right);
    case X86FPArithKind::SquareRoot:
      return Values.operation(NdOp::FLOAT_SQRT, Bytes, Right);
    case X86FPArithKind::Minimum:
      return Values.operation(
          NdOp::SELECT, Bytes,
          Values.operation(NdOp::FLOAT_LESS, 1, Left, Right), Left, Right);
    case X86FPArithKind::Maximum:
      return Values.operation(
          NdOp::SELECT, Bytes,
          Values.operation(NdOp::FLOAT_LESS, 1, Right, Left), Left, Right);
    default:
      return NoValue;
    }
  };
  // The flags of comparing Left with Right, as LAHF's byte has them.
  const auto Compared = [&](Value Left, Value Right) -> Value {
    const unsigned Bytes = Width(Left);
    if ((Bytes != 4 && Bytes != 8) || Width(Right) != Bytes)
      return NoValue;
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
  const auto Rounded = [&](uint64_t Immediate, Value Source) -> Value {
    const unsigned Bytes = Width(Source);
    if (Bytes != 4 && Bytes != 8)
      return NoValue;
    switch (immediateRounding(Immediate)) {
    case Rounding::Even:
      return Values.operation(NdOp::FLOAT_ROUNDEVEN, Bytes, Source);
    case Rounding::Down:
      return Values.operation(NdOp::FLOAT_FLOOR, Bytes, Source);
    case Rounding::Up:
      return Values.operation(NdOp::FLOAT_CEIL, Bytes, Source);
    default:
      return NoValue;
    }
  };
  const auto Converted = [&](uint64_t Control, Value Source) -> Value {
    const unsigned Bytes =
        x86FPScalarConvertDestinationBytes(unsigned(Control));
    if (Width(Source) != x86FPScalarConvertSourceBytes(unsigned(Control)))
      return NoValue;
    return Values.operation(x86FPScalarConvertIsInteger(unsigned(Control))
                                ? NdOp::FLOAT_INT2FLOAT
                                : NdOp::FLOAT_FLOAT2FLOAT,
                            Bytes, Source);
  };
  switch (Id) {
  case Intrinsic::X86FPAddState:
  case Intrinsic::X86FPSubState:
  case Intrinsic::X86FPMulState:
  case Intrinsic::X86FPDivState: {
    const unsigned Kind = Id == Intrinsic::X86FPAddState   ? 0
                          : Id == Intrinsic::X86FPSubState ? 1
                          : Id == Intrinsic::X86FPMulState ? 2
                                                           : 3;
    return Gives(Arithmetic(Kind, Use.Operands[0], Use.Operands[1]));
  }
  case Intrinsic::X86FPArithState: {
    const std::optional<uint64_t> Control = Constant(0);
    if (!Control)
      return Meaning;
    return Gives(
        Arithmetic(unsigned(*Control & 7), Use.Operands[1], Use.Operands[2]));
  }
  case Intrinsic::X86FPArithMemoryState: {
    const std::optional<uint64_t> Control = Constant(1);
    if (!Control)
      return Meaning;
    const Value Left = Use.Operands[2];
    const unsigned Bytes = x86FPArithStateElementBytes(unsigned(*Control));
    if (Width(Left) != Bytes)
      return Meaning;
    return Gives(Arithmetic(unsigned(*Control & 7), Left, Load(0, Bytes)));
  }
  case Intrinsic::X86FPScalarConvertState: {
    const std::optional<uint64_t> Control = Constant(1);
    if (!Control)
      return Meaning;
    return Gives(Converted(*Control, Use.Operands[0]));
  }
  case Intrinsic::X86FPScalarConvertMemoryState: {
    const std::optional<uint64_t> Control = Constant(1);
    if (!Control)
      return Meaning;
    return Gives(Converted(
        *Control, Load(0, x86FPScalarConvertSourceBytes(unsigned(*Control)))));
  }
  case Intrinsic::X86FPTruncToIntState: {
    // The source, MXCSR and the integer's bytes.
    const std::optional<uint64_t> Bytes = Constant(2);
    const Value Source = Use.Operands[0];
    if (!Bytes || (*Bytes != 4 && *Bytes != 8) ||
        (Width(Source) != 4 && Width(Source) != 8) ||
        Use.OutputBytes != *Bytes + 4)
      return Meaning;
    return Is(Values.operation(
        NdOp::CONCAT, Use.OutputBytes, Plain,
        Values.operation(NdOp::FLOAT_FLOAT2INT, unsigned(*Bytes), Source)));
  }
  case Intrinsic::X86FPComiState:
    return Gives(Compared(Use.Operands[1], Use.Operands[2]));
  case Intrinsic::X86FPComiMemoryState: {
    const std::optional<uint64_t> Control = Constant(1);
    if (!Control)
      return Meaning;
    const Value Left = Use.Operands[2];
    if (Width(Left) != x86FPComiElementBytes(unsigned(*Control)))
      return Meaning;
    return Gives(Compared(Left, Load(0, Width(Left))));
  }
  case Intrinsic::X86FPRoundState: {
    const std::optional<uint64_t> Immediate = Constant(2);
    if (!Immediate)
      return Meaning;
    return Gives(Rounded(*Immediate, Use.Operands[1]));
  }
  case Intrinsic::X86FPRoundMemoryState: {
    const std::optional<uint64_t> Control = Constant(1);
    const std::optional<uint64_t> Immediate = Constant(2);
    if (!Control || !Immediate)
      return Meaning;
    return Gives(Rounded(*Immediate, Load(0, (*Control & 2) ? 8 : 4)));
  }
  default:
    return Meaning;
  }
}
