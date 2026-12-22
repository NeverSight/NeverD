//===- SPARCLifter.cpp - SPARC integer semantics --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lift the integer instructions of SPARC V8 and V9 from their words. A
/// register is r0 to r31 as the window names it: %g0-%g7, %o0-%o7, %l0-%l7
/// and %i0-%i7, with %g0 always zero. Floating point, the alternate address
/// spaces, the tagged and multiply-step instructions, traps and atomic
/// memory are not modeled: an instruction of theirs refuses its function.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/SPARC/SPARCLifter.h"

#include "../IntegerLiftState.h"

#include "neverd/decode/Decoder.h"
#include "neverd/lift/IntegerRegisters.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <optional>

namespace neverd::sparc {
namespace {
using llvm::SignExtend64;
namespace cc = integerreg::sparc;

constexpr unsigned O0 = 8, O7 = 15, I0 = 24, I7 = 31;

uint32_t word(const cs_insn &I) {
  return llvm::support::endian::read32be(I.bytes);
}

unsigned field(uint32_t W, unsigned Shift, unsigned Bits) {
  return (W >> Shift) & ((1u << Bits) - 1);
}

bool wide(Arch A) { return A == Arch::SPARC64; }

va_t atWidth(Arch A, va_t Value) { return wide(A) ? Value : uint32_t(Value); }

/// The destination of a PC-relative transfer whose word displacement is the
/// low \p Bits bits of \p W.
va_t relative(Arch A, uint32_t W, unsigned Bits, va_t PC) {
  return atWidth(
      A, PC + SignExtend64(uint64_t(W & ((1u << Bits) - 1)) << 2, Bits + 2));
}

struct State : IntegerLiftState {
  using IntegerLiftState::IntegerLiftState;
  NdVar read(unsigned R) { return R ? reg(R) : imm(0); }
  void write(unsigned R, const NdVar &V, bool Signed = false) {
    if (R)
      emit(NdOp::COPY, reg(R), {resize(V, Width, Signed)});
  }
  NdVar flag(uint64_t Codes, uint64_t Bit) {
    return NdVar::reg(Codes + Bit, 1);
  }
  void setFlag(uint64_t Codes, uint64_t Bit, const NdVar &V) {
    emit(NdOp::COPY, flag(Codes, Bit), {V});
  }
  /// The second operand: a 13-bit signed immediate or rs2.
  NdVar second(uint32_t W) {
    return field(W, 13, 1) ? imm(SignExtend64<13>(W & 0x1fff))
                           : read(field(W, 0, 5));
  }
};

/// The condition codes \p Codes (icc or xcc) of \p Result, a value of
/// \p Bytes bytes, computed by \p Op from \p A and \p B: carry and overflow
/// of an addition or subtraction, cleared for anything else.
void setCodes(State &S, uint64_t Codes, unsigned Bytes, NdOp Op, NdVar A,
              NdVar B, NdVar Result) {
  A = S.resize(A, Bytes);
  B = S.resize(B, Bytes);
  // A sum or difference of the codes' width is that of the operands cut to
  // it: the sign of a difference against its borrow is then their order.
  Result = Op == NdOp::INT_ADD || Op == NdOp::INT_SUB ? S.op(Op, A, B)
                                                      : S.resize(Result, Bytes);
  const NdVar Zero = NdVar::scalar(0, Bytes);
  S.setFlag(Codes, cc::N, S.op(NdOp::INT_SLESS, Result, Zero, 1));
  S.setFlag(Codes, cc::Z, S.op(NdOp::INT_EQUAL, Result, Zero, 1));
  if (Op == NdOp::INT_ADD) {
    S.setFlag(Codes, cc::V, S.op(NdOp::INT_SOVF, A, B, 1));
    S.setFlag(Codes, cc::C, S.op(NdOp::INT_CARRY, A, B, 1));
  } else if (Op == NdOp::INT_SUB) {
    S.setFlag(Codes, cc::V, S.op(NdOp::INT_SBOR, A, B, 1));
    S.setFlag(Codes, cc::C, S.op(NdOp::INT_LESS, A, B, 1));
  } else {
    S.setFlag(Codes, cc::V, NdVar::scalar(0, 1));
    S.setFlag(Codes, cc::C, NdVar::scalar(0, 1));
  }
}

/// The condition codes \p Codes of `addxcc` (\p Add) or `subxcc`, which add
/// or subtract the carry \p Carry too, at \p Bytes bytes: the carry or borrow
/// out of either step, and the overflow of the whole.
void setCarryCodes(State &S, uint64_t Codes, unsigned Bytes, bool Add, NdVar A,
                   NdVar B, NdVar Carry) {
  A = S.resize(A, Bytes);
  B = S.resize(B, Bytes);
  Carry = S.resize(Carry, Bytes);
  const NdOp Step = Add ? NdOp::INT_ADD : NdOp::INT_SUB;
  const NdVar First = S.op(Step, A, B);
  const NdVar Result = S.op(Step, First, Carry);
  const NdVar Zero = NdVar::scalar(0, Bytes);
  S.setFlag(Codes, cc::N, S.op(NdOp::INT_SLESS, Result, Zero, 1));
  S.setFlag(Codes, cc::Z, S.op(NdOp::INT_EQUAL, Result, Zero, 1));
  // An addition overflows where both operands have one sign and the result
  // the other; a subtraction where the operands' signs differ and the
  // result's is not the first operand's.
  NdVar Signs = S.op(NdOp::INT_XOR, A, B);
  if (Add)
    Signs = S.op(NdOp::INT_NOT, Signs);
  S.setFlag(Codes, cc::V,
            S.op(NdOp::INT_SLESS,
                 S.op(NdOp::INT_AND, Signs, S.op(NdOp::INT_XOR, A, Result)),
                 Zero, 1));
  S.setFlag(Codes, cc::C,
            Add ? S.op(NdOp::BOOL_OR, S.op(NdOp::INT_CARRY, A, B, 1),
                       S.op(NdOp::INT_CARRY, First, Carry, 1), 1)
                : S.op(NdOp::BOOL_OR, S.op(NdOp::INT_LESS, A, B, 1),
                       S.op(NdOp::INT_LESS, First, Carry, 1), 1));
}

/// The condition \p Cond (as Bicc and BPcc number it) of the codes \p Codes.
std::optional<NdVar> condition(State &S, uint64_t Codes, unsigned Cond) {
  const auto Not = [&](NdVar V) {
    NdVar Out = S.makeTemp(1);
    S.emit(NdOp::BOOL_NOT, Out, {V});
    return Out;
  };
  const NdVar N = S.flag(Codes, cc::N), Z = S.flag(Codes, cc::Z),
              V = S.flag(Codes, cc::V), C = S.flag(Codes, cc::C);
  // N != V is the signed order of a comparison, as SF != OF is.
  const auto Less = [&] { return S.op(NdOp::INT_NOTEQUAL, N, V, 1); };
  NdVar Holds;
  switch (Cond & 7) {
  case 0:
    return std::nullopt;
  case 1:
    Holds = Z;
    break;
  case 2:
    Holds = S.op(NdOp::BOOL_OR, Z, Less(), 1);
    break;
  case 3:
    Holds = Less();
    break;
  case 4:
    Holds = S.op(NdOp::BOOL_OR, C, Z, 1);
    break;
  case 5:
    Holds = C;
    break;
  case 6:
    Holds = N;
    break;
  default:
    Holds = V;
    break;
  }
  return Cond & 8 ? Not(Holds) : Holds;
}

/// The condition of a branch or move on a register's value.
std::optional<NdVar> registerCondition(State &S, unsigned Rcond, NdVar X) {
  const NdVar Zero = S.imm(0);
  switch (Rcond) {
  case 1:
    return S.op(NdOp::INT_EQUAL, X, Zero, 1);
  case 2:
    return S.op(NdOp::INT_SLESSEQUAL, X, Zero, 1);
  case 3:
    return S.op(NdOp::INT_SLESS, X, Zero, 1);
  case 5:
    return S.op(NdOp::INT_NOTEQUAL, X, Zero, 1);
  case 6:
    return S.op(NdOp::INT_SLESS, Zero, X, 1);
  case 7:
    return S.op(NdOp::INT_SLESSEQUAL, Zero, X, 1);
  default:
    return std::nullopt;
  }
}

/// The codes a BPcc or MOVcc names by cc1:cc0, or none for the floating ones
/// and for xcc on a 32-bit target.
std::optional<uint64_t> integerCodes(Arch A, unsigned CC) {
  if (CC == 0)
    return cc::ICC;
  if (CC == 2 && wide(A))
    return cc::XCC;
  return std::nullopt;
}

/// The window's outgoing registers become its incoming ones (`save`), or the
/// other way round (`restore`).
void shiftWindow(State &S, bool Save) {
  for (unsigned K = 0; K < 8; ++K) {
    const unsigned From = Save ? O0 + K : I0 + K;
    const unsigned To = Save ? I0 + K : O0 + K;
    S.emit(NdOp::COPY, S.reg(To), {S.reg(From)});
  }
}

bool arithmetic(Arch A, State &S, uint32_t W) {
  const unsigned Rd = field(W, 25, 5), Op3 = field(W, 19, 6),
                 Rs1 = field(W, 14, 5);
  const NdVar X = S.read(Rs1);
  const bool Codes = Op3 >= 0x10 && Op3 < 0x20;
  const unsigned Base = Op3 & 0x0f;
  if (Op3 < 0x20) {
    NdVar Y = S.second(W);
    // `mov` and `clr` are `or` from %g0: the second operand as it is.
    if (!Codes && Base == 0x2 && Rs1 == 0) {
      S.write(Rd, Y);
      return true;
    }
    NdVar Result;
    NdOp Kind = NdOp::NOP;
    switch (Base) {
    case 0x0:
      Result = S.op(NdOp::INT_ADD, X, Y);
      Kind = NdOp::INT_ADD;
      break;
    case 0x1:
      Result = S.op(NdOp::INT_AND, X, Y);
      break;
    case 0x2:
      Result = S.op(NdOp::INT_OR, X, Y);
      break;
    case 0x3:
      Result = S.op(NdOp::INT_XOR, X, Y);
      break;
    case 0x4:
      Result = S.op(NdOp::INT_SUB, X, Y);
      Kind = NdOp::INT_SUB;
      break;
    case 0x5:
      Result = S.op(NdOp::INT_AND, X, S.op(NdOp::INT_NOT, Y));
      break;
    case 0x6:
      Result = S.op(NdOp::INT_OR, X, S.op(NdOp::INT_NOT, Y));
      break;
    case 0x7:
      Result = S.op(NdOp::INT_NOT, S.op(NdOp::INT_XOR, X, Y));
      break;
    case 0x8:
    case 0xc: {
      // ADDX and SUBX add or subtract icc's carry too, which they read
      // before they set the codes.
      const bool Add = Base == 0x8;
      const NdVar Carry = S.makeTemp(S.Width);
      S.emit(NdOp::COPY, Carry, {S.resize(S.flag(cc::ICC, cc::C), S.Width)});
      Result = S.op(Add ? NdOp::INT_ADD : NdOp::INT_SUB,
                    S.op(Add ? NdOp::INT_ADD : NdOp::INT_SUB, X, Y), Carry);
      if (Codes) {
        setCarryCodes(S, cc::ICC, 4, Add, X, Y, Carry);
        if (wide(A))
          setCarryCodes(S, cc::XCC, 8, Add, X, Y, Carry);
      }
      S.write(Rd, Result);
      return true;
    }
    case 0x9:
      if (Codes || !wide(A))
        return false;
      Result = S.op(NdOp::INT_MULT, X, Y);
      break;
    case 0xa:
    case 0xb: {
      // UMUL and SMUL multiply the low words; Y takes the product's high
      // word, and on V9 rd the whole product.
      const bool Signed = Base == 0xb;
      const NdVar Product =
          S.op(NdOp::INT_MULT, S.resize(S.resize(X, 4), 8, Signed),
               S.resize(S.resize(Y, 4), 8, Signed));
      NdVar High = S.makeTemp(4);
      S.emit(NdOp::SUBBYTES, High, {Product, NdVar::scalar(4, 4)});
      S.emit(NdOp::COPY, NdVar::reg(cc::Y, S.Width), {S.resize(High, S.Width)});
      // The low word is the product of the low words, whatever their sign.
      Result = wide(A) ? Product
                       : S.op(NdOp::INT_MULT, S.resize(X, 4), S.resize(Y, 4));
      if (Codes) {
        setCodes(S, cc::ICC, 4, NdOp::NOP, X, Y, Result);
        if (wide(A))
          setCodes(S, cc::XCC, 8, NdOp::NOP, X, Y, Result);
      }
      S.write(Rd, Result);
      return true;
    }
    case 0xd:
      if (Codes || !wide(A))
        return false;
      Result = S.op(NdOp::INT_DIV, X, Y);
      break;
    default: {
      // UDIV and SDIV divide Y:rs1 by the low word of the second operand and
      // give back the quotient's word, the largest of its sign where it does
      // not fit; their codes are left unmodeled.
      if (Codes)
        return false;
      const bool Signed = Base == 0xf;
      NdVar Dividend = S.makeTemp(8);
      S.emit(NdOp::CONCAT, Dividend,
             {S.resize(NdVar::reg(cc::Y, S.Width), 4), S.resize(X, 4)});
      const NdVar Divisor = S.resize(S.resize(Y, 4), 8, Signed);
      const NdVar Quotient =
          S.op(Signed ? NdOp::INT_SDIV : NdOp::INT_DIV, Dividend, Divisor);
      const NdVar Most = NdVar::scalar(Signed ? 0x7fffffffu : 0xffffffffu, 8);
      NdVar Word = S.select(
          S.op(Signed ? NdOp::INT_SLESS : NdOp::INT_LESS, Most, Quotient, 1),
          Most, Quotient);
      if (Signed) {
        const NdVar Least = NdVar::scalar(uint64_t(-int64_t(0x80000000)), 8);
        Word = S.select(S.op(NdOp::INT_SLESS, Quotient, Least, 1), Least, Word);
      }
      S.write(Rd, S.resize(Word, 4), Signed);
      return true;
    }
    }
    if (Codes) {
      setCodes(S, cc::ICC, 4, Kind, X, Y, Result);
      if (wide(A))
        setCodes(S, cc::XCC, 8, Kind, X, Y, Result);
    }
    S.write(Rd, Result);
    return true;
  }
  switch (Op3) {
  case 0x25:
  case 0x26:
  case 0x27: {
    // SLL, SRL, SRA; with bit 12 set on V9, their 64-bit forms.
    const bool Extended = field(W, 12, 1);
    if (Extended && !wide(A))
      return false;
    const unsigned CountBits = Extended ? 6 : 5;
    NdVar Count = field(W, 13, 1) ? S.imm(field(W, 0, CountBits))
                                  : S.op(NdOp::INT_AND, S.read(field(W, 0, 5)),
                                         S.imm((1u << CountBits) - 1));
    if (Op3 == 0x25 || Extended) {
      S.write(Rd, S.op(Op3 == 0x25   ? NdOp::INT_LEFT
                       : Op3 == 0x26 ? NdOp::INT_RIGHT
                                     : NdOp::INT_ASHR,
                       X, Count));
      return true;
    }
    // The 32-bit right shifts read the low word and extend the result; by
    // nothing, they only extend it.
    const NdVar Low = S.resize(X, 4);
    if (field(W, 13, 1) && field(W, 0, 5) == 0) {
      S.write(Rd, Low, Op3 == 0x27);
      return true;
    }
    S.write(Rd,
            S.op(Op3 == 0x26 ? NdOp::INT_RIGHT : NdOp::INT_ASHR, Low,
                 S.resize(Count, 4)),
            Op3 == 0x27);
    return true;
  }
  case 0x28:
    // RDY; MEMBAR, and STBAR, which is MEMBAR #StoreStore.
    if (Rs1 == 0) {
      S.write(Rd, NdVar::reg(cc::Y, S.Width));
      return true;
    }
    if (Rs1 == 15 && Rd == 0) {
      constexpr uint64_t StoreStore = 8;
      S.emitVoidIntrinsic(
          Intrinsic::SPARCBarrier,
          {NdVar::scalar(field(W, 13, 1) ? W & 0x7f : StoreStore, 1)});
      return true;
    }
    return false;
  case 0x30:
    // WRY writes rs1 xor the second operand to Y.
    if (Rd != 0)
      return false;
    S.emit(NdOp::COPY, NdVar::reg(cc::Y, S.Width),
           {S.op(NdOp::INT_XOR, X, S.second(W))});
    return true;
  case 0x2c: {
    // MOVcc on the integer codes.
    const unsigned CC = field(W, 18, 1) << 2 | field(W, 11, 2);
    if (CC & 4) {
      const std::optional<uint64_t> Codes = integerCodes(A, CC & 3);
      if (!Codes)
        return false;
      const NdVar Value = field(W, 13, 1) ? S.imm(SignExtend64<11>(W & 0x7ff))
                                          : S.read(field(W, 0, 5));
      const std::optional<NdVar> Holds = condition(S, *Codes, field(W, 14, 4));
      const unsigned Cond = field(W, 14, 4);
      if (Cond == 8)
        S.write(Rd, Value);
      else if (Holds)
        S.write(Rd, S.select(*Holds, Value, S.read(Rd)));
      return true;
    }
    return false;
  }
  case 0x2f: {
    // MOVr.
    const std::optional<NdVar> Holds = registerCondition(S, field(W, 10, 3), X);
    if (!Holds)
      return false;
    const NdVar Value = field(W, 13, 1) ? S.imm(SignExtend64<10>(W & 0x3ff))
                                        : S.read(field(W, 0, 5));
    S.write(Rd, S.select(*Holds, Value, S.read(Rd)));
    return true;
  }
  case 0x2d:
  case 0x2e:
    if (!wide(A) || Op3 == 0x2e)
      return false;
    S.write(Rd, S.op(NdOp::INT_SDIV, X, S.second(W)));
    return true;
  case 0x3c:
  case 0x3d: {
    // SAVE and RESTORE add in the window they leave and write rd in the one
    // they enter.
    const NdVar Sum = S.op(NdOp::INT_ADD, X, S.second(W));
    shiftWindow(S, Op3 == 0x3c);
    S.write(Rd, Sum);
    return true;
  }
  default:
    return false;
  }
}

bool memory(Arch A, State &S, uint32_t W) {
  const unsigned Rd = field(W, 25, 5), Op3 = field(W, 19, 6),
                 Rs1 = field(W, 14, 5);
  // Prefetch reads nothing the program sees.
  if (Op3 == 0x2d) {
    S.emit(NdOp::NOP, {}, {});
    return true;
  }
  if (Op3 >= 0x10)
    return false;
  NdVar Address = S.op(NdOp::INT_ADD, S.read(Rs1), S.second(W));
  if (!wide(A))
    Address = S.resize(Address, 4);
  switch (Op3) {
  case 0x0:
  case 0x8:
    if (Op3 == 0x8 && !wide(A))
      return false;
    S.write(Rd, S.load(Address, 4), Op3 == 0x8);
    return true;
  case 0x1:
  case 0x9:
    S.write(Rd, S.load(Address, 1), Op3 == 0x9);
    return true;
  case 0x2:
  case 0xa:
    S.write(Rd, S.load(Address, 2), Op3 == 0xa);
    return true;
  case 0xb:
    if (!wide(A))
      return false;
    S.write(Rd, S.load(Address, 8));
    return true;
  case 0x3: {
    // LDD loads an even-odd register pair, the even one from the lower
    // address.
    if (Rd & 1)
      return false;
    S.write(Rd, S.load(Address, 4));
    S.write(Rd + 1,
            S.load(S.op(NdOp::INT_ADD, Address, NdVar::scalar(4, Address.Size)),
                   4));
    return true;
  }
  case 0x4:
  case 0x5:
  case 0x6:
  case 0xe: {
    if (Op3 == 0xe && !wide(A))
      return false;
    const uint16_t Bytes = Op3 == 0x4 ? 4 : Op3 == 0x5 ? 1 : Op3 == 0x6 ? 2 : 8;
    S.emit(NdOp::STORE, {}, {Address, S.resize(S.read(Rd), Bytes)});
    return true;
  }
  case 0x7: {
    if (Rd & 1)
      return false;
    S.emit(NdOp::STORE, {}, {Address, S.resize(S.read(Rd), 4)});
    S.emit(NdOp::STORE, {},
           {S.op(NdOp::INT_ADD, Address, NdVar::scalar(4, Address.Size)),
            S.resize(S.read(Rd + 1), 4)});
    return true;
  }
  default:
    return false;
  }
}

bool nonControl(Arch A, State &S, uint32_t W) {
  switch (W >> 30) {
  case 0: {
    const unsigned Op2 = field(W, 22, 3);
    if (Op2 != 4)
      return false;
    // SETHI, and NOP when it writes %g0.
    const unsigned Rd = field(W, 25, 5);
    if (!Rd) {
      S.emit(NdOp::NOP, {}, {});
      return true;
    }
    S.write(Rd, S.imm(uint64_t(W & 0x3fffff) << 10));
    return true;
  }
  case 2:
    return arithmetic(A, S, W);
  case 3:
    return memory(A, S, W);
  default:
    return false;
  }
}

} // namespace

bool hasDelaySlot(uint32_t W) {
  switch (W >> 30) {
  case 1:
    return true;
  case 0: {
    const unsigned Op2 = field(W, 22, 3);
    return Op2 == 1 || Op2 == 2 || Op2 == 3 || Op2 == 5 || Op2 == 6;
  }
  case 2: {
    const unsigned Op3 = field(W, 19, 6);
    return Op3 == 0x38 || Op3 == 0x39;
  }
  default:
    return false;
  }
}

IntegerControl control(Arch A, const cs_insn &I) {
  if (I.size != 4)
    return {};
  const uint32_t W = word(I);
  if (W >> 30 == 1)
    return {NdOp::CALL, relative(A, W, 30, I.address)};
  if (W >> 30 == 0) {
    const unsigned Op2 = field(W, 22, 3), Cond = field(W, 25, 4);
    if (Op2 == 2 || Op2 == 1) {
      if (Op2 == 1 && !integerCodes(A, field(W, 20, 2)))
        return {};
      const va_t Target = relative(A, W, Op2 == 2 ? 22 : 19, I.address);
      // `bn` never branches: its unit goes on past the delay slot.
      if (Cond == 0)
        return {NdOp::BRANCH, atWidth(A, I.address + 8)};
      return {Cond == 8 ? NdOp::BRANCH : NdOp::COND_BR, Target};
    }
    if (Op2 == 3) {
      const unsigned D16 = field(W, 20, 2) << 14 | (W & 0x3fff);
      return {NdOp::COND_BR, relative(A, D16, 16, I.address)};
    }
    return {};
  }
  if (W >> 30 == 2) {
    const unsigned Op3 = field(W, 19, 6), Rd = field(W, 25, 5),
                   Rs1 = field(W, 14, 5);
    const bool Immediate = field(W, 13, 1);
    const int64_t Offset = SignExtend64<13>(W & 0x1fff);
    if (Op3 == 0x39)
      return {NdOp::RETURN};
    if (Op3 != 0x38)
      return {};
    if (Rd == 0 && Immediate && Offset == 8 && (Rs1 == I7 || Rs1 == O7))
      return {NdOp::RETURN};
    if (Rd == O7)
      return {NdOp::INDIR_CALL};
    if (Rd == 0)
      return {NdOp::INDIR_BR};
  }
  return {};
}

bool lift(Arch A, const cs_insn &I, std::vector<LowOp> &Ops) {
  if (I.size != 4)
    return false;
  const uint32_t W = word(I);
  if (hasDelaySlot(W))
    return false;
  State S(I.address, I.size, Ops, wide(A) ? 8 : 4);
  const size_t Begin = Ops.size();
  if (nonControl(A, S, W))
    return true;
  Ops.resize(Begin);
  return false;
}

LowDelaySlot liftUnit(Arch A, const cs_insn &Head, const cs_insn &Slot,
                      std::vector<LowOp> &Ops) {
  const uint32_t W = Head.size == 4 ? word(Head) : 0;
  if (Head.size != 4 || Slot.size != 4 || !hasDelaySlot(W) ||
      Slot.address != Head.address + 4)
    throw UnliftedInstruction(Head.address, Head.mnemonic,
                              "invalid SPARC delayed-control unit");
  const uint32_t SlotWord = word(Slot);
  if (hasDelaySlot(SlotWord))
    throw UnliftedInstruction(Slot.address, Slot.mnemonic,
                              "transfer in a SPARC delay slot");
  const size_t Begin = Ops.size();
  State S(Head.address, Head.size, Ops, wide(A) ? 8 : 4);
  const va_t Resume = atWidth(A, Head.address + 8);
  const unsigned Op = W >> 30;
  NdVar Destination, Condition;
  NdOp Transfer = NdOp::BRANCH;
  bool Conditional = false, Annulled = false, Taken = true, Link = false;
  if (Op == 1) {
    Destination = NdVar::codeAddress(relative(A, W, 30, Head.address), S.Width);
    Transfer = NdOp::CALL;
    Link = true;
  } else if (Op == 0) {
    const unsigned Op2 = field(W, 22, 3), Cond = field(W, 25, 4);
    Annulled = field(W, 29, 1);
    if (Op2 == 1 || Op2 == 2) {
      std::optional<uint64_t> Codes = Op2 == 2
                                          ? std::optional<uint64_t>(cc::ICC)
                                          : integerCodes(A, field(W, 20, 2));
      if (!Codes)
        throw UnliftedInstruction(Head.address, Head.mnemonic,
                                  "floating SPARC condition codes");
      Destination = NdVar::codeAddress(
          relative(A, W, Op2 == 2 ? 22 : 19, Head.address), S.Width);
      if (Cond == 0) {
        Taken = false;
      } else if (Cond != 8) {
        Condition = *condition(S, *Codes, Cond);
        Conditional = true;
      }
    } else if (Op2 == 3) {
      const unsigned D16 = field(W, 20, 2) << 14 | (W & 0x3fff);
      Destination =
          NdVar::codeAddress(relative(A, D16, 16, Head.address), S.Width);
      std::optional<NdVar> Holds =
          registerCondition(S, field(W, 25, 3), S.read(field(W, 14, 5)));
      if (!Holds || field(W, 28, 1))
        throw UnliftedInstruction(Head.address, Head.mnemonic,
                                  "invalid SPARC register branch");
      Condition = *Holds;
      Conditional = true;
    } else {
      throw UnliftedInstruction(Head.address, Head.mnemonic,
                                "floating SPARC branch");
    }
  } else {
    const unsigned Op3 = field(W, 19, 6), Rd = field(W, 25, 5);
    // The destination is read before the delay slot runs.
    Destination = S.makeTemp(S.Width);
    S.emit(NdOp::COPY, Destination,
           {S.op(NdOp::INT_ADD, S.read(field(W, 14, 5)), S.second(W))});
    // V9's RETURN goes back to the caller's window as `restore` does, and
    // its slot runs there.
    if (Op3 == 0x39)
      shiftWindow(S, /*Save=*/false);
    const IntegerControl Kind = control(A, Head);
    if (Kind.Opcode == NdOp::NOP)
      throw UnliftedInstruction(Head.address, Head.mnemonic,
                                "SPARC jump that links a register");
    Transfer = Kind.Opcode;
    Link = Rd == O7;
  }
  // A call writes its own address to %o7 before the slot runs.
  if (Link)
    S.write(O7, NdVar::codeAddress(Head.address, S.Width));
  // An annulled conditional branch runs its slot only where it is taken;
  // an annulled `ba` or `bn` never runs it.
  const bool RunsSlot = !(Annulled && !Conditional);
  if (Annulled && Conditional) {
    NdVar Inverted = S.makeTemp(1);
    S.emit(NdOp::BOOL_NOT, Inverted, {Condition});
    S.emit(NdOp::COND_BR, {}, {NdVar::codeAddress(Resume, S.Width), Inverted});
  }
  LowDelaySlot Member;
  Member.Offset = 4;
  Member.Size = 4;
  Member.FirstOp = static_cast<uint32_t>(Ops.size() - Begin);
  if (RunsSlot) {
    const int HeadSequence = S.Seq;
    S.Addr = Slot.address;
    S.InsnSize = Slot.size;
    S.Seq = 0;
    if (!nonControl(A, S, SlotWord)) {
      Ops.resize(Begin);
      throw UnliftedInstruction(Slot.address, Slot.mnemonic, Slot.op_str);
    }
    S.Addr = Head.address;
    S.InsnSize = Head.size;
    S.Seq = HeadSequence;
  }
  Member.OpCount = static_cast<uint32_t>(Ops.size() - Begin - Member.FirstOp);
  // A call whose slot is `restore` enters its callee in the caller's
  // window, whose %o7 the callee returns through: it is a jump to the
  // callee, which returns for this function, as GCC's tail calls are.
  const bool TailCall = (SlotWord >> 30) == 2 && field(SlotWord, 19, 6) == 0x3d;
  if (!Taken) {
    S.emit(NdOp::BRANCH, {}, {NdVar::codeAddress(Resume, S.Width)});
  } else if ((Transfer == NdOp::CALL || Transfer == NdOp::INDIR_CALL) &&
             TailCall) {
    S.emit(Transfer == NdOp::CALL ? NdOp::BRANCH : NdOp::INDIR_BR, {},
           {Destination});
  } else if (Transfer == NdOp::CALL || Transfer == NdOp::INDIR_CALL) {
    S.emit(Transfer, S.reg(O0), {Destination});
  } else if (Transfer == NdOp::RETURN) {
    S.emit(NdOp::RETURN, {}, {Destination});
  } else if (Conditional && !Annulled) {
    S.emit(NdOp::COND_BR, {}, {Destination, Condition});
  } else {
    S.emit(Transfer == NdOp::INDIR_BR ? NdOp::INDIR_BR : NdOp::BRANCH, {},
           {Destination});
  }
  return Member;
}

} // namespace neverd::sparc
