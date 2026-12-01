//===- AArch64RegisterCopy.cpp - Scalar GPR bit transfers -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/decode/AArch64/AArch64RegisterCopy.h"

#include "neverd/support/BinaryEncoding.h"

#include "llvm/Support/ErrorHandling.h"

#include <algorithm>

namespace neverd::aarch64 {
namespace {
using Transfer = RegisterBitTransfer;
using Expr = Transfer::Expression;
using Source = Transfer::Source;

Source input(Transfer::Input From, unsigned Index) {
  return {From, static_cast<uint8_t>(Index)};
}

Source literal(bool Value) { return {Value ? Transfer::One : Transfer::Zero}; }
} // namespace

Expr::Result Expr::evaluate(int LeftSymbol, int RightSymbol) const {
  const auto Read = [](Source S, int Symbol) {
    if (S.From == Zero)
      return -Literal;
    if (S.From == One)
      return Literal;
    return Symbol;
  };
  const int A = Read(Left, LeftSymbol);
  const int B = Read(Right, RightSymbol) * (InvertRight ? -1 : 1);
  switch (Operation) {
  case Copy:
    return {A, Left};
  case Select:
    return {A == B ? A : 0, Left};
  case And:
    if (A == Literal)
      return {B, Right};
    if (B == Literal || A == B)
      return {A, Left};
    if (A == -Literal || B == -Literal || (A && A == -B))
      return {-Literal, {}};
    break;
  case Or:
    if (A == -Literal)
      return {B, Right};
    if (B == -Literal || A == B)
      return {A, Left};
    if (A == Literal || B == Literal || (A && A == -B))
      return {Literal, {}};
    break;
  case Xor:
    if (A == Literal || A == -Literal)
      return {A == Literal ? -B : B, Right};
    if (B == Literal || B == -Literal)
      return {B == Literal ? -A : A, Left};
    if (A && (A == B || A == -B))
      return {A == B ? -Literal : Literal, {}};
    break;
  }
  return {0, {}};
}

Expr Transfer::bit(unsigned I) const {
  const auto Left = input(First, I);
  const auto Right = input(Second, I);
  const auto CopyOf = [](Source S) { return Expr{Copy, S, {}}; };
  if (I >= Width)
    return CopyOf(literal(false));
  switch (Form) {
  case Move:
    return CopyOf(Left);
  case Conditional:
    return {Select, Left, Right};
  case Field:
  case Insert:
  case SignExtend:
    if (I >= Begin && I < End)
      return CopyOf(input(First, SourceBegin + I - Begin));
    if (Form == Insert)
      return CopyOf(Right);
    if (Form == SignExtend && I >= End)
      return CopyOf(input(First, SourceBegin + End - Begin - 1));
    return CopyOf(literal(false));
  case ImmediateField:
    if (I >= Begin && I < End)
      return CopyOf(literal((Immediate >> (I - Begin)) & 1));
    return CopyOf(Left);
  case Pair: {
    const auto Bit = I + SourceBegin;
    return CopyOf(input(Bit < Width ? Second : First, Bit % Width));
  }
  case Reverse:
    return CopyOf(input(First, I ^ (End - CHAR_BIT)));
  case Logical: {
    Source B;
    if (SecondReg == AARCH64_REG_INVALID)
      B = literal((Immediate >> I) & 1);
    else {
      switch (Shift) {
      case AARCH64_SFT_LSL:
        if (I >= SourceBegin)
          B = input(Second, I - SourceBegin);
        break;
      case AARCH64_SFT_LSR:
        if (I + SourceBegin < Width)
          B = input(Second, I + SourceBegin);
        break;
      case AARCH64_SFT_ASR:
        B = input(Second, std::min(I + SourceBegin, Width - 1));
        break;
      case AARCH64_SFT_ROR:
        B = input(Second, (I + SourceBegin) % Width);
        break;
      default:
        B = Right;
        break;
      }
    }
    if (FirstReg == SecondReg && B.From == Second && B.Index == I) {
      if (Operation == Xor)
        return CopyOf(literal(InvertRight));
      if (InvertRight)
        return CopyOf(literal(Operation == Or));
      return CopyOf(Left);
    }
    return {Operation, Left, B, InvertRight};
  }
  }
#define NEVERD_A64_REGISTER_TEXT(Name, Value) constexpr char Name[] = Value;
#include "neverd/decode/AArch64/AArch64RegisterCopy.def"
  llvm_unreachable(kUnknownLayout);
}

std::optional<RegisterBitTransfer> registerBitTransfer(const DecodedInsn &I) {
  const auto &D = I.Raw->detail->aarch64;
  if (D.op_count < 2 || D.operands[0].type != AARCH64_OP_REG)
    return std::nullopt;
  const auto Dest = D.operands[0].reg;
  const bool Narrow = Dest >= AARCH64_REG_W0 && Dest <= AARCH64_REG_W30;
  if (!Narrow && !(Dest >= AARCH64_REG_X0 && Dest <= AARCH64_REG_X28) &&
      Dest != AARCH64_REG_FP && Dest != AARCH64_REG_LR)
    return std::nullopt;
  const auto Width =
      unsigned((Narrow ? sizeof(uint32_t) : sizeof(uint64_t)) * CHAR_BIT);
  const auto Zero = Narrow ? AARCH64_REG_WZR : AARCH64_REG_XZR;
  const auto &Left = D.operands[1];
  const bool BFC = I.Raw->alias_id == AARCH64_INS_ALIAS_BFC;
  Transfer T{Dest, BFC || Left.type != AARCH64_OP_REG ? Zero : Left.reg,
             AARCH64_REG_INVALID, Width};
  if (I.Id == AARCH64_INS_MOVK && D.op_count == 2 &&
      Left.type == AARCH64_OP_IMM) {
    T.Form = Transfer::ImmediateField;
    T.FirstReg = Dest;
    T.Begin = Left.shift.value;
    T.End = T.Begin + sizeof(uint16_t) * CHAR_BIT;
    T.Immediate = Left.imm;
    return T;
  }
  if ((I.Raw->alias_id == AARCH64_INS_ALIAS_MOV || I.Id == AARCH64_INS_MOV ||
       I.Id == AARCH64_INS_ORR) &&
      D.op_count == 2 && Left.type == AARCH64_OP_IMM) {
    T.Form = Transfer::Logical;
    T.Operation = Transfer::Or;
    T.Immediate = Left.imm;
    return T;
  }
  if ((I.Id == AARCH64_INS_MOVZ || I.Id == AARCH64_INS_MOVN) &&
      D.op_count == 2 && Left.type == AARCH64_OP_IMM) {
    T.Form = Transfer::Logical;
    T.Operation = Transfer::Or;
    // The MOV alias already carries the shifted, possibly inverted value.
    T.Immediate = Left.imm;
    if (!I.Raw->is_alias) {
      T.Immediate <<= Left.shift.value;
      if (I.Id == AARCH64_INS_MOVN)
        T.Immediate = ~T.Immediate;
    }
    return T;
  }
  if (!BFC && Left.type != AARCH64_OP_REG)
    return std::nullopt;
  if (!BFC && !(Left.reg >= AARCH64_REG_W0 && Left.reg <= AARCH64_REG_W30) &&
      !(Left.reg >= AARCH64_REG_X0 && Left.reg <= AARCH64_REG_X28) &&
      Left.reg != AARCH64_REG_FP && Left.reg != AARCH64_REG_LR &&
      Left.reg != Zero && Left.reg != AARCH64_REG_SP &&
      Left.reg != AARCH64_REG_WSP)
    return std::nullopt;
  if ((I.Raw->alias_id == AARCH64_INS_ALIAS_MOV || I.Id == AARCH64_INS_MOV) &&
      D.op_count == 2 && !Left.shift.value && Left.ext == AARCH64_EXT_INVALID)
    return T;

#define NEVERD_A64_BITFIELD_VALUE(Name, Value) constexpr unsigned Name = Value;
#include "neverd/decode/AArch64/AArch64RegisterCopy.def"
  switch (I.Id) {
#define NEVERD_A64_LOGICAL_BITS(Name, Rule, Inverted)                          \
  case AARCH64_INS_##Name:                                                     \
    T.Operation = Transfer::Rule;                                              \
    T.InvertRight = Inverted;                                                  \
    break;
#include "neverd/decode/AArch64/AArch64RegisterCopy.def"
  case AARCH64_INS_BFM:
  case AARCH64_INS_UBFM:
  case AARCH64_INS_SBFM: {
    const auto Word = readLE<uint32_t>(I.Raw->bytes);
    const unsigned R = (Word >> kBitfieldRotateShift) & kBitfieldImmediateMask;
    const unsigned S = (Word >> kBitfieldEndShift) & kBitfieldImmediateMask;
    T.Begin = S < R ? Width - R : 0;
    T.SourceBegin = S < R ? 0 : R;
    T.End = T.Begin + S - T.SourceBegin + 1;
    T.Form = I.Id == AARCH64_INS_SBFM ? Transfer::SignExtend : Transfer::Field;
    if (I.Id == AARCH64_INS_BFM) {
      T.Form = Transfer::Insert;
      T.SecondReg = Dest;
    }
    return T;
  }
  case AARCH64_INS_EXTR:
    T.Form = Transfer::Pair;
    T.SecondReg = D.op_count > 2 && D.operands[2].type == AARCH64_OP_REG
                      ? D.operands[2].reg
                      : T.FirstReg;
    T.SourceBegin = (readLE<uint32_t>(I.Raw->bytes) >> kBitfieldEndShift) &
                    kBitfieldImmediateMask;
    return T;
  case AARCH64_INS_REV:
  case AARCH64_INS_REV16:
  case AARCH64_INS_REV32:
    T.Form = Transfer::Reverse;
    T.End = I.Id == AARCH64_INS_REV16   ? sizeof(uint16_t) * CHAR_BIT
            : I.Id == AARCH64_INS_REV32 ? sizeof(uint32_t) * CHAR_BIT
                                        : Width;
    return T;
  case AARCH64_INS_CSEL:
    if (D.op_count != 3 || D.operands[2].type != AARCH64_OP_REG)
      return std::nullopt;
    T.SecondReg = D.operands[2].reg;
    if (T.FirstReg != T.SecondReg && D.cc != AArch64CC_AL &&
        D.cc != AArch64CC_NV)
      T.Form = Transfer::Conditional;
    return T;
  default:
    return std::nullopt;
  }
  if (D.op_count == 2 && (I.Id == AARCH64_INS_ORN || I.Id == AARCH64_INS_ORR))
    T.FirstReg = Zero;
  else if (D.op_count != 3)
    return std::nullopt;
  const auto &Right = D.operands[D.op_count - 1];
  T.Form = Transfer::Logical;
  if (Right.type == AARCH64_OP_IMM)
    T.Immediate = Right.imm;
  else if (Right.type == AARCH64_OP_REG && Right.ext == AARCH64_EXT_INVALID &&
           (Right.shift.type == AARCH64_SFT_INVALID ||
            Right.shift.type == AARCH64_SFT_LSL ||
            Right.shift.type == AARCH64_SFT_LSR ||
            Right.shift.type == AARCH64_SFT_ASR ||
            Right.shift.type == AARCH64_SFT_ROR)) {
    T.SecondReg = Right.reg;
    T.Shift = Right.shift.type;
    T.SourceBegin = Right.shift.value;
  } else
    return std::nullopt;
  return T;
}

std::optional<RegisterByteTransfer> registerByteTransfer(const DecodedInsn &I) {
  using Lane = RegisterByteTransfer::Lane;
  const auto T = registerBitTransfer(I);
  if (!T)
    return std::nullopt;
  RegisterByteTransfer Bytes{T->Destination, T->FirstReg, T->SecondReg};
  // Project the bit rule onto intact input bytes for byte-only clients.
  const auto Symbol = [&](Source S) {
    const bool Second = S.From == Transfer::Second;
    const auto Reg = Second ? T->SecondReg : T->FirstReg;
    if (Reg == AARCH64_REG_XZR || Reg == AARCH64_REG_WZR)
      return -Expr::Literal;
    return int(S.Index + 1 + (Second ? Transfer::Bits : 0));
  };
  for (unsigned B = 0; B < T->Width / CHAR_BIT; ++B) {
    if (T->Form == Transfer::Conditional) {
      Bytes.Lanes[B] = {Lane::Both, static_cast<uint8_t>(B)};
      continue;
    }
    int Start = 0;
    for (unsigned J = 0; J < CHAR_BIT; ++J) {
      const auto E = T->bit(B * CHAR_BIT + J);
      const int V = E.evaluate(Symbol(E.Left), Symbol(E.Right)).Symbol;
      if (!J)
        Start = V;
      if (Start <= 0 || Start >= Expr::Literal || (Start - 1) % CHAR_BIT ||
          V != Start + int(J))
        break;
      if (J + 1 == CHAR_BIT) {
        const auto Pos = unsigned(Start - 1);
        Bytes.Lanes[B] = {
            Pos < Transfer::Bits ? Lane::First : Lane::Second,
            static_cast<uint8_t>((Pos % Transfer::Bits) / CHAR_BIT)};
      }
    }
  }
  return Bytes;
}
} // namespace neverd::aarch64
