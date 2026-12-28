//===- FastX86Intrinsics.cpp - x86 floating intrinsics as operations -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The x86 lifter writes each SSE and AVX floating instruction as an
/// intrinsic of its whole effect: its operands and the MXCSR value read before
/// it go in, and its result comes out packed below the MXCSR value it leaves,
/// which the lifter writes back. MXCSR holds the rounding mode, the masks of
/// the exceptions, and the flags the instructions raise. C's environment
/// rounds to the nearest and masks every exception, and C's operations raise
/// the same flags, so a function that leaves MXCSR alone (one with no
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
/// - The fused multiply-adds, which round once, as C's fma does.
///
/// A packed instruction is one of these in each of its lanes. Compilers write
/// scalar conversions so, with zeros in the other lanes, where nothing reads
/// what those become: a lane read alone is its own operation. Read whole, the
/// instruction has Intel's name for it.
///
/// The MXCSR value such an instruction reads is a value of its own, which the
/// instruction gives back unchanged; the write of it is nothing. Conversions
/// and rounding in MXCSR's mode, rounding toward zero, horizontal and
/// alternating forms stay intrinsics, and so does every floating instruction
/// of a function that reads or writes MXCSR itself.
///
//===----------------------------------------------------------------------===//

#include "../FastOperation.h"
#include "../FastRegisters.h"

#include "neverd/ir/NdOps.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/X86/X86FloatingEnvironment.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/Support/MathExtras.h"

#include <iterator>
#include <optional>
#include <string>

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
  const std::optional<X86PlainFloating> Reading = x86PlainFloating(
      static_cast<Intrinsic>(*Name), Op.NumInputs, Op.Output.Size,
      [&](unsigned I) { return constantInput(Op, I); });
  // Whether an address of a segment is aligned, the segment's base decides.
  if (Reading && Reading->Alignment > 1 &&
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return std::nullopt;
  return Reading;
}

/// What one lane of \p Reading makes of \p Left, \p Right and \p Addend, of
/// \p Bytes each.
Value laneValue(ValueGraph &Values, const X86PlainFloating &Reading, Value Left,
                Value Right, Value Addend, unsigned Bytes) {
  switch (Reading.Operation) {
  case X86PlainOperation::Add:
    return Values.operation(NdOp::FLOAT_ADD, Bytes, Left, Right);
  case X86PlainOperation::Subtract:
    return Values.operation(NdOp::FLOAT_SUB, Bytes, Left, Right);
  case X86PlainOperation::Multiply:
    return Values.operation(NdOp::FLOAT_MULT, Bytes, Left, Right);
  case X86PlainOperation::Divide:
    return Values.operation(NdOp::FLOAT_DIV, Bytes, Left, Right);
  case X86PlainOperation::SquareRoot:
    return Values.operation(NdOp::FLOAT_SQRT, Bytes, Right);
  case X86PlainOperation::Minimum:
    return Values.operation(NdOp::SELECT, Bytes,
                            Values.operation(NdOp::FLOAT_LESS, 1, Left, Right),
                            Left, Right);
  case X86PlainOperation::Maximum:
    return Values.operation(NdOp::SELECT, Bytes,
                            Values.operation(NdOp::FLOAT_LESS, 1, Right, Left),
                            Left, Right);
  case X86PlainOperation::ConvertInteger:
    return Values.operation(NdOp::FLOAT_INT2FLOAT, Reading.ResultBytes, Right);
  case X86PlainOperation::ConvertFloat:
    return Values.operation(NdOp::FLOAT_FLOAT2FLOAT, Reading.ResultBytes,
                            Right);
  case X86PlainOperation::Truncate:
    return Values.operation(NdOp::FLOAT_FLOAT2INT, Reading.ResultBytes, Right);
  case X86PlainOperation::RoundEven:
    return Values.operation(NdOp::FLOAT_ROUNDEVEN, Bytes, Right);
  case X86PlainOperation::Floor:
    return Values.operation(NdOp::FLOAT_FLOOR, Bytes, Right);
  case X86PlainOperation::Ceil:
    return Values.operation(NdOp::FLOAT_CEIL, Bytes, Right);
  case X86PlainOperation::FusedMultiplyAdd:
    if (Reading.NegatesProduct)
      Left = Values.operation(NdOp::FLOAT_NEG, Bytes, Left);
    if (Reading.SubtractsAddend)
      Addend = Values.operation(NdOp::FLOAT_NEG, Bytes, Addend);
    return Values.operation(NdOp::FLOAT_FMA, Bytes, Left, Right, Addend);
  case X86PlainOperation::Compare: {
    // The flags, as LAHF's byte has them.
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
  }
  case X86PlainOperation::CompareMask: {
    // The element's bits all set where the predicate's comparison holds.
    using Test = X86ComparePredicate::Test;
    const X86ComparePredicate Form = x86ComparePredicate(Reading.Predicate);
    const Value A = Form.Swapped ? Right : Left;
    const Value B = Form.Swapped ? Left : Right;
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
    return Values.operation(
        NdOp::SELECT, Bytes, Truth,
        Values.constant(llvm::maskTrailingOnes<uint64_t>(Bytes * 8), Bytes),
        Values.constant(0, Bytes));
  }
  }
  return NoValue;
}

/// What Intel calls an operation in each lane of a register, after the
/// register's width.
struct PackedOperation {
  X86PlainOperation Operation;
  uint8_t OperandBytes;
  uint8_t ResultBytes;
  /// A comparison's predicate, or the signs of a fused operation: 2 for a
  /// negated product, 1 for a subtracted addend.
  uint8_t Form;
  const char *Name;
};

/// The form of a comparison that takes its predicate as an operand.
constexpr uint8_t AnyPredicate = 0xff;

constexpr PackedOperation PackedOperations[] = {
    {X86PlainOperation::Add, 4, 4, 0, "add_ps"},
    {X86PlainOperation::Add, 8, 8, 0, "add_pd"},
    {X86PlainOperation::Subtract, 4, 4, 0, "sub_ps"},
    {X86PlainOperation::Subtract, 8, 8, 0, "sub_pd"},
    {X86PlainOperation::Multiply, 4, 4, 0, "mul_ps"},
    {X86PlainOperation::Multiply, 8, 8, 0, "mul_pd"},
    {X86PlainOperation::Divide, 4, 4, 0, "div_ps"},
    {X86PlainOperation::Divide, 8, 8, 0, "div_pd"},
    {X86PlainOperation::SquareRoot, 4, 4, 0, "sqrt_ps"},
    {X86PlainOperation::SquareRoot, 8, 8, 0, "sqrt_pd"},
    {X86PlainOperation::Minimum, 4, 4, 0, "min_ps"},
    {X86PlainOperation::Minimum, 8, 8, 0, "min_pd"},
    {X86PlainOperation::Maximum, 4, 4, 0, "max_ps"},
    {X86PlainOperation::Maximum, 8, 8, 0, "max_pd"},
    {X86PlainOperation::ConvertInteger, 4, 4, 0, "cvtepi32_ps"},
    {X86PlainOperation::ConvertInteger, 4, 8, 0, "cvtepi32_pd"},
    {X86PlainOperation::ConvertFloat, 4, 8, 0, "cvtps_pd"},
    {X86PlainOperation::ConvertFloat, 8, 4, 0, "cvtpd_ps"},
    {X86PlainOperation::Truncate, 4, 4, 0, "cvttps_epi32"},
    {X86PlainOperation::Truncate, 8, 4, 0, "cvttpd_epi32"},
    {X86PlainOperation::RoundEven, 4, 4, 0, "round_ps"},
    {X86PlainOperation::RoundEven, 8, 8, 0, "round_pd"},
    {X86PlainOperation::Floor, 4, 4, 0, "floor_ps"},
    {X86PlainOperation::Floor, 8, 8, 0, "floor_pd"},
    {X86PlainOperation::Ceil, 4, 4, 0, "ceil_ps"},
    {X86PlainOperation::Ceil, 8, 8, 0, "ceil_pd"},
    {X86PlainOperation::FusedMultiplyAdd, 4, 4, 0, "fmadd_ps"},
    {X86PlainOperation::FusedMultiplyAdd, 8, 8, 0, "fmadd_pd"},
    {X86PlainOperation::FusedMultiplyAdd, 4, 4, 1, "fmsub_ps"},
    {X86PlainOperation::FusedMultiplyAdd, 8, 8, 1, "fmsub_pd"},
    {X86PlainOperation::FusedMultiplyAdd, 4, 4, 2, "fnmadd_ps"},
    {X86PlainOperation::FusedMultiplyAdd, 8, 8, 2, "fnmadd_pd"},
    {X86PlainOperation::FusedMultiplyAdd, 4, 4, 3, "fnmsub_ps"},
    {X86PlainOperation::FusedMultiplyAdd, 8, 8, 3, "fnmsub_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 0, "cmpeq_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 0, "cmpeq_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 1, "cmplt_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 1, "cmplt_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 2, "cmple_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 2, "cmple_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 3, "cmpunord_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 3, "cmpunord_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 4, "cmpneq_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 4, "cmpneq_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 5, "cmpnlt_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 5, "cmpnlt_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 6, "cmpnle_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 6, "cmpnle_pd"},
    {X86PlainOperation::CompareMask, 4, 4, 7, "cmpord_ps"},
    {X86PlainOperation::CompareMask, 8, 8, 7, "cmpord_pd"},
    {X86PlainOperation::CompareMask, 4, 4, AnyPredicate, "cmp_ps"},
    {X86PlainOperation::CompareMask, 8, 8, AnyPredicate, "cmp_pd"},
};

/// \p Lanes, what the lanes of \p Reading make of the operands, as the
/// operation Intel names for all of them.
Value namedLanes(ValueGraph &Values, const X86PlainFloating &Reading,
                 Value Lanes, Value Left, Value Right, Value Addend) {
  uint8_t Form = 0;
  Value A = Right, B = NoValue, C = NoValue;
  switch (Reading.Operation) {
  case X86PlainOperation::Add:
  case X86PlainOperation::Subtract:
  case X86PlainOperation::Multiply:
  case X86PlainOperation::Divide:
  case X86PlainOperation::Minimum:
  case X86PlainOperation::Maximum:
    A = Left;
    B = Right;
    break;
  case X86PlainOperation::FusedMultiplyAdd:
    Form = Reading.NegatesProduct * 2 + Reading.SubtractsAddend;
    A = Left;
    B = Right;
    C = Addend;
    break;
  case X86PlainOperation::CompareMask:
    A = Left;
    B = Right;
    // SSE's functions, one for each of the first eight predicates, are of
    // its registers.
    if (Reading.Predicate < 8 && Values.node(Lanes).Size == 16) {
      Form = static_cast<uint8_t>(Reading.Predicate);
    } else {
      Form = AnyPredicate;
      C = Values.constant(Reading.Predicate, 4);
    }
    break;
  case X86PlainOperation::RoundEven:
    // To the nearest, without raising the precision exception.
    B = Values.constant(8, 4);
    break;
  default:
    break;
  }
  const unsigned OperandBytes = Values.node(Right).Size / Reading.Lanes;
  const unsigned ResultBytes =
      Reading.ResultBytes ? Reading.ResultBytes : OperandBytes;
  for (const PackedOperation &Row : PackedOperations)
    if (Row.Operation == Reading.Operation &&
        Row.OperandBytes == OperandBytes && Row.ResultBytes == ResultBytes &&
        Row.Form == Form)
      return Values.named(
          static_cast<uint8_t>(&Row - std::begin(PackedOperations) + 1), Lanes,
          A, B, C);
  return Lanes;
}

/// What the names of Intel's functions on registers of \p Bytes start with.
std::string registerName(unsigned Bytes) {
  return Bytes > 32 ? "_mm512_" : Bytes > 16 ? "_mm256_" : "_mm_";
}

/// What Intel calls \p Op, between the register's width and the element's.
const char *nameOfElementOperation(const ElementOperation &Op) {
  switch (Op.Does) {
  case ElementOperation::Each:
    switch (Op.Opcode) {
    case NdOp::INT_ADD:
      return "add_";
    case NdOp::INT_SUB:
      return "sub_";
    case NdOp::INT_MULT:
      return "mullo_";
    case NdOp::INT_LEFT:
      return "slli_";
    case NdOp::INT_RIGHT:
      return "srli_";
    case NdOp::INT_ASHR:
      return "srai_";
    default:
      llvm_unreachable("no operation on elements has this opcode");
    }
  case ElementOperation::Equal:
    return "cmpeq_";
  case ElementOperation::Greater:
    return "cmpgt_";
  case ElementOperation::Least:
    return "min_";
  case ElementOperation::Greatest:
    return "max_";
  case ElementOperation::Signs:
    return "maskz_set1_";
  case ElementOperation::Ones:
    return "movm_";
  case ElementOperation::Kept:
    return "maskz_mov_";
  case ElementOperation::Merged:
    return "mask_mov_";
  case ElementOperation::Low:
    return "unpacklo_";
  case ElementOperation::High:
    return "unpackhi_";
  case ElementOperation::Shuffled:
    return "shuffle_";
  case ElementOperation::Halves:
    return "mul_";
  case ElementOperation::Compared:
    switch (Op.Opcode) {
    case NdOp::INT_EQUAL:
      return "cmpeq_";
    case NdOp::INT_NOTEQUAL:
      return "cmpneq_";
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
      return "cmplt_";
    default:
      return "cmple_";
    }
  case ElementOperation::Tested:
    return Op.Opcode == NdOp::INT_EQUAL ? "testn_" : "test_";
  case ElementOperation::Gathered:
  case ElementOperation::Repeated:
    break;
  }
  llvm_unreachable("covered switch");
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

std::string neverd::fast::nameOfX86Operation(uint8_t Name, unsigned Bytes) {
  const std::string Register = registerName(Bytes);
  if (!(Name & ValueGraph::ElementNames))
    return Register + PackedOperations[Name - 1].Name;
  const uint8_t Code = Name & ~ValueGraph::ElementNames;
  const ElementOperation &Op = elementOperation(Code);
  // SSE and AVX have a mask of three of the widths of an element, two of them
  // named for the floating numbers of that width; AVX-512 has the others.
  if (Op.Does == ElementOperation::Gathered) {
    if (Bytes <= 32 && elementBytes(Code) != 2)
      return Register + (elementBytes(Code) == 1   ? "movemask_epi8"
                         : elementBytes(Code) == 4 ? "movemask_ps"
                                                   : "movemask_pd");
    return Register + "movepi" + std::to_string(elementBytes(Code) * 8) +
           "_mask";
  }
  // Only the least and the greatest of two, the product of halves and what is
  // less than another differ by how the numbers are read.
  const bool Unsigned = Op.Opcode == NdOp::INT_LESS ||
                        Op.Opcode == NdOp::INT_LESSEQUAL ||
                        Op.Opcode == NdOp::INT_ZEXT;
  const unsigned Read = Op.Does == ElementOperation::Halves
                            ? elementBytes(Code) / 2
                            : elementBytes(Code);
  return Register + nameOfElementOperation(Op) + (Unsigned ? "epu" : "epi") +
         std::to_string(Read * 8) + (Op.makesMask() ? "_mask" : "");
}

std::string neverd::fast::nameOfX86Repeated(unsigned ElementBytes,
                                            bool Floating, unsigned Bytes) {
  const std::string Register = registerName(Bytes);
  if (ElementBytes == 32)
    return Register + "broadcast_i64x4";
  if (ElementBytes == 16)
    return Register + (Bytes > 32 ? "broadcast_i32x4" : "broadcastsi128_si256");
  if (Floating)
    return Register + (ElementBytes == 4 ? "set1_ps" : "set1_pd");
  // Below AVX-512 the name without a letter after it is the one that took a
  // register of MMX.
  return Register + "set1_epi" + std::to_string(ElementBytes * 8) +
         (ElementBytes == 8 && Bytes <= 32 ? "x" : "");
}

MaskedMemory neverd::fast::readsX86Masked(uint64_t Which) {
  switch (static_cast<Intrinsic>(Which)) {
  case Intrinsic::MaskedLoadB:
    return {1, false};
  case Intrinsic::MaskedLoadW:
    return {2, false};
  case Intrinsic::MaskedLoadD:
    return {4, false};
  case Intrinsic::MaskedLoadQ:
    return {8, false};
  case Intrinsic::MaskedStoreB:
    return {1, true};
  case Intrinsic::MaskedStoreW:
    return {2, true};
  case Intrinsic::MaskedStoreD:
    return {4, true};
  case Intrinsic::MaskedStoreQ:
    return {8, true};
  default:
    return {};
  }
}

std::string neverd::fast::nameOfX86Masked(MaskedMemory Access, unsigned Bytes,
                                          bool ByBits) {
  // AVX has them for elements of four and eight bytes, AVX-512 for all.
  if (!ByBits && (Access.ElementBytes < 4 || Bytes > 32))
    return {};
  return registerName(Bytes) +
         (ByBits ? Access.Writes ? "mask_storeu_epi" : "maskz_loadu_epi"
          : Access.Writes ? "maskstore_epi"
                          : "maskload_epi") +
         std::to_string(Access.ElementBytes * 8);
}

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
  // The low number of a register in both its halves.
  if (Id == Intrinsic::Movddup && Use.OutputBytes == 16 &&
      Use.Operands.size() == 1) {
    const Value Low = Values.bytes(Use.Operands[0], 0, 8);
    return Is(Values.joined(Low, Low));
  }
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
  // The low or the high elements of two registers, in turn. Two equal ones
  // spread one number over a register, whose low lane alone is read later.
  if (Id == Intrinsic::Unpcklps || Id == Intrinsic::Unpckhps ||
      Id == Intrinsic::Unpcklpd || Id == Intrinsic::Unpckhpd) {
    constexpr unsigned Whole = 16;
    if (Use.Operands.size() != 2 || Use.OutputBytes != Whole ||
        Values.node(Use.Operands[0]).Size != Whole ||
        Values.node(Use.Operands[1]).Size != Whole)
      return Meaning;
    const bool High = Id == Intrinsic::Unpckhps || Id == Intrinsic::Unpckhpd;
    const bool Double = Id == Intrinsic::Unpcklpd || Id == Intrinsic::Unpckhpd;
    const unsigned Bytes = Double ? 8 : 4;
    const auto Pair = [&](unsigned Lane) {
      const unsigned At = (High ? Whole / 2 : 0) + Lane * Bytes;
      const Value First = Values.bytes(Use.Operands[0], At, Bytes);
      return Values.joined(Values.bytes(Use.Operands[1], At, Bytes), First);
    };
    if (Double)
      return Is(Pair(0));
    const Value Low = Pair(0);
    return Is(Values.joined(Pair(1), Low));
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
  Value Addend = Operand(Reading->Addend);
  if (Reading->Address) {
    // What the memory operand holds, read at the instruction's place.
    const Value Address = Operand(Reading->Address);
    if (!Use.Load || Address == NoValue)
      return Meaning;
    (Reading->readsAddendFromMemory() ? Addend : Right) =
        Use.Load(Use.LoadContext, Address, Reading->MemoryBytes, Use.Space);
  }
  // The operands of one lane.
  const unsigned Lanes = Reading->Lanes;
  const unsigned Bytes = Width(Right) / Lanes;
  if ((Bytes != 4 && Bytes != 8) || Width(Right) != Bytes * Lanes ||
      (Reading->OperandBytes && Bytes != Reading->OperandBytes) ||
      (Reading->Left && Width(Left) != Width(Right)) ||
      (Reading->Operation == X86PlainOperation::FusedMultiplyAdd &&
       Width(Addend) != Width(Right)))
    return Meaning;
  llvm::SmallVector<Value, 8> Parts;
  for (unsigned Lane = 0; Lane < Lanes; ++Lane) {
    const auto Of = [&](Value V) {
      return V == NoValue ? V : Values.bytes(V, Lane * Bytes, Bytes);
    };
    Parts.push_back(
        laneValue(Values, *Reading, Of(Left), Of(Right), Of(Addend), Bytes));
  }
  // Neighbours are joined first: each half of a register is a value.
  for (; Parts.size() > 1; Parts.truncate(Parts.size() / 2))
    for (size_t I = 0; I < Parts.size() / 2; ++I)
      Parts[I] = Values.joined(Parts[2 * I + 1], Parts[2 * I]);
  Value Number = Values.zeroExtended(Parts.front(),
                                     Width(Parts.front()) + Reading->ZeroBytes);
  if (Lanes > 1)
    Number = namedLanes(Values, *Reading, Number, Left, Right, Addend);
  // The number below the MXCSR value the instruction gives back.
  if (Use.OutputBytes != Width(Number) + 4)
    return Meaning;
  if (Reading->Alignment > 1) {
    Meaning.Aligned = Operand(Reading->Address);
    Meaning.Alignment = static_cast<uint8_t>(Reading->Alignment);
  }
  return Is(Values.operation(NdOp::CONCAT, Use.OutputBytes, Plain, Number));
}
