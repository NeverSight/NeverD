//===- XtensaLifter.cpp - Xtensa integer semantics ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lift Xtensa's core integer instructions from their bytes: capstone names
/// the instruction, and its fields are read from the encoding the ISA
/// defines for it. Registers are a0-a15 as the current window names them;
/// a1 is the stack pointer. The windowed ABI's calls of four and twelve, the
/// zero-overhead loops, Boolean and floating instructions, MAC16, atomics
/// and the special registers beyond SAR are not modeled: an instruction of
/// theirs refuses its function, as does a call or return of the other ABI.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/Xtensa/XtensaLifter.h"

#include "../IntegerLiftState.h"

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/IntegerRegisters.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <capstone/xtensa.h>
#include <iterator>
#include <optional>

namespace neverd::xtensa {
namespace {
using llvm::SignExtend64;
namespace xr = integerreg::xtensa;

/// The instruction's bytes as one little-endian number.
uint32_t encoding(const cs_insn &I) {
  uint32_t W = 0;
  for (unsigned K = 0; K < I.size && K < 3; ++K)
    W |= uint32_t(I.bytes[K]) << (8 * K);
  return W;
}

unsigned field(uint32_t W, unsigned Shift, unsigned Bits) {
  return (W >> Shift) & ((1u << Bits) - 1);
}

// The fields of the three-byte formats, and of the two-byte ones' low four.
unsigned fieldT(uint32_t W) { return field(W, 4, 4); }
unsigned fieldS(uint32_t W) { return field(W, 8, 4); }
unsigned fieldR(uint32_t W) { return field(W, 12, 4); }
unsigned fieldOp1(uint32_t W) { return field(W, 16, 4); }
unsigned fieldOp2(uint32_t W) { return field(W, 20, 4); }
int64_t imm8(uint32_t W) { return SignExtend64<8>(field(W, 16, 8)); }

/// The constants the B4CONST and B4CONSTU tables give an immediate branch.
constexpr int32_t B4Const[16] = {-1, 1,  2,  3,  4,  5,  6,   7,
                                 8,  10, 12, 16, 32, 64, 128, 256};
constexpr uint32_t B4ConstU[16] = {32768, 65536, 2,  3,  4,  5,  6,   7,
                                   8,     10,    12, 16, 32, 64, 128, 256};

bool windowed(Arch A) { return A == Arch::XTENSA; }

/// The instruction a density option's two-byte form stands for: the fields
/// it reads are then told apart by the instruction's size.
unsigned canonical(unsigned Id) {
  switch (Id) {
  case XTENSA_INS_ADD_N:
    return XTENSA_INS_ADD;
  case XTENSA_INS_ADDI_N:
    return XTENSA_INS_ADDI;
  case XTENSA_INS_MOVI_N:
    return XTENSA_INS_MOVI;
  case XTENSA_INS_L32I_N:
    return XTENSA_INS_L32I;
  case XTENSA_INS_S32I_N:
    return XTENSA_INS_S32I;
  case XTENSA_INS_RET_N:
    return XTENSA_INS_RET;
  case XTENSA_INS_RETW_N:
    return XTENSA_INS_RETW;
  default:
    return Id;
  }
}

/// The destination of a branch whose signed offset is \p Offset.
va_t branchTarget(va_t PC, int64_t Offset) { return uint32_t(PC + 4 + Offset); }

/// The destination of a CALLn: word-aligned, past the call's word.
va_t callTarget(va_t PC, uint32_t W) {
  return uint32_t((PC & ~va_t(3)) + (SignExtend64<18>(W >> 6) << 2) + 4);
}

/// The window rotation a CALLn or CALLXn asks for, in registers.
unsigned callIncrement(uint32_t W) { return 4 * field(W, 4, 2); }

struct State : IntegerLiftState {
  using IntegerLiftState::IntegerLiftState;
  NdVar read(unsigned R) { return reg(R); }
  void write(unsigned R, const NdVar &V, bool Signed = false) {
    emit(NdOp::COPY, reg(R), {resize(V, Width, Signed)});
  }
  NdVar special(uint64_t Offset) { return NdVar::reg(Offset, 4); }
};

/// The windowed ABI's rotation by eight. `entry` sets the caller's a0-a7
/// aside, where the callee cannot name them, and gives the callee's a0-a7
/// the caller's a8-a15; `retw` gives those back and shows the caller's own
/// again.
void rotate(State &S, bool Entry) {
  for (unsigned K = 0; K < 8; ++K) {
    if (Entry)
      S.emit(NdOp::COPY, S.special(xr::caller(K)), {S.reg(K)});
    S.emit(NdOp::COPY, S.reg(Entry ? K : 8 + K), {S.reg(Entry ? 8 + K : K)});
  }
  if (!Entry)
    for (unsigned K = 0; K < 8; ++K)
      S.emit(NdOp::COPY, S.reg(K), {S.special(xr::caller(K))});
}

std::optional<NdVar> branchCondition(State &S, unsigned Id, uint32_t W) {
  const NdVar As = S.read(fieldS(W)), At = S.read(fieldT(W));
  const NdVar Zero = S.imm(0);
  const auto Bit = [&](NdVar Index) {
    NdVar Mask =
        S.op(NdOp::INT_LEFT, S.imm(1), S.op(NdOp::INT_AND, Index, S.imm(31)));
    return S.op(NdOp::INT_AND, As, Mask);
  };
  const unsigned R = fieldR(W);
  switch (Id) {
  case XTENSA_INS_BEQ:
    return S.op(NdOp::INT_EQUAL, As, At, 1);
  case XTENSA_INS_BNE:
    return S.op(NdOp::INT_NOTEQUAL, As, At, 1);
  case XTENSA_INS_BLT:
    return S.op(NdOp::INT_SLESS, As, At, 1);
  case XTENSA_INS_BGE:
    return S.op(NdOp::INT_SLESSEQUAL, At, As, 1);
  case XTENSA_INS_BLTU:
    return S.op(NdOp::INT_LESS, As, At, 1);
  case XTENSA_INS_BGEU:
    return S.op(NdOp::INT_LESSEQUAL, At, As, 1);
  case XTENSA_INS_BEQI:
    return S.op(NdOp::INT_EQUAL, As, S.imm(uint32_t(B4Const[R])), 1);
  case XTENSA_INS_BNEI:
    return S.op(NdOp::INT_NOTEQUAL, As, S.imm(uint32_t(B4Const[R])), 1);
  case XTENSA_INS_BLTI:
    return S.op(NdOp::INT_SLESS, As, S.imm(uint32_t(B4Const[R])), 1);
  case XTENSA_INS_BGEI:
    return S.op(NdOp::INT_SLESSEQUAL, S.imm(uint32_t(B4Const[R])), As, 1);
  case XTENSA_INS_BLTUI:
    return S.op(NdOp::INT_LESS, As, S.imm(B4ConstU[R]), 1);
  case XTENSA_INS_BGEUI:
    return S.op(NdOp::INT_LESSEQUAL, S.imm(B4ConstU[R]), As, 1);
  case XTENSA_INS_BEQZ:
    return S.op(NdOp::INT_EQUAL, As, Zero, 1);
  case XTENSA_INS_BNEZ:
    return S.op(NdOp::INT_NOTEQUAL, As, Zero, 1);
  case XTENSA_INS_BLTZ:
    return S.op(NdOp::INT_SLESS, As, Zero, 1);
  case XTENSA_INS_BGEZ:
    return S.op(NdOp::INT_SLESSEQUAL, Zero, As, 1);
  case XTENSA_INS_BANY:
    return S.op(NdOp::INT_NOTEQUAL, S.op(NdOp::INT_AND, As, At), Zero, 1);
  case XTENSA_INS_BNONE:
    return S.op(NdOp::INT_EQUAL, S.op(NdOp::INT_AND, As, At), Zero, 1);
  case XTENSA_INS_BALL:
    return S.op(NdOp::INT_EQUAL, S.op(NdOp::INT_AND, As, At), At, 1);
  case XTENSA_INS_BNALL:
    return S.op(NdOp::INT_NOTEQUAL, S.op(NdOp::INT_AND, As, At), At, 1);
  case XTENSA_INS_BBC:
    return S.op(NdOp::INT_EQUAL, Bit(At), Zero, 1);
  case XTENSA_INS_BBS:
    return S.op(NdOp::INT_NOTEQUAL, Bit(At), Zero, 1);
  case XTENSA_INS_BT:
  case XTENSA_INS_BF: {
    // BT bs, label and BF: a Boolean register's truth.
    const NdVar Bit = NdVar::reg(xr::br(fieldS(W)), 1);
    return Id == XTENSA_INS_BT ? Bit : S.op(NdOp::BOOL_NOT, Bit);
  }
  case XTENSA_INS_BBCI:
  case XTENSA_INS_BBSI: {
    // The bit's number: r's low bit above t.
    const unsigned Index = (R & 1) << 4 | fieldT(W);
    const NdVar Tested = S.op(NdOp::INT_AND, As, S.imm(uint32_t(1) << Index));
    return S.op(Id == XTENSA_INS_BBCI ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                Tested, Zero, 1);
  }
  default:
    return std::nullopt;
  }
}

/// The signed offset of a conditional branch, by its format.
std::optional<int64_t> branchOffset(const cs_insn &I, uint32_t W) {
  switch (canonical(I.id)) {
  case XTENSA_INS_BEQZ:
  case XTENSA_INS_BNEZ:
    if (I.size == 2)
      // BEQZ.N and BNEZ.N: six unsigned bits, t's low two above r.
      return int64_t((fieldT(W) & 3) << 4 | fieldR(W));
    return SignExtend64<12>(field(W, 12, 12));
  case XTENSA_INS_BLTZ:
  case XTENSA_INS_BGEZ:
    return SignExtend64<12>(field(W, 12, 12));
  default:
    return imm8(W);
  }
}

bool isBranch(unsigned Id) {
  switch (Id) {
  case XTENSA_INS_BEQ:
  case XTENSA_INS_BNE:
  case XTENSA_INS_BLT:
  case XTENSA_INS_BGE:
  case XTENSA_INS_BLTU:
  case XTENSA_INS_BGEU:
  case XTENSA_INS_BEQI:
  case XTENSA_INS_BNEI:
  case XTENSA_INS_BLTI:
  case XTENSA_INS_BGEI:
  case XTENSA_INS_BLTUI:
  case XTENSA_INS_BGEUI:
  case XTENSA_INS_BEQZ:
  case XTENSA_INS_BNEZ:
  case XTENSA_INS_BLTZ:
  case XTENSA_INS_BGEZ:
  case XTENSA_INS_BANY:
  case XTENSA_INS_BNONE:
  case XTENSA_INS_BALL:
  case XTENSA_INS_BNALL:
  case XTENSA_INS_BBC:
  case XTENSA_INS_BBS:
  case XTENSA_INS_BBCI:
  case XTENSA_INS_BBSI:
  case XTENSA_INS_BT:
  case XTENSA_INS_BF:
    return true;
  default:
    return false;
  }
}

/// The shift amount SAR holds, as a count of 32 bits.
NdVar shiftAmount(State &S) {
  return S.op(NdOp::INT_AND, S.special(xr::SAR), S.imm(63));
}

bool arithmetic(State &S, unsigned Id, uint32_t W) {
  const unsigned R = fieldR(W), Sx = fieldS(W), T = fieldT(W);
  const auto Three = [&](NdOp Op) {
    S.write(R, S.op(Op, S.read(Sx), S.read(T)));
    return true;
  };
  const auto Scaled = [&](NdOp Op, unsigned By) {
    S.write(R,
            S.op(Op, S.op(NdOp::INT_LEFT, S.read(Sx), S.imm(By)), S.read(T)));
    return true;
  };
  switch (Id) {
  case XTENSA_INS_ADD:
    // ADD.N ar, as, at keeps its fields where the wide form does.
    return Three(NdOp::INT_ADD);
  case XTENSA_INS_ADDX2:
    return Scaled(NdOp::INT_ADD, 1);
  case XTENSA_INS_ADDX4:
    return Scaled(NdOp::INT_ADD, 2);
  case XTENSA_INS_ADDX8:
    return Scaled(NdOp::INT_ADD, 3);
  case XTENSA_INS_SUB:
    return Three(NdOp::INT_SUB);
  case XTENSA_INS_SUBX2:
    return Scaled(NdOp::INT_SUB, 1);
  case XTENSA_INS_SUBX4:
    return Scaled(NdOp::INT_SUB, 2);
  case XTENSA_INS_SUBX8:
    return Scaled(NdOp::INT_SUB, 3);
  case XTENSA_INS_AND:
    return Three(NdOp::INT_AND);
  case XTENSA_INS_OR:
    // MOV is OR of a register with itself.
    if (Sx == T) {
      S.write(R, S.read(Sx));
      return true;
    }
    return Three(NdOp::INT_OR);
  case XTENSA_INS_XOR:
    return Three(NdOp::INT_XOR);
  case XTENSA_INS_MULL:
    return Three(NdOp::INT_MULT);
  case XTENSA_INS_MULUH:
  case XTENSA_INS_MULSH: {
    const bool Signed = Id == XTENSA_INS_MULSH;
    S.write(R, S.multiplyHigh(S.read(Sx), S.read(T), Signed, Signed));
    return true;
  }
  case XTENSA_INS_MUL16U:
  case XTENSA_INS_MUL16S: {
    const bool Signed = Id == XTENSA_INS_MUL16S;
    const auto Half = [&](unsigned Reg) {
      return S.resize(S.resize(S.read(Reg), 2), 4, Signed);
    };
    S.write(R, S.op(NdOp::INT_MULT, Half(Sx), Half(T)));
    return true;
  }
  case XTENSA_INS_QUOU:
  case XTENSA_INS_QUOS:
  case XTENSA_INS_REMU:
  case XTENSA_INS_REMS: {
    // A divisor of zero raises an exception, which the operation's own
    // undefined case stands for.
    const NdOp Op = Id == XTENSA_INS_QUOU   ? NdOp::INT_DIV
                    : Id == XTENSA_INS_QUOS ? NdOp::INT_SDIV
                    : Id == XTENSA_INS_REMU ? NdOp::INT_REM
                                            : NdOp::INT_SREM;
    return Three(Op);
  }
  case XTENSA_INS_MIN:
  case XTENSA_INS_MAX:
  case XTENSA_INS_MINU:
  case XTENSA_INS_MAXU: {
    const NdVar A = S.read(Sx), B = S.read(T);
    const bool Unsigned = Id == XTENSA_INS_MINU || Id == XTENSA_INS_MAXU;
    const NdVar Less =
        S.op(Unsigned ? NdOp::INT_LESS : NdOp::INT_SLESS, A, B, 1);
    const bool Min = Id == XTENSA_INS_MIN || Id == XTENSA_INS_MINU;
    S.write(R, Min ? S.select(Less, A, B) : S.select(Less, B, A));
    return true;
  }
  case XTENSA_INS_MOVEQZ:
  case XTENSA_INS_MOVNEZ:
  case XTENSA_INS_MOVLTZ:
  case XTENSA_INS_MOVGEZ: {
    const NdVar Test = S.read(T), Zero = S.imm(0);
    NdVar Holds;
    switch (Id) {
    case XTENSA_INS_MOVEQZ:
      Holds = S.op(NdOp::INT_EQUAL, Test, Zero, 1);
      break;
    case XTENSA_INS_MOVNEZ:
      Holds = S.op(NdOp::INT_NOTEQUAL, Test, Zero, 1);
      break;
    case XTENSA_INS_MOVLTZ:
      Holds = S.op(NdOp::INT_SLESS, Test, Zero, 1);
      break;
    default:
      Holds = S.op(NdOp::INT_SLESSEQUAL, Zero, Test, 1);
      break;
    }
    S.write(R, S.select(Holds, S.read(Sx), S.read(R)));
    return true;
  }
  case XTENSA_INS_NEG:
    S.write(R, S.op(NdOp::INT_SUB, S.imm(0), S.read(T)));
    return true;
  case XTENSA_INS_ABS: {
    const NdVar V = S.read(T);
    const NdVar Negative = S.op(NdOp::INT_SLESS, V, S.imm(0), 1);
    S.write(R, S.select(Negative, S.op(NdOp::INT_SUB, S.imm(0), V), V));
    return true;
  }
  case XTENSA_INS_SEXT:
  case XTENSA_INS_CLAMPS: {
    // t + 7 is the number of the sign bit.
    const unsigned Bits = T + 8;
    const NdVar V = S.read(Sx);
    if (Id == XTENSA_INS_SEXT) {
      const NdVar Shift = S.imm(32 - Bits);
      S.write(R, S.op(NdOp::INT_ASHR, S.op(NdOp::INT_LEFT, V, Shift), Shift));
      return true;
    }
    const NdVar Low = S.imm(uint32_t(-(int64_t(1) << (Bits - 1))));
    const NdVar High = S.imm(uint32_t((int64_t(1) << (Bits - 1)) - 1));
    NdVar Clamped = S.select(S.op(NdOp::INT_SLESS, V, Low, 1), Low, V);
    Clamped = S.select(S.op(NdOp::INT_SLESS, High, Clamped, 1), High, Clamped);
    S.write(R, Clamped);
    return true;
  }
  case XTENSA_INS_NSAU: {
    // The number of leading zeros, 32 for zero.
    S.write(T, S.op(NdOp::LZCOUNT, S.read(Sx)));
    return true;
  }
  case XTENSA_INS_NSA: {
    // The shift that normalizes a signed value: the leading bits equal to
    // the sign, less one; 31 for 0 and -1.
    const NdVar V = S.read(Sx);
    const NdVar Sign = S.op(NdOp::INT_ASHR, V, S.imm(31));
    const NdVar Leading = S.op(NdOp::LZCOUNT, S.op(NdOp::INT_XOR, V, Sign));
    S.write(T, S.op(NdOp::INT_SUB, Leading, S.imm(1)));
    return true;
  }
  default:
    return false;
  }
}

bool shifts(State &S, unsigned Id, uint32_t W) {
  const unsigned R = fieldR(W), Sx = fieldS(W), T = fieldT(W);
  switch (Id) {
  case XTENSA_INS_SLLI: {
    // The field holds 32 less the shift.
    const unsigned Field = (fieldOp2(W) & 1) << 4 | T;
    S.write(R, S.op(NdOp::INT_LEFT, S.read(Sx), S.imm(32 - Field)));
    return true;
  }
  case XTENSA_INS_SRAI:
    S.write(
        R, S.op(NdOp::INT_ASHR, S.read(T), S.imm((fieldOp2(W) & 1) << 4 | Sx)));
    return true;
  case XTENSA_INS_SRLI:
    S.write(R, S.op(NdOp::INT_RIGHT, S.read(T), S.imm(Sx)));
    return true;
  case XTENSA_INS_EXTUI: {
    const unsigned Shift = (fieldOp1(W) & 1) << 4 | Sx;
    const unsigned Mask = fieldOp2(W) + 1;
    S.write(R,
            S.op(NdOp::INT_AND, S.op(NdOp::INT_RIGHT, S.read(T), S.imm(Shift)),
                 S.imm(uint32_t((uint64_t(1) << Mask) - 1))));
    return true;
  }
  case XTENSA_INS_SSR:
  case XTENSA_INS_SSL:
  case XTENSA_INS_SSA8L:
  case XTENSA_INS_SSAI: {
    NdVar Amount;
    if (Id == XTENSA_INS_SSAI)
      Amount = S.imm((T & 1) << 4 | Sx);
    else if (Id == XTENSA_INS_SSA8L)
      Amount = S.op(NdOp::INT_LEFT, S.op(NdOp::INT_AND, S.read(Sx), S.imm(3)),
                    S.imm(3));
    else {
      Amount = S.op(NdOp::INT_AND, S.read(Sx), S.imm(31));
      if (Id == XTENSA_INS_SSL)
        Amount = S.op(NdOp::INT_SUB, S.imm(32), Amount);
    }
    S.emit(NdOp::COPY, S.special(xr::SAR), {Amount});
    return true;
  }
  case XTENSA_INS_SRL:
  case XTENSA_INS_SRA:
  case XTENSA_INS_SLL:
  case XTENSA_INS_SRC: {
    // A shift by SAR of the 64 bits s:t (SRC), t extended (SRL, SRA), or s
    // above 32 zeros (SLL, which SSL sets SAR for as 32 less the shift).
    const NdVar Amount = S.resize(shiftAmount(S), 8);
    NdVar Wide = S.makeTemp(8);
    if (Id == XTENSA_INS_SRC)
      S.emit(NdOp::CONCAT, Wide, {S.read(Sx), S.read(T)});
    else if (Id == XTENSA_INS_SLL)
      S.emit(NdOp::CONCAT, Wide, {S.read(Sx), S.imm(0)});
    else
      Wide = S.resize(S.read(T), 8, Id == XTENSA_INS_SRA);
    const NdVar Shifted = S.op(
        Id == XTENSA_INS_SRA ? NdOp::INT_ASHR : NdOp::INT_RIGHT, Wide, Amount);
    S.write(R, S.resize(Shifted, 4));
    return true;
  }
  default:
    return false;
  }
}

bool memory(State &S, const cs_insn &I, unsigned Id, uint32_t W) {
  const unsigned Sx = fieldS(W), T = fieldT(W);
  const auto Address = [&](unsigned Base, uint64_t Offset) {
    return S.op(NdOp::INT_ADD, S.read(Base), S.imm(Offset));
  };
  switch (Id) {
  case XTENSA_INS_L32I:
  case XTENSA_INS_S32I: {
    // The narrow forms keep their offset in r, in words.
    const uint64_t Offset =
        I.size == 2 ? fieldR(W) << 2 : uint64_t(field(W, 16, 8)) << 2;
    if (Id == XTENSA_INS_L32I) {
      S.write(T, S.load(Address(Sx, Offset), 4));
      return true;
    }
    S.emit(NdOp::STORE, {}, {Address(Sx, Offset), S.read(T)});
    return true;
  }
  case XTENSA_INS_L8UI:
    S.write(T, S.load(Address(Sx, field(W, 16, 8)), 1));
    return true;
  case XTENSA_INS_L16UI:
  case XTENSA_INS_L16SI:
    S.write(T, S.load(Address(Sx, uint64_t(field(W, 16, 8)) << 1), 2),
            Id == XTENSA_INS_L16SI);
    return true;
  case XTENSA_INS_S8I:
    S.emit(NdOp::STORE, {},
           {Address(Sx, field(W, 16, 8)), S.resize(S.read(T), 1)});
    return true;
  case XTENSA_INS_S16I:
    S.emit(
        NdOp::STORE, {},
        {Address(Sx, uint64_t(field(W, 16, 8)) << 1), S.resize(S.read(T), 2)});
    return true;
  case XTENSA_INS_L32R: {
    // A word of the literal pool below the instruction, word-aligned.
    const va_t Literal = uint32_t(((I.address + 3) & ~va_t(3)) +
                                  ((int64_t(field(W, 8, 16)) - 0x10000) << 2));
    S.write(T, S.load(NdVar::address(Literal, 4), 4));
    return true;
  }
  default:
    return false;
  }
}

bool constants(State &S, const cs_insn &I, unsigned Id, uint32_t W) {
  switch (Id) {
  case XTENSA_INS_MOVI:
    if (I.size == 2) {
      // MOVI.N: seven bits, t's low three above r, from -32 to 95.
      const unsigned Value = (fieldT(W) & 7) << 4 | fieldR(W);
      S.write(fieldS(W), S.imm(uint32_t(Value >= 96 ? int32_t(Value) - 128
                                                    : int32_t(Value))));
      return true;
    }
    S.write(fieldT(W), S.imm(uint32_t(SignExtend64<12>(fieldS(W) << 8 |
                                                       field(W, 16, 8)))));
    return true;
  case XTENSA_INS_ADDI:
    if (I.size == 2) {
      // ADDI.N: t's four bits, zero standing for -1.
      const int32_t Value = fieldT(W) ? int32_t(fieldT(W)) : -1;
      S.write(fieldR(W),
              S.op(NdOp::INT_ADD, S.read(fieldS(W)), S.imm(uint32_t(Value))));
      return true;
    }
    S.write(fieldT(W),
            S.op(NdOp::INT_ADD, S.read(fieldS(W)), S.imm(uint32_t(imm8(W)))));
    return true;
  case XTENSA_INS_ADDMI:
    S.write(fieldT(W), S.op(NdOp::INT_ADD, S.read(fieldS(W)),
                            S.imm(uint32_t(imm8(W) * 256))));
    return true;
  default:
    return false;
  }
}

/// The special registers the lifter keeps as registers of its own, by
/// their number, and the bits a write keeps.
struct ModeledSpecial {
  uint64_t Offset;
  uint32_t Bits;
  bool Writable;
};
std::optional<ModeledSpecial> modeledSpecial(unsigned Number) {
  switch (Number) {
  // A write of LBEG or LEND moves a loop the lifter reads from its LOOP.
  case 0:
    return ModeledSpecial{xr::LBEG, ~0u, false};
  case 1:
    return ModeledSpecial{xr::LEND, ~0u, false};
  case 2:
    return ModeledSpecial{xr::LCOUNT, ~0u, true};
  case 3:
    return ModeledSpecial{xr::SAR, 63, true};
  case 12:
    return ModeledSpecial{xr::SCOMPARE1, ~0u, true};
  default:
    return std::nullopt;
  }
}

/// Special registers whose access no single function's reading takes:
/// the Boolean registers as one word, LITBASE, which moves every literal,
/// MAC16's accumulator and data registers, and the window's own state.
bool refusedSpecial(unsigned Number) {
  return Number == 4 || Number == 5 || Number == 16 || Number == 17 ||
         (Number >= 32 && Number <= 35) || Number == 72 || Number == 73;
}

bool special(State &S, unsigned Id, uint32_t W) {
  const unsigned T = fieldT(W);
  switch (Id) {
  case XTENSA_INS_RSR:
  case XTENSA_INS_WSR:
  case XTENSA_INS_XSR:
    break;
  case XTENSA_INS_RUR:
    // RUR ar, ur: the user register in s and t.
    S.emitIntrinsic(Intrinsic::XtensaReadUser, S.reg(fieldR(W)),
                    {NdVar::scalar(fieldS(W) << 4 | T, 1)});
    return true;
  case XTENSA_INS_WUR:
  case XTENSA_INS_WUR_FCR:
  case XTENSA_INS_WUR_FSR:
    // WUR at, ur: the user register in r and s.
    S.emitVoidIntrinsic(
        Intrinsic::XtensaWriteUser,
        {NdVar::scalar(fieldR(W) << 4 | fieldS(W), 1), S.read(T)});
    return true;
  case XTENSA_INS_RSIL:
    S.emitIntrinsic(Intrinsic::XtensaRaiseLevel, S.reg(T),
                    {NdVar::scalar(fieldS(W), 1)});
    return true;
  case XTENSA_INS_WAITI:
    S.emitVoidIntrinsic(Intrinsic::XtensaWaitInterrupt,
                        {NdVar::scalar(fieldS(W), 1)});
    return true;
  default:
    return false;
  }
  // RSR, WSR and XSR name the special register by r and s.
  const unsigned Number = fieldR(W) << 4 | fieldS(W);
  if (refusedSpecial(Number))
    return false;
  if (const std::optional<ModeledSpecial> Kept = modeledSpecial(Number)) {
    const NdVar Register = S.special(Kept->Offset);
    if (Id != XTENSA_INS_RSR && !Kept->Writable)
      return false;
    NdVar Old;
    if (Id != XTENSA_INS_WSR) {
      Old = S.makeTemp(4);
      S.emit(NdOp::COPY, Old, {Register});
    }
    if (Id != XTENSA_INS_RSR)
      S.emit(NdOp::COPY, Register,
             {Kept->Bits == ~0u
                  ? S.read(T)
                  : S.op(NdOp::INT_AND, S.read(T), S.imm(Kept->Bits))});
    if (Id != XTENSA_INS_WSR)
      S.write(T, Old);
    return true;
  }
  const NdVar Selector = NdVar::scalar(Number, 1);
  switch (Id) {
  case XTENSA_INS_RSR:
    S.emitIntrinsic(Intrinsic::XtensaReadSpecial, S.reg(T), {Selector});
    return true;
  case XTENSA_INS_WSR:
    S.emitVoidIntrinsic(Intrinsic::XtensaWriteSpecial, {Selector, S.read(T)});
    return true;
  default: {
    // The value it writes is read before the old one lands in at.
    const NdVar Value = S.makeTemp(4);
    S.emit(NdOp::COPY, Value, {S.read(T)});
    S.emitIntrinsic(Intrinsic::XtensaExchangeSpecial, S.reg(T),
                    {Selector, Value});
    return true;
  }
  }
}

/// S32C1I at, as, imm: where the word at as + imm * 4 is SCOMPARE1, it
/// becomes at; at gets the word it was, in one indivisible access.
bool compareStore(State &S, unsigned Id, uint32_t W) {
  if (Id != XTENSA_INS_S32C1I)
    return false;
  const unsigned T = fieldT(W);
  const NdVar Address = S.op(NdOp::INT_ADD, S.read(fieldS(W)),
                             S.imm(uint64_t(field(W, 16, 8)) << 2));
  const NdVar Old = S.makeTemp(4);
  S.emit(NdOp::ATOMIC_CMPXCHG, Old,
         {Address, S.special(xr::SCOMPARE1), S.read(T)},
         NdMemoryOrdering::AcquireRelease);
  S.write(T, Old);
  return true;
}

NdVar floatReg(unsigned Index) { return NdVar::reg(xr::fr(Index), 4); }
NdVar isNan(State &S, NdVar Value) {
  const NdVar Nan = S.makeTemp(1);
  S.emit(NdOp::FLOAT_ISNAN, Nan, {Value});
  return Nan;
}
NdVar boolReg(unsigned Index) { return NdVar::reg(xr::br(Index), 1); }

/// The constant 2 to the power \p Exponent, a single-precision number's
/// bits.
NdVar powerOfTwo(int Exponent) {
  return NdVar::scalar(uint32_t(127 + Exponent) << 23, 4);
}

/// A float scaled by 2^Scale, rounded the way \p Round does to a whole
/// number, or toward zero without one, as a signed or unsigned word; out of
/// range and NaN give what the processor gives.
NdVar floatToWord(State &S, NdVar Value, unsigned Scale,
                  std::optional<NdOp> Round, bool Unsigned) {
  const NdVar Scaled =
      Scale ? S.op(NdOp::FLOAT_MULT, Value, powerOfTwo(int(Scale))) : Value;
  // The conversion itself truncates toward zero.
  const NdVar Rounded = Round ? S.op(*Round, Scaled) : Scaled;
  const NdVar Nan = isNan(S, Scaled);
  // The limits: 2^31 for a signed word, 2^32 for an unsigned one.
  const NdVar High = powerOfTwo(Unsigned ? 32 : 31);
  const NdVar Low = NdVar::scalar(0xcf000000, 4); // -2^31
  const NdVar TooHigh =
      S.op(NdOp::FLOAT_LESSEQUAL, High, Rounded, 1); // Rounded >= High
  const NdVar TooLow = S.op(NdOp::FLOAT_LESS, Rounded, Low, 1);
  const NdVar Max = S.imm(Unsigned ? 0xffffffffu : 0x7fffffffu);
  const NdVar Min = S.imm(0x80000000u);
  NdVar Word;
  if (!Unsigned) {
    Word = S.makeTemp(4);
    S.emit(NdOp::FLOAT_FLOAT2INT, Word, {Rounded});
  } else {
    // A negative value converts as a signed word; one of 2^31 or more as
    // the unsigned one it is.
    const NdVar Signed = S.makeTemp(4);
    S.emit(NdOp::FLOAT_FLOAT2INT, Signed, {Rounded});
    const NdVar Plain = S.makeTemp(4);
    S.emit(NdOp::FLOAT_FLOAT2UINT, Plain, {Rounded});
    const NdVar Below = S.op(NdOp::FLOAT_LESS, Rounded, NdVar::scalar(0, 4), 1);
    Word = S.select(Below, Signed, Plain);
  }
  NdVar Result = S.select(TooLow, Min, Word);
  Result = S.select(TooHigh, Max, Result);
  return S.select(Nan, Max, Result);
}

bool floating(State &S, unsigned Id, uint32_t W) {
  const unsigned R = fieldR(W), Sx = fieldS(W), T = fieldT(W);
  const auto Binary = [&](NdOp Op) {
    S.emit(NdOp::COPY, floatReg(R), {S.op(Op, floatReg(Sx), floatReg(T))});
    return true;
  };
  const auto Compare = [&](bool Unordered, std::optional<NdOp> Ordered,
                           bool Swap) {
    const NdVar A = floatReg(Sx), B = floatReg(T);
    NdVar Holds;
    if (Ordered)
      Holds = Swap ? S.op(*Ordered, B, A, 1) : S.op(*Ordered, A, B, 1);
    if (Unordered) {
      const NdVar Nan = S.op(NdOp::BOOL_OR, isNan(S, A), isNan(S, B), 1);
      Holds = Ordered ? S.op(NdOp::BOOL_OR, Nan, Holds, 1) : Nan;
    }
    S.emit(NdOp::COPY, boolReg(R), {Holds});
    return true;
  };
  switch (Id) {
  case XTENSA_INS_ADD_S:
    return Binary(NdOp::FLOAT_ADD);
  case XTENSA_INS_SUB_S:
    return Binary(NdOp::FLOAT_SUB);
  case XTENSA_INS_MUL_S:
    return Binary(NdOp::FLOAT_MULT);
  case XTENSA_INS_MADD_S:
  case XTENSA_INS_MSUB_S: {
    // fr + fs * ft, or fr - fs * ft, rounded once.
    NdVar Factor = floatReg(Sx);
    if (Id == XTENSA_INS_MSUB_S)
      Factor = S.op(NdOp::FLOAT_NEG, Factor);
    const NdVar Sum = S.makeTemp(4);
    S.emit(NdOp::FLOAT_FMA, Sum, {Factor, floatReg(T), floatReg(R)});
    S.emit(NdOp::COPY, floatReg(R), {Sum});
    return true;
  }
  case XTENSA_INS_MOV_S:
    S.emit(NdOp::COPY, floatReg(R), {floatReg(Sx)});
    return true;
  case XTENSA_INS_ABS_S:
    S.emit(NdOp::COPY, floatReg(R), {S.op(NdOp::FLOAT_ABS, floatReg(Sx))});
    return true;
  case XTENSA_INS_NEG_S:
    S.emit(NdOp::COPY, floatReg(R), {S.op(NdOp::FLOAT_NEG, floatReg(Sx))});
    return true;
  case XTENSA_INS_RFR:
    S.write(R, floatReg(Sx));
    return true;
  case XTENSA_INS_WFR:
    S.emit(NdOp::COPY, floatReg(R), {S.read(Sx)});
    return true;
  case XTENSA_INS_FLOAT_S:
  case XTENSA_INS_UFLOAT_S: {
    // A word as a float, divided by 2^t.
    const NdVar Value = S.makeTemp(4);
    S.emit(Id == XTENSA_INS_FLOAT_S ? NdOp::FLOAT_INT2FLOAT
                                    : NdOp::FLOAT_UINT2FLOAT,
           Value, {S.read(Sx)});
    S.emit(NdOp::COPY, floatReg(R),
           {T ? S.op(NdOp::FLOAT_MULT, Value, powerOfTwo(-int(T))) : Value});
    return true;
  }
  case XTENSA_INS_ROUND_S:
    S.write(R, floatToWord(S, floatReg(Sx), T, NdOp::FLOAT_ROUNDEVEN, false));
    return true;
  case XTENSA_INS_TRUNC_S:
    S.write(R, floatToWord(S, floatReg(Sx), T, std::nullopt, false));
    return true;
  case XTENSA_INS_FLOOR_S:
    S.write(R, floatToWord(S, floatReg(Sx), T, NdOp::FLOAT_FLOOR, false));
    return true;
  case XTENSA_INS_CEIL_S:
    S.write(R, floatToWord(S, floatReg(Sx), T, NdOp::FLOAT_CEIL, false));
    return true;
  case XTENSA_INS_UTRUNC_S:
    S.write(R, floatToWord(S, floatReg(Sx), T, std::nullopt, true));
    return true;
  case XTENSA_INS_UN_S:
    return Compare(true, std::nullopt, false);
  case XTENSA_INS_OEQ_S:
    return Compare(false, NdOp::FLOAT_EQUAL, false);
  case XTENSA_INS_UEQ_S:
    return Compare(true, NdOp::FLOAT_EQUAL, false);
  case XTENSA_INS_OLT_S:
    return Compare(false, NdOp::FLOAT_LESS, false);
  case XTENSA_INS_ULT_S:
    return Compare(true, NdOp::FLOAT_LESS, false);
  case XTENSA_INS_OLE_S:
    return Compare(false, NdOp::FLOAT_LESSEQUAL, false);
  case XTENSA_INS_ULE_S:
    return Compare(true, NdOp::FLOAT_LESSEQUAL, false);
  case XTENSA_INS_MOVEQZ_S:
  case XTENSA_INS_MOVNEZ_S:
  case XTENSA_INS_MOVLTZ_S:
  case XTENSA_INS_MOVGEZ_S: {
    const NdVar Test = S.read(T), Zero = S.imm(0);
    NdVar Holds;
    if (Id == XTENSA_INS_MOVEQZ_S)
      Holds = S.op(NdOp::INT_EQUAL, Test, Zero, 1);
    else if (Id == XTENSA_INS_MOVNEZ_S)
      Holds = S.op(NdOp::INT_NOTEQUAL, Test, Zero, 1);
    else if (Id == XTENSA_INS_MOVLTZ_S)
      Holds = S.op(NdOp::INT_SLESS, Test, Zero, 1);
    else
      Holds = S.op(NdOp::INT_SLESSEQUAL, Zero, Test, 1);
    S.emit(NdOp::COPY, floatReg(R),
           {S.select(Holds, floatReg(Sx), floatReg(R))});
    return true;
  }
  case XTENSA_INS_MOVF_S:
  case XTENSA_INS_MOVT_S: {
    const NdVar Bit = boolReg(T);
    S.emit(NdOp::COPY, floatReg(R),
           {Id == XTENSA_INS_MOVT_S
                ? S.select(Bit, floatReg(Sx), floatReg(R))
                : S.select(Bit, floatReg(R), floatReg(Sx))});
    return true;
  }
  case XTENSA_INS_LSI:
  case XTENSA_INS_SSI: {
    // LSI ft, as, imm and SSI: the word at as + imm * 4.
    const NdVar Address =
        S.op(NdOp::INT_ADD, S.read(Sx), S.imm(uint64_t(field(W, 16, 8)) << 2));
    if (Id == XTENSA_INS_LSI)
      S.emit(NdOp::COPY, floatReg(T), {S.load(Address, 4)});
    else
      S.emit(NdOp::STORE, {}, {Address, floatReg(T)});
    return true;
  }
  case XTENSA_INS_LSX:
  case XTENSA_INS_SSX: {
    // LSX fr, as, at and SSX: the word at as + at.
    const NdVar Address = S.op(NdOp::INT_ADD, S.read(Sx), S.read(T));
    if (Id == XTENSA_INS_LSX)
      S.emit(NdOp::COPY, floatReg(R), {S.load(Address, 4)});
    else
      S.emit(NdOp::STORE, {}, {Address, floatReg(R)});
    return true;
  }
  default:
    return false;
  }
}

bool booleans(State &S, unsigned Id, uint32_t W) {
  const unsigned R = fieldR(W), Sx = fieldS(W), T = fieldT(W);
  const auto Logic = [&](NdOp Op, bool Complement) {
    NdVar Right = boolReg(T);
    if (Complement)
      Right = S.op(NdOp::BOOL_NOT, Right);
    S.emit(NdOp::COPY, boolReg(R), {S.op(Op, boolReg(Sx), Right, 1)});
    return true;
  };
  switch (Id) {
  case XTENSA_INS_ANDB:
    return Logic(NdOp::BOOL_AND, false);
  case XTENSA_INS_ANDBC:
    return Logic(NdOp::BOOL_AND, true);
  case XTENSA_INS_ORB:
    return Logic(NdOp::BOOL_OR, false);
  case XTENSA_INS_ORBC:
    return Logic(NdOp::BOOL_OR, true);
  case XTENSA_INS_XORB:
    return Logic(NdOp::BOOL_XOR, false);
  case XTENSA_INS_ANY4:
  case XTENSA_INS_ALL4:
  case XTENSA_INS_ANY8:
  case XTENSA_INS_ALL8: {
    // bt from the four or eight Boolean registers from bs, which they
    // align to.
    const unsigned Count =
        Id == XTENSA_INS_ANY4 || Id == XTENSA_INS_ALL4 ? 4 : 8;
    if (Sx % Count)
      return false;
    const NdOp Op = Id == XTENSA_INS_ANY4 || Id == XTENSA_INS_ANY8
                        ? NdOp::BOOL_OR
                        : NdOp::BOOL_AND;
    NdVar Holds = boolReg(Sx);
    for (unsigned K = 1; K < Count; ++K)
      Holds = S.op(Op, Holds, boolReg(Sx + K), 1);
    S.emit(NdOp::COPY, boolReg(T), {Holds});
    return true;
  }
  case XTENSA_INS_MOVF:
  case XTENSA_INS_MOVT: {
    // MOVF ar, as, bt and MOVT: ar gets as where bt is clear, or set.
    const NdVar Bit = boolReg(T);
    S.write(R, Id == XTENSA_INS_MOVT ? S.select(Bit, S.read(Sx), S.read(R))
                                     : S.select(Bit, S.read(R), S.read(Sx)));
    return true;
  }
  default:
    return false;
  }
}

} // namespace

IntegerControl control(Arch A, const cs_insn &I) {
  const uint32_t W = encoding(I);
  const unsigned Id = canonical(I.id);
  if (isBranch(Id)) {
    const std::optional<int64_t> Offset = branchOffset(I, W);
    return {NdOp::COND_BR, branchTarget(I.address, *Offset)};
  }
  switch (Id) {
  case XTENSA_INS_LOOPNEZ:
  case XTENSA_INS_LOOPGTZ:
    return {NdOp::COND_BR, loopBounds(I)->second};
  case XTENSA_INS_J:
    return {NdOp::BRANCH, branchTarget(I.address, SignExtend64<18>(W >> 6))};
  case XTENSA_INS_JX:
    return {NdOp::INDIR_BR};
  case XTENSA_INS_CALL0:
  case XTENSA_INS_CALL8:
    if ((Id == XTENSA_INS_CALL8) != windowed(A))
      return {};
    return {NdOp::CALL, callTarget(I.address, W)};
  case XTENSA_INS_CALLX0:
  case XTENSA_INS_CALLX8:
    if ((Id == XTENSA_INS_CALLX8) != windowed(A))
      return {};
    return {NdOp::INDIR_CALL};
  case XTENSA_INS_RET:
  case XTENSA_INS_RETW:
    if ((Id == XTENSA_INS_RETW) != windowed(A))
      return {};
    return {NdOp::RETURN};
  default:
    return {};
  }
}

namespace {
bool isLoop(unsigned Id) {
  return Id == XTENSA_INS_LOOP || Id == XTENSA_INS_LOOPNEZ ||
         Id == XTENSA_INS_LOOPGTZ;
}

/// After the last instruction of a zero-overhead loop, the processor goes
/// back to the loop's first while LCOUNT is not zero, counting it down. An
/// instruction that transfers control itself is not lifted there.
bool loopBack(Arch A, const cs_insn &I, State &S, va_t LoopBegin) {
  if (control(A, I).Opcode != NdOp::NOP || isLoop(canonical(I.id)))
    return false;
  const NdVar Count = S.special(xr::LCOUNT);
  const NdVar Again = S.op(NdOp::INT_NOTEQUAL, Count, S.imm(0), 1);
  S.emit(NdOp::COPY, Count, {S.op(NdOp::INT_SUB, Count, S.resize(Again, 4))});
  S.emit(NdOp::COND_BR, {}, {NdVar::codeAddress(LoopBegin, 4), Again});
  return true;
}

bool liftInto(Arch A, const cs_insn &I, State &S) {
  const uint32_t W = encoding(I);
  const va_t Next = uint32_t(I.address + I.size);
  const unsigned Id = canonical(I.id);
  if (isBranch(Id)) {
    const std::optional<NdVar> Holds = branchCondition(S, Id, W);
    const std::optional<int64_t> Offset = branchOffset(I, W);
    if (!Holds || !Offset)
      return false;
    S.emit(NdOp::COND_BR, {},
           {NdVar::codeAddress(branchTarget(I.address, *Offset), 4), *Holds});
    return true;
  }
  switch (Id) {
  case XTENSA_INS_NOP:
    S.emit(NdOp::NOP, {}, {});
    return true;
  case XTENSA_INS_MEMW:
  case XTENSA_INS_EXTW:
  case XTENSA_INS_ISYNC:
  case XTENSA_INS_RSYNC:
  case XTENSA_INS_ESYNC:
  case XTENSA_INS_DSYNC:
  case XTENSA_INS_EXCW: {
    // What each orders is the processor's: it is kept as written.
    static constexpr unsigned Barriers[] = {
        XTENSA_INS_MEMW,  XTENSA_INS_EXTW,  XTENSA_INS_ISYNC, XTENSA_INS_RSYNC,
        XTENSA_INS_ESYNC, XTENSA_INS_DSYNC, XTENSA_INS_EXCW};
    const auto Key = std::find(std::begin(Barriers), std::end(Barriers), Id) -
                     std::begin(Barriers);
    S.emitVoidIntrinsic(Intrinsic::XtensaBarrier, {NdVar::scalar(Key, 1)});
    return true;
  }
  case XTENSA_INS_LOOP:
  case XTENSA_INS_LOOPNEZ:
  case XTENSA_INS_LOOPGTZ: {
    // LCOUNT counts the trips after the first; LOOPNEZ and LOOPGTZ skip a
    // loop of no trips.
    const std::pair<va_t, va_t> Bounds = *loopBounds(I);
    const NdVar Trips = S.read(fieldS(W));
    S.emit(NdOp::COPY, S.special(xr::LCOUNT),
           {S.op(NdOp::INT_SUB, Trips, S.imm(1))});
    S.emit(NdOp::COPY, S.special(xr::LBEG), {NdVar::scalar(Bounds.first, 4)});
    S.emit(NdOp::COPY, S.special(xr::LEND), {NdVar::scalar(Bounds.second, 4)});
    if (Id == XTENSA_INS_LOOPNEZ)
      S.emit(NdOp::COND_BR, {},
             {NdVar::codeAddress(Bounds.second, 4),
              S.op(NdOp::INT_EQUAL, Trips, S.imm(0), 1)});
    else if (Id == XTENSA_INS_LOOPGTZ)
      S.emit(NdOp::COND_BR, {},
             {NdVar::codeAddress(Bounds.second, 4),
              S.op(NdOp::INT_SLESSEQUAL, Trips, S.imm(0), 1)});
    return true;
  }
  case XTENSA_INS_J:
    S.emit(NdOp::BRANCH, {},
           {NdVar::codeAddress(
               branchTarget(I.address, SignExtend64<18>(W >> 6)), 4)});
    return true;
  case XTENSA_INS_JX:
    S.emit(NdOp::INDIR_BR, {}, {S.read(fieldS(W))});
    return true;
  case XTENSA_INS_CALL0:
  case XTENSA_INS_CALLX0:
  case XTENSA_INS_CALL8:
  case XTENSA_INS_CALLX8: {
    const bool Windowed = Id == XTENSA_INS_CALL8 || Id == XTENSA_INS_CALLX8;
    if (Windowed != windowed(A))
      return false;
    const bool Direct = Id == XTENSA_INS_CALL0 || Id == XTENSA_INS_CALL8;
    NdVar Destination;
    if (Direct) {
      Destination = NdVar::codeAddress(callTarget(I.address, W), 4);
    } else {
      // The target is read before the call writes its return address,
      // which it may name.
      Destination = S.makeTemp(4);
      S.emit(NdOp::COPY, Destination, {S.read(fieldS(W))});
    }
    // The return address goes to a0, or to the callee's a0, a8.
    const unsigned Link = Windowed ? callIncrement(W) : 0;
    S.write(Link, NdVar::codeAddress(Next, 4));
    // The result comes back in a2, or in the callee's a2, a10.
    S.emit(Direct ? NdOp::CALL : NdOp::INDIR_CALL, S.reg(Windowed ? 10 : 2),
           {Destination});
    return true;
  }
  case XTENSA_INS_RET:
  case XTENSA_INS_RETW: {
    const bool Windowed = Id == XTENSA_INS_RETW;
    if (Windowed != windowed(A))
      return false;
    const NdVar Destination = S.makeTemp(4);
    S.emit(NdOp::COPY, Destination, {S.read(0)});
    if (Windowed)
      rotate(S, /*Entry=*/false);
    S.emit(NdOp::RETURN, {}, {Destination});
    return true;
  }
  case XTENSA_INS_ENTRY: {
    if (!windowed(A))
      return false;
    // The frame is taken from the caller's stack pointer, in the caller's
    // window, and written in the callee's: one of a0-a3.
    const unsigned Sp = fieldS(W);
    if (Sp > 3)
      return false;
    const NdVar Frame =
        S.op(NdOp::INT_SUB, S.read(Sp), S.imm(uint64_t(field(W, 12, 12)) << 3));
    rotate(S, /*Entry=*/true);
    S.write(Sp, Frame);
    return true;
  }
  default:
    break;
  }
  if (Id == XTENSA_INS_MOV_N) {
    S.write(fieldT(W), S.read(fieldS(W)));
    return true;
  }
  if (Id == XTENSA_INS_MOVSP) {
    // A move of the stack pointer: where the caller's registers are not
    // saved yet, the processor saves them first, which the program does
    // not see.
    S.write(fieldT(W), S.read(fieldS(W)));
    return true;
  }
  return arithmetic(S, Id, W) || shifts(S, Id, W) || memory(S, I, Id, W) ||
         constants(S, I, Id, W) || special(S, Id, W) ||
         compareStore(S, Id, W) || floating(S, Id, W) || booleans(S, Id, W);
}
} // namespace

std::optional<std::pair<va_t, va_t>> loopBounds(const cs_insn &I) {
  if (!isLoop(canonical(I.id)) || I.size != 3)
    return std::nullopt;
  // The loop runs from the next instruction to the address the unsigned
  // eight bits name, past the next word.
  const va_t End = uint32_t(I.address + 4 + field(encoding(I), 16, 8));
  return std::make_pair(va_t(uint32_t(I.address + I.size)), End);
}

bool lift(Arch A, const cs_insn &I, std::vector<LowOp> &Ops,
          std::optional<va_t> LoopBegin) {
  if (I.size != 2 && I.size != 3)
    return false;
  const size_t Begin = Ops.size();
  State S(I.address, I.size, Ops, 4);
  if (liftInto(A, I, S) && (!LoopBegin || loopBack(A, I, S, *LoopBegin)))
    return true;
  Ops.resize(Begin);
  return false;
}

} // namespace neverd::xtensa
