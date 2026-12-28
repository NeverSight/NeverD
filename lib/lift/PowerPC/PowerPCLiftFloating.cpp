//===- PowerPCLiftFloating.cpp - Classic scalar floating point ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lift the scalar floating-point instructions of 32-bit PowerPC. A floating
/// register holds a double, a single in the double's format too: a load of a
/// single widens it, a store narrows it, and an operation on singles rounds
/// once to a single and widens what it gives. The operands of such an
/// operation and what such a store takes are singles, as the ISA asks.
///
/// The operations follow the control word a program starts with: they round
/// to nearest and trap nowhere. The status word FPSCR is not modelled, so a
/// form that records it in a condition field and the instructions that read
/// or write it are not lifted, and neither are the estimates, whose values
/// the processor chooses.
///
//===----------------------------------------------------------------------===//

#include "PowerPCLiftState.h"

#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"

namespace neverd::ppc {
namespace {

constexpr uint16_t DoubleBytes = 8, SingleBytes = 4, WordBytes = 4;

NdVar floating(unsigned Index) { return NdVar::reg(fpr(Index), DoubleBytes); }

/// \p V in the format of \p Bytes bytes.
NdVar converted(State &S, NdVar V, uint16_t Bytes) {
  if (V.Size == Bytes)
    return V;
  const NdVar Out = S.makeTemp(Bytes);
  S.emit(NdOp::FLOAT_FLOAT2FLOAT, Out, {V});
  return Out;
}

struct FloatingTransfer {
  uint16_t Bytes;
  bool Store;
  bool Indexed;
  bool Update;
  bool Integer = false;
};

std::optional<FloatingTransfer> floatingTransfer(uint32_t Word) {
  const unsigned Op = Word >> 26;
  switch (Op & ~1u) {
  case opcode::LFS:
    return FloatingTransfer{SingleBytes, false, false, bool(Op & 1)};
  case opcode::LFD:
    return FloatingTransfer{DoubleBytes, false, false, bool(Op & 1)};
  case opcode::STFS:
    return FloatingTransfer{SingleBytes, true, false, bool(Op & 1)};
  case opcode::STFD:
    return FloatingTransfer{DoubleBytes, true, false, bool(Op & 1)};
  default:
    break;
  }
  if (Op != opcode::X || (Word & 1))
    return std::nullopt;
  const unsigned XO = Word >> 1 & 1023;
  const bool Update = XO & opcode::IndexedUpdate;
  switch (XO & ~unsigned(opcode::IndexedUpdate)) {
  case opcode::LFSX:
    return FloatingTransfer{SingleBytes, false, true, Update};
  case opcode::LFDX:
    return FloatingTransfer{DoubleBytes, false, true, Update};
  case opcode::STFSX:
    return FloatingTransfer{SingleBytes, true, true, Update};
  case opcode::STFDX:
    return FloatingTransfer{DoubleBytes, true, true, Update};
  case opcode::STFIWX:
    if (Update)
      return std::nullopt;
    return FloatingTransfer{WordBytes, true, true, false, /*Integer=*/true};
  default:
    return std::nullopt;
  }
}

bool transfer(State &S, uint32_t Word, const FloatingTransfer &How) {
  const unsigned T = Word >> 21 & 31, RA = Word >> 16 & 31,
                 RB = Word >> 11 & 31;
  // An update of no register is no form of the instruction.
  if (How.Update && !RA)
    return false;
  const NdVar Base = RA ? S.reg(RA) : S.imm(0);
  const uint64_t Displacement = llvm::SignExtend64<16>(Word & 0xffff);
  const NdVar EA = How.Indexed ? S.op(NdOp::INT_ADD, Base, S.reg(RB))
                   : Displacement
                       ? S.op(NdOp::INT_ADD, Base, S.imm(Displacement))
                       : Base;
  if (How.Store)
    S.emit(NdOp::STORE, {},
           {EA, How.Integer ? S.resize(floating(T), WordBytes)
                            : converted(S, floating(T), How.Bytes)});
  else if (How.Bytes == DoubleBytes)
    S.emit(NdOp::LOAD, floating(T), {EA});
  else
    S.emit(NdOp::FLOAT_FLOAT2FLOAT, floating(T), {S.load(EA, How.Bytes)});
  if (How.Update)
    S.emit(NdOp::COPY, S.reg(RA), {EA});
  return true;
}

/// The A forms: one operation on up to three registers, rounded once to a
/// double or to a single.
bool arithmetic(State &S, uint32_t Word, uint16_t Bytes) {
  const unsigned T = Word >> 21 & 31, A = Word >> 16 & 31, B = Word >> 11 & 31,
                 C = Word >> 6 & 31, XO = Word >> 1 & 31;
  const auto Operand = [&](unsigned Index) {
    return converted(S, floating(Index), Bytes);
  };
  const auto Give = [&](NdOp Opcode, std::initializer_list<NdVar> Inputs) {
    if (Bytes == DoubleBytes) {
      S.emit(Opcode, floating(T), Inputs);
      return true;
    }
    const NdVar Single = S.makeTemp(Bytes);
    S.emit(Opcode, Single, Inputs);
    S.emit(NdOp::FLOAT_FLOAT2FLOAT, floating(T), {Single});
    return true;
  };
  // What the ISA reserves in a form is zero there.
  const auto Binary = [&](NdOp Opcode, unsigned Right, unsigned Reserved) {
    if (Reserved)
      return false;
    const NdVar Left = Operand(A);
    return Give(Opcode, {Left, Operand(Right)});
  };
  // A * C + B or A * C - B, rounded once, and either negated afterwards.
  const auto Fused = [&](bool Subtract, bool Negate) {
    const NdVar Left = Operand(A), Right = Operand(C);
    NdVar Addend = Operand(B);
    if (Subtract)
      Addend = S.op(NdOp::FLOAT_NEG, Addend);
    if (!Negate)
      return Give(NdOp::FLOAT_FMA, {Left, Right, Addend});
    const NdVar Sum = S.makeTemp(Bytes);
    S.emit(NdOp::FLOAT_FMA, Sum, {Left, Right, Addend});
    return Give(NdOp::FLOAT_NEG, {Sum});
  };
  switch (XO) {
  case opcode::FADD:
    return Binary(NdOp::FLOAT_ADD, B, C);
  case opcode::FSUB:
    return Binary(NdOp::FLOAT_SUB, B, C);
  case opcode::FMUL:
    return Binary(NdOp::FLOAT_MULT, C, B);
  case opcode::FDIV:
    return Binary(NdOp::FLOAT_DIV, B, C);
  case opcode::FSQRT:
    return !A && !C && Give(NdOp::FLOAT_SQRT, {Operand(B)});
  case opcode::FMADD:
    return Fused(/*Subtract=*/false, /*Negate=*/false);
  case opcode::FMSUB:
    return Fused(/*Subtract=*/true, /*Negate=*/false);
  case opcode::FNMADD:
    return Fused(/*Subtract=*/false, /*Negate=*/true);
  case opcode::FNMSUB:
    return Fused(/*Subtract=*/true, /*Negate=*/true);
  case opcode::FSEL:
    // The bits of the register chosen, whatever they are: C where A is zero
    // of either sign or above it, B where A is below it or no number.
    if (Bytes != DoubleBytes)
      return false;
    S.emit(NdOp::COPY, floating(T),
           {S.select(S.op(NdOp::FLOAT_LESSEQUAL, NdVar::scalar(0, DoubleBytes),
                          floating(A), 1),
                     floating(C), floating(B))});
    return true;
  default:
    return false;
  }
}

/// Which of below, above and equal holds, or that one is no number.
bool compare(State &S, uint32_t Word) {
  if (Word & 0x00600000)
    return false;
  const unsigned Field = (Word >> 23 & 7) * 4;
  const NdVar A = floating(Word >> 16 & 31), B = floating(Word >> 11 & 31);
  S.emit(NdOp::FLOAT_LESS, S.cr(Field + CRLT), {A, B});
  S.emit(NdOp::FLOAT_LESS, S.cr(Field + CRGT), {B, A});
  S.emit(NdOp::FLOAT_EQUAL, S.cr(Field + CREQ), {A, B});
  const NdVar NoNumber = S.makeTemp(1);
  S.emit(NdOp::FLOAT_ISNAN, NoNumber, {A});
  if (A == B) {
    S.emit(NdOp::COPY, S.cr(Field + CRSO), {NoNumber});
    return true;
  }
  const NdVar NorOther = S.makeTemp(1);
  S.emit(NdOp::FLOAT_ISNAN, NorOther, {B});
  S.emit(NdOp::BOOL_OR, S.cr(Field + CRSO), {NoNumber, NorOther});
  return true;
}

/// A signed word in the low half of the register, the nearest one there is
/// for a value beyond it and the least for what is no number.
void toWord(State &S, NdVar Result, NdVar Value, bool TowardZero) {
  if (!TowardZero)
    Value = S.op(NdOp::FLOAT_ROUNDEVEN, Value);
  const NdVar Converted = S.makeTemp(WordBytes), NoNumber = S.makeTemp(1);
  S.emit(NdOp::FLOAT_FLOAT2INT, Converted, {Value});
  S.emit(NdOp::FLOAT_ISNAN, NoNumber, {Value});
  const NdVar Number = S.select(
      NoNumber, NdVar::scalar(uint32_t(INT32_MIN), WordBytes), Converted);
  // The ISA leaves the high half to the processor: the lifted value extends
  // the word's sign there, as QEMU does.
  S.emit(NdOp::INT_SEXT, Result, {Number});
  S.UndefinedAudited = true;
  S.recordUndefinedBits(Result, WordBytes * 8, WordBytes * 8);
}

} // namespace

bool liftFloating(State &S, uint32_t Word) {
  if (S.Width != 4)
    return false;
  if (const auto How = floatingTransfer(Word))
    return transfer(S, Word, *How);
  const unsigned Op = Word >> 26;
  if ((Op != opcode::FloatDouble && Op != opcode::FloatSingle) || (Word & 1))
    return false;
  if ((Word >> 1 & 31) >= opcode::FDIV)
    return arithmetic(S, Word,
                      Op == opcode::FloatDouble ? DoubleBytes : SingleBytes);
  if (Op != opcode::FloatDouble)
    return false;
  const unsigned XO = Word >> 1 & 1023;
  if (XO == opcode::FCMPU || XO == opcode::FCMPO)
    return compare(S, Word);
  if (Word >> 16 & 31)
    return false;
  const NdVar Result = floating(Word >> 21 & 31),
              Value = floating(Word >> 11 & 31);
  switch (XO) {
  case opcode::FMR:
    S.emit(NdOp::COPY, Result, {Value});
    return true;
  case opcode::FNEG:
    S.emit(NdOp::FLOAT_NEG, Result, {Value});
    return true;
  case opcode::FABS:
    S.emit(NdOp::FLOAT_ABS, Result, {Value});
    return true;
  case opcode::FNABS:
    S.emit(NdOp::FLOAT_NEG, Result, {S.op(NdOp::FLOAT_ABS, Value)});
    return true;
  case opcode::FRSP:
    S.emit(NdOp::FLOAT_FLOAT2FLOAT, Result, {converted(S, Value, SingleBytes)});
    return true;
  case opcode::FCTIW:
  case opcode::FCTIWZ:
    toWord(S, Result, Value, XO == opcode::FCTIWZ);
    return true;
  default:
    return false;
  }
}

} // namespace neverd::ppc
