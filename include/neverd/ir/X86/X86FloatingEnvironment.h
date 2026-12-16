//===- X86FloatingEnvironment.h - x86 code and its FP environment -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where x86 code reads or sets its floating-point environment, and what a
/// scalar SSE instruction computes in a function that leaves it alone.
///
/// Each scalar SSE instruction's intrinsic carries its whole effect: its
/// operands and MXCSR go in, and its number comes out below the MXCSR it
/// leaves. A function that reads or sets the environment itself sees the
/// flags its operations raise, in their order, and keeps them that way.
///
/// In a function that does neither, such an instruction is C's operation on
/// its operands. That operation rounds as the environment the function runs
/// in says and raises the same flags there, as the C it was compiled from
/// did. The instruction's MXCSR read and write belong to that operation.
///
/// The FAST route and MedIR's source rewrite (readX86FloatingAsC) read the
/// instructions by these rules.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_X86_X86FLOATINGENVIRONMENT_H
#define NEVERD_IR_X86_X86FLOATINGENVIRONMENT_H

#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/libc/LibCFenv.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>

namespace neverd {

/// x86's floating environments: SSE's MXCSR, and x87's control word.
enum X86FloatingEnvironment : uint8_t {
  X86SSEEnvironment = 1,
  X87Environment = 2,
};

/// Whether \p Id belongs to an x87 instruction that rounds by the control
/// word as part of its own effect. Its read of the word is that effect,
/// where FNSTCW reads the word for the program.
constexpr bool x87RoundsByControlWord(Intrinsic Id) {
  return Id == Intrinsic::X87LoadConstant ||
         Id == Intrinsic::X87LoadPackedBCD ||
         Id == Intrinsic::X87StorePackedBCD;
}

/// The environments an intrinsic \p Id reads or sets for the program.
///
/// \p NumericalInstruction says the instruction it belongs to holds a
/// numerical-state intrinsic (isX86FPNumericalStateIntrinsic), whose MXCSR
/// read and write are that instruction's own. \p X87Rounding says the
/// instruction holds one that rounds by x87's control word
/// (x87RoundsByControlWord).
///
/// SSE's environment is touched by LDMXCSR, STMXCSR, and a read or write of
/// MXCSR outside a floating instruction's effect. x87's is touched by a write
/// of its control word, and by the loads, saves and resets of its
/// environment. Both are touched by the saves and restores of the whole
/// floating state.
constexpr uint8_t x86FloatingEnvironmentUse(Intrinsic Id,
                                            bool NumericalInstruction,
                                            bool X87Rounding) {
  switch (Id) {
  case Intrinsic::Ldmxcsr:
  case Intrinsic::Stmxcsr:
    return X86SSEEnvironment;
  case Intrinsic::X86ReadMXCSR:
  case Intrinsic::X86WriteMXCSR:
    return NumericalInstruction ? 0 : X86SSEEnvironment;
  case Intrinsic::X87ReadControl:
    return X87Rounding ? 0 : X87Environment;
  case Intrinsic::X87WriteControl:
  case Intrinsic::X87Fninit:
  case Intrinsic::X87Fldenv:
  case Intrinsic::X87Fldenv16:
  case Intrinsic::X87Fnstenv:
  case Intrinsic::X87Frstor:
  case Intrinsic::X87Fnsave:
    return X87Environment;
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
    return X86SSEEnvironment | X87Environment;
  default:
    return 0;
  }
}

/// Whether the routine C names \p Name reads or sets the floating
/// environment. That covers <fenv.h>'s routines (libc::kFenvFunctions),
/// MSVC's <float.h> control and status routines, and the <ieeefp.h> ones. A
/// function that calls one observes its floating operations' flags and rounding
/// in their order, as one with STMXCSR does.
inline bool isFloatingEnvironmentRoutine(llvm::StringRef Name) {
  static constexpr llvm::StringLiteral Others[] = {
      // MSVC's <float.h>.
      "_controlfp", "_controlfp_s", "_control87", "__control87_2", "_clearfp",
      "_clear87", "_statusfp", "_statusfp2", "_status87", "_fpreset", "fpreset",
      "_set_controlfp",
      // <ieeefp.h>.
      "fpgetround", "fpsetround", "fpgetmask", "fpsetmask", "fpgetsticky",
      "fpsetsticky"};
  // A versioned ELF name reads as its routine's.
  Name = Name.take_until([](char C) { return C == '@'; });
  return llvm::is_contained(Others, Name) ||
         llvm::any_of(libc::kFenvFunctions,
                      [&](const char *Fenv) { return Name == Fenv; });
}

/// The C operation a scalar SSE instruction is in a function that leaves
/// the floating environment alone.
enum class X86PlainOperation : uint8_t {
  Add,
  Subtract,
  Multiply,
  Divide,
  SquareRoot,
  /// x86's choice: the left operand where it is less than the right one,
  /// else the right one, NaNs and zeros of either sign included.
  Minimum,
  /// The left operand where it is greater than the right one, else the right
  /// one.
  Maximum,
  /// An integer converted to a float, rounded as the environment says.
  ConvertInteger,
  /// A float converted to the other format.
  ConvertFloat,
  /// A float converted to an integer toward zero. Where the integer does not
  /// hold it, the result is x86's indefinite integer
  /// (FPToIntegerPolicy::X86Indefinite).
  Truncate,
  /// The status flags of comparing the left operand with the right one, as
  /// LAHF's byte holds them: CF for less or unordered, PF for unordered, ZF
  /// for equal or unordered, and bit 1 set.
  Compare,
  RoundEven,
  Floor,
  Ceil,
  /// The element's bits all set where a comparison of the left operand with
  /// the right one holds, all clear elsewhere: CMPSS's and CMPSD's mask, its
  /// comparison the predicate's (x86ComparePredicate).
  CompareMask,
};

/// The comparison an x86 compare predicate (CMPSS's immediate, 0 to 31)
/// tests: one of these of the left operand L and the right one R, with the
/// operands swapped and the outcome negated as it says. The signaling and
/// quiet twins (P and P + 16) test the same.
struct X86ComparePredicate {
  enum class Test : uint8_t {
    Less,          // L < R
    LessEqual,     // L <= R
    Equal,         // L == R
    NotEqual,      // L != R, a NaN included
    Unordered,     // either a NaN
    LessOrGreater, // L < R || L > R
    False,
    True,
  };
  Test Holds = Test::False;
  bool Swapped = false;
  bool Negated = false;
};

constexpr X86ComparePredicate x86ComparePredicate(unsigned Predicate) {
  using T = X86ComparePredicate::Test;
  switch (Predicate & 15) {
  case 0: // EQ
    return {T::Equal};
  case 1: // LT
    return {T::Less};
  case 2: // LE
    return {T::LessEqual};
  case 3: // UNORD
    return {T::Unordered};
  case 4: // NEQ
    return {T::NotEqual};
  case 5: // NLT
    return {T::Less, false, true};
  case 6: // NLE
    return {T::LessEqual, false, true};
  case 7: // ORD
    return {T::Unordered, false, true};
  case 8: // EQ_UQ
    return {T::LessOrGreater, false, true};
  case 9: // NGE
    return {T::LessEqual, true, true};
  case 10: // NGT
    return {T::Less, true, true};
  case 11: // FALSE
    return {T::False};
  case 12: // NEQ_OQ
    return {T::LessOrGreater};
  case 13: // GE
    return {T::LessEqual, true};
  case 14: // GT
    return {T::Less, true};
  default: // TRUE
    return {T::True};
  }
}

/// How a numerical-state intrinsic reads as C's operation (x86PlainFloating).
/// Inputs are counted with the intrinsic's name as input 0.
struct X86PlainFloating {
  X86PlainOperation Operation = X86PlainOperation::Add;
  /// The left operand; 0 for a conversion or a rounding, which have none. A
  /// square root's left operand is the destination's old value, which the
  /// result does not read.
  unsigned Left = 0;
  /// The right operand, or the only one; 0 where it is read from memory.
  unsigned Right = 0;
  /// For a form that reads its right or only operand from memory: the input
  /// holding the address, and the operand's bytes. The intrinsic's
  /// MemoryAddressSpace says where the address points.
  unsigned Address = 0;
  unsigned MemoryBytes = 0;
  /// The input holding the MXCSR value the instruction reads.
  unsigned State = 0;
  /// The bytes of the number below the MXCSR the intrinsic gives back, where
  /// its controls say. A conversion's destination, a truncation's integer
  /// and a comparison's flags have them. Otherwise 0, and the operands'
  /// width is the result's.
  unsigned ResultBytes = 0;
  /// The operands' bytes where the controls say; 0 where their widths do.
  unsigned OperandBytes = 0;
  /// A mask comparison's predicate (x86ComparePredicate).
  unsigned Predicate = 0;
};

namespace x86_plain_detail {

/// The ROUND immediate's rounding: to nearest even, down or up. It is
/// nothing else where it takes MXCSR's rounding (bit 2) or sets bits beyond
/// the precision-exception mask (bit 3).
constexpr std::optional<X86PlainOperation> roundingOf(uint64_t Immediate) {
  if (Immediate & ~UINT64_C(0xb))
    return std::nullopt;
  switch (Immediate & 3) {
  case 0:
    return X86PlainOperation::RoundEven;
  case 1:
    return X86PlainOperation::Floor;
  case 2:
    return X86PlainOperation::Ceil;
  default:
    return std::nullopt;
  }
}

constexpr std::optional<X86PlainOperation> arithmeticOf(uint64_t Kind) {
  switch (static_cast<X86FPArithKind>(Kind)) {
  case X86FPArithKind::Add:
    return X86PlainOperation::Add;
  case X86FPArithKind::Subtract:
    return X86PlainOperation::Subtract;
  case X86FPArithKind::Multiply:
    return X86PlainOperation::Multiply;
  case X86FPArithKind::Divide:
    return X86PlainOperation::Divide;
  case X86FPArithKind::SquareRoot:
    return X86PlainOperation::SquareRoot;
  case X86FPArithKind::Minimum:
    return X86PlainOperation::Minimum;
  case X86FPArithKind::Maximum:
    return X86PlainOperation::Maximum;
  default:
    return std::nullopt;
  }
}

/// A scalar arithmetic control: one lane, and no fused, horizontal,
/// alternating or packed-memory form.
constexpr bool scalarArithmetic(uint64_t Control) {
  return (Control & ~UINT64_C(31)) == 0 && x86FPArithStateIsScalar(Control) &&
         (Control & 7) != unsigned(X86FPArithKind::FusedMultiplyAdd);
}

} // namespace x86_plain_detail

/// How numerical-state intrinsic \p Id with \p NumInputs inputs reads as C's
/// operation, or nullopt where it is no scalar operation C has. That covers
/// packed forms, fused multiply-adds, conversions that round by MXCSR, the
/// approximations, and malformed controls.
///
/// \p Constant(I) gives input I's value where it is a constant, as a
/// std::optional<uint64_t>. The operands' widths are left to the caller,
/// which checks them against OperandBytes and ResultBytes.
template <typename ConstantInput>
std::optional<X86PlainFloating>
x86PlainFloating(Intrinsic Id, unsigned NumInputs, ConstantInput &&Constant) {
  using namespace x86_plain_detail;
  X86PlainFloating Plain;
  switch (Id) {
  case Intrinsic::X86FPAddState:
  case Intrinsic::X86FPSubState:
  case Intrinsic::X86FPMulState:
  case Intrinsic::X86FPDivState: {
    // The operands and MXCSR.
    if (NumInputs != 4)
      return std::nullopt;
    Plain.Operation =
        *arithmeticOf(static_cast<uint64_t>(x86ScalarFPStateKind(Id)));
    Plain.Left = 1;
    Plain.Right = 2;
    Plain.State = 3;
    return Plain;
  }
  case Intrinsic::X86FPArithState:
  case Intrinsic::X86FPArithMemoryState: {
    // The control, the operands and MXCSR. A memory form reads its address
    // first, then its control, and has its left operand after them.
    const bool Memory = Id == Intrinsic::X86FPArithMemoryState;
    const std::optional<uint64_t> Control = Constant(Memory ? 2 : 1);
    if (NumInputs != 5 || !Control || !scalarArithmetic(*Control))
      return std::nullopt;
    const auto Operation = arithmeticOf(*Control & 7);
    if (!Operation)
      return std::nullopt;
    Plain.Operation = *Operation;
    Plain.OperandBytes = x86FPArithStateElementBytes(unsigned(*Control));
    Plain.State = 4;
    if (Memory) {
      Plain.Left = 3;
      Plain.Address = 1;
      Plain.MemoryBytes = Plain.OperandBytes;
    } else {
      Plain.Left = 2;
      Plain.Right = 3;
    }
    return Plain;
  }
  case Intrinsic::X86FPScalarConvertState:
  case Intrinsic::X86FPScalarConvertMemoryState: {
    // The source (its address in memory), the control and MXCSR.
    const std::optional<uint64_t> Control = Constant(2);
    if (NumInputs != 4 || !Control ||
        !x86FPScalarConvertControlIsValid(*Control))
      return std::nullopt;
    Plain.Operation = x86FPScalarConvertIsInteger(unsigned(*Control))
                          ? X86PlainOperation::ConvertInteger
                          : X86PlainOperation::ConvertFloat;
    Plain.OperandBytes = x86FPScalarConvertSourceBytes(unsigned(*Control));
    Plain.ResultBytes = x86FPScalarConvertDestinationBytes(unsigned(*Control));
    Plain.State = 3;
    if (Id == Intrinsic::X86FPScalarConvertMemoryState) {
      Plain.Address = 1;
      Plain.MemoryBytes = Plain.OperandBytes;
    } else {
      Plain.Right = 1;
    }
    return Plain;
  }
  case Intrinsic::X86FPTruncToIntState: {
    // The source, MXCSR and the integer's bytes.
    const std::optional<uint64_t> Bytes = Constant(3);
    if (NumInputs != 4 || !Bytes || (*Bytes != 4 && *Bytes != 8))
      return std::nullopt;
    Plain.Operation = X86PlainOperation::Truncate;
    Plain.Right = 1;
    Plain.State = 2;
    Plain.ResultBytes = unsigned(*Bytes);
    return Plain;
  }
  case Intrinsic::X86FPComiState:
  case Intrinsic::X86FPComiMemoryState: {
    // The control, the operands and MXCSR, the memory form's address first.
    const bool Memory = Id == Intrinsic::X86FPComiMemoryState;
    const std::optional<uint64_t> Control = Constant(Memory ? 2 : 1);
    if (NumInputs != 5 || !Control || !x86FPComiControlIsValid(*Control))
      return std::nullopt;
    Plain.Operation = X86PlainOperation::Compare;
    Plain.OperandBytes = x86FPComiElementBytes(unsigned(*Control));
    Plain.ResultBytes = 4;
    Plain.State = 4;
    if (Memory) {
      Plain.Left = 3;
      Plain.Address = 1;
      Plain.MemoryBytes = Plain.OperandBytes;
    } else {
      Plain.Left = 2;
      Plain.Right = 3;
    }
    return Plain;
  }
  case Intrinsic::X86FPRoundState:
  case Intrinsic::X86FPRoundMemoryState: {
    // The control, the source (its address in memory), the immediate and
    // MXCSR.
    const bool Memory = Id == Intrinsic::X86FPRoundMemoryState;
    const std::optional<uint64_t> Control = Constant(Memory ? 2 : 1);
    const std::optional<uint64_t> Immediate = Constant(3);
    if (NumInputs != 5 || !Control || !Immediate ||
        !x86FPRoundStateControlIsValid(*Control) ||
        !x86FPRoundStateIsScalar(unsigned(*Control)))
      return std::nullopt;
    const auto Operation = roundingOf(*Immediate);
    if (!Operation)
      return std::nullopt;
    Plain.Operation = *Operation;
    Plain.OperandBytes = x86FPRoundStateElementBytes(unsigned(*Control));
    Plain.State = 4;
    if (Memory) {
      Plain.Address = 1;
      Plain.MemoryBytes = Plain.OperandBytes;
    } else {
      Plain.Right = 2;
    }
    return Plain;
  }
  case Intrinsic::X86FPMaskCompareState:
  case Intrinsic::X86FPMaskCompareMemoryState: {
    // The control, the predicate, the operands and MXCSR; a memory form
    // reads its right operand's address first.
    const bool Memory = Id == Intrinsic::X86FPMaskCompareMemoryState;
    const std::optional<uint64_t> Control = Constant(Memory ? 2 : 1);
    const std::optional<uint64_t> Immediate = Constant(Memory ? 3 : 2);
    if (NumInputs != 6 || !Control || !Immediate || *Control >= 8 ||
        !x86FPMaskCompareIsScalar(unsigned(*Control)))
      return std::nullopt;
    Plain.Operation = X86PlainOperation::CompareMask;
    Plain.Predicate =
        x86FPMaskComparePredicate(unsigned(*Control), unsigned(*Immediate));
    Plain.OperandBytes = x86FPMaskCompareElementBytes(unsigned(*Control));
    Plain.ResultBytes = Plain.OperandBytes;
    Plain.State = 5;
    if (Memory) {
      Plain.Left = 4;
      Plain.Address = 1;
      Plain.MemoryBytes = Plain.OperandBytes;
    } else {
      Plain.Left = 3;
      Plain.Right = 4;
    }
    return Plain;
  }
  default:
    return std::nullopt;
  }
}

} // namespace neverd

#endif // NEVERD_IR_X86_X86FLOATINGENVIRONMENT_H
