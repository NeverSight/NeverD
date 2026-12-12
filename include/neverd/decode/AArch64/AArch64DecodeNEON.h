//===- AArch64DecodeNEON.h - Advanced SIMD register forms -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Native vector register, lane, crypto and permutation operands.

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODENEON_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODENEON_H

#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <bit>
#include <capstone/capstone.h>
#include <cstdint>

namespace neverd::a64native {

/// Size is the two-bit log2 of the lane width in bytes, not a register
/// width. A lane operand always names a Q register, even on a D result.
inline AArch64Layout_VectorLayout vectorLayout(unsigned Size, bool Q) {
  static constexpr AArch64Layout_VectorLayout Layout[][4] = {
      {AARCH64LAYOUT_VL_8B, AARCH64LAYOUT_VL_4H, AARCH64LAYOUT_VL_2S,
       AARCH64LAYOUT_VL_1D},
      {AARCH64LAYOUT_VL_16B, AARCH64LAYOUT_VL_8H, AARCH64LAYOUT_VL_4S,
       AARCH64LAYOUT_VL_2D}};
  return Layout[Q][Size];
}

inline void setVector(cs_aarch64_op &Op, unsigned R, unsigned Size, bool Q,
                      cs_ac_type Access = CS_AC_READ) {
  setReg(Op, fpReg(R, Q ? 16 : 8));
  Op.vas = vectorLayout(Size, Q);
  Op.access = Access;
  Op.is_vreg = true;
}

/// In list and modified-immediate operands the decoder uses the full
/// Q register id even when the arrangement describes its lower half.
inline void setFullVector(cs_aarch64_op &Op, unsigned R, unsigned Size, bool Q,
                          cs_ac_type Access) {
  setVector(Op, R, Size, true, Access);
  Op.vas = vectorLayout(Size, Q);
}

inline void setLane(cs_aarch64_op &Op, unsigned R, unsigned Size,
                    unsigned Index, cs_ac_type Access = CS_AC_READ) {
  setReg(Op, fpReg(R, 16));
  Op.vas = static_cast<AArch64Layout_VectorLayout>(8u << Size);
  Op.vector_index = Index;
  Op.access = Access;
  Op.is_vreg = true;
}

/// SHA rounds use Qd and a scalar Sn (SHA-1) or Qn (SHA-2).
/// Schedule operations use vector operands throughout.
inline bool decodeCrypto(uint32_t Word, va_t Addr, cs_insn &Insn,
                         cs_detail &Detail) {
  const unsigned Rd = Word & 31u, Rn = (Word >> 5) & 31u;
  if ((Word & 0xffffcc00u) == 0x4e284800u) {
    static constexpr unsigned Ids[] = {AARCH64_INS_AESE, AARCH64_INS_AESD,
                                       AARCH64_INS_AESMC, AARCH64_INS_AESIMC};
    const unsigned Op = (Word >> 12) & 3u;
    auto &A = begin(Insn, Detail, Word, Addr, Ids[Op]);
    Detail.writeback = Op < 2;
    A.op_count = 2;
    setVector(A.operands[0], Rd, 0, true,
              Op < 2 ? CS_AC_READ_WRITE : CS_AC_WRITE);
    setVector(A.operands[1], Rn, 0, true);
    return true;
  }
  if ((Word & 0xfffffc00u) == 0x5e280800u) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_SHA1H);
    A.op_count = 2;
    setReg(A.operands[0], fpReg(Rd, 4));
    setReg(A.operands[1], fpReg(Rn, 4));
    A.operands[0].access = CS_AC_WRITE;
    A.operands[1].access = CS_AC_READ;
    return true;
  }
  // SHA-3 instructions have a write-only destination. Ra and the
  // rotation amount occupy overlapping fields in the four-operand forms.
  const bool ThreeInputs = (Word & 0xffc08000u) == 0xce000000u;
  const bool Rotate = (Word & 0xffe00000u) == 0xce800000u;
  if (ThreeInputs || Rotate || (Word & 0xffe0fc00u) == 0xce608c00u) {
    const unsigned Id =
        ThreeInputs ? (Word & (1u << 21) ? AARCH64_INS_BCAX : AARCH64_INS_EOR3)
                    : (Rotate ? AARCH64_INS_XAR : AARCH64_INS_RAX1);
    auto &A = begin(Insn, Detail, Word, Addr, Id);
    const unsigned Size = ThreeInputs ? 0 : 3;
    setVector(A.operands[0], Rd, Size, true, CS_AC_WRITE);
    setVector(A.operands[1], Rn, Size, true);
    setVector(A.operands[2], (Word >> 16) & 31u, Size, true);
    A.op_count = 3;
    if (ThreeInputs)
      setVector(A.operands[A.op_count++], (Word >> 10) & 31u, Size, true);
    else if (Rotate) {
      setImm(A.operands[3], (Word >> 10) & 63u);
      A.operands[3].access = CS_AC_READ;
      ++A.op_count;
    }
    return true;
  }
  const unsigned Size = Word >> 31 ? 3 : 2;
  unsigned Id, ScalarBytes = 0;
  bool Two = false;
  switch (Word & 0xffe0fc00u) {
  case 0x5e000000u:
    Id = AARCH64_INS_SHA1C;
    ScalarBytes = 4;
    break;
  case 0x5e001000u:
    Id = AARCH64_INS_SHA1P;
    ScalarBytes = 4;
    break;
  case 0x5e002000u:
    Id = AARCH64_INS_SHA1M;
    ScalarBytes = 4;
    break;
  case 0x5e003000u:
    Id = AARCH64_INS_SHA1SU0;
    break;
  case 0x5e004000u:
    Id = AARCH64_INS_SHA256H;
    ScalarBytes = 16;
    break;
  case 0x5e005000u:
    Id = AARCH64_INS_SHA256H2;
    ScalarBytes = 16;
    break;
  case 0x5e006000u:
    Id = AARCH64_INS_SHA256SU1;
    break;
  case 0xce608000u:
    Id = AARCH64_INS_SHA512H;
    ScalarBytes = 16;
    break;
  case 0xce608400u:
    Id = AARCH64_INS_SHA512H2;
    ScalarBytes = 16;
    break;
  case 0xce608800u:
    Id = AARCH64_INS_SHA512SU1;
    break;
  default:
    Two = true;
    switch (Word & 0xfffffc00u) {
    case 0x5e281800u:
      Id = AARCH64_INS_SHA1SU1;
      break;
    case 0x5e282800u:
      Id = AARCH64_INS_SHA256SU0;
      break;
    case 0xcec08000u:
      Id = AARCH64_INS_SHA512SU0;
      break;
    default:
      return false;
    }
  }
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  Detail.writeback = true;
  A.op_count = Two ? 2 : 3;
  if (ScalarBytes) {
    setReg(A.operands[0], fpReg(Rd, 16));
    setReg(A.operands[1], fpReg(Rn, ScalarBytes));
    A.operands[0].access = CS_AC_READ_WRITE;
    A.operands[1].access = CS_AC_READ;
  } else {
    setVector(A.operands[0], Rd, Size, true, CS_AC_READ_WRITE);
    setVector(A.operands[1], Rn, Size, true);
  }
  if (!Two)
    setVector(A.operands[2], (Word >> 16) & 31u, Size, true);
  return true;
}

inline bool decodeVectorCopy(uint32_t Word, va_t Addr, cs_insn &Insn,
                             cs_detail &Detail) {
  const unsigned Imm5 = (Word >> 16) & 31u;
  if (!(Imm5 & 15u))
    return false;
  const unsigned Size = std::countr_zero(Imm5);
  const unsigned Lane = Imm5 >> (Size + 1);
  const bool Q = Word & (1u << 30);
  const unsigned Rd = Word & 31u, Rn = (Word >> 5) & 31u;
  const unsigned Imm4 = (Word >> 11) & 15u;
  if ((Word & 0xffe08400u) == 0x6e000400u) {
    // INS (element); source and destination indices use different fields.
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_INS);
    setAlias(Insn, AARCH64_INS_ALIAS_MOV);
    A.op_count = 2;
    Detail.writeback = true;
    setLane(A.operands[0], Rd, Size, Lane, CS_AC_READ_WRITE);
    setLane(A.operands[1], Rn, Size, Imm4 >> Size);
    return true;
  }
  if ((Word & 0xffe0fc00u) == 0x5e000400u) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_MOV);
    A.op_count = 2;
    setReg(A.operands[0], fpReg(Rd, 1u << Size));
    A.operands[0].access = CS_AC_WRITE;
    setLane(A.operands[1], Rn, Size, Lane);
    return true;
  }
  if ((Word & 0xbfe08400u) != 0x0e000400u)
    return false;
  if ((Imm4 == 7 && Q == (Size == 3)) || (Imm4 == 5 && Size < (Q ? 3u : 2u))) {
    auto &A = begin(Insn, Detail, Word, Addr,
                    Imm4 == 5 ? AARCH64_INS_SMOV : AARCH64_INS_UMOV);
    if (Imm4 == 7 && Size >= 2)
      setAlias(Insn, AARCH64_INS_ALIAS_MOV);
    A.op_count = 2;
    setReg(A.operands[0], gpr(Rd, Q));
    A.operands[0].access = CS_AC_WRITE;
    setLane(A.operands[1], Rn, Size, Lane);
    return true;
  }
  if (Imm4 == 3 && Q) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_INS);
    setAlias(Insn, AARCH64_INS_ALIAS_MOV);
    A.op_count = 2;
    Detail.writeback = true;
    setLane(A.operands[0], Rd, Size, Lane, CS_AC_READ_WRITE);
    setReg(A.operands[1], gpr(Rn, Size == 3));
    A.operands[1].access = CS_AC_READ;
    return true;
  }
  if (Imm4 > 1 || (!Q && Size == 3))
    return false;
  auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_DUP);
  A.op_count = 2;
  setVector(A.operands[0], Rd, Size, Q, CS_AC_WRITE);
  if (Imm4) {
    setReg(A.operands[1], gpr(Rn, Size == 3));
    A.operands[1].access = CS_AC_READ;
  } else
    setLane(A.operands[1], Rn, Size, Lane);
  return true;
}

inline bool decodeVectorTable(uint32_t Word, va_t Addr, cs_insn &Insn,
                              cs_detail &Detail) {
  const bool Q = Word & (1u << 30);
  const unsigned Rd = Word & 31u, Rn = (Word >> 5) & 31u,
                 Rm = (Word >> 16) & 31u;
  if (Word & (1u << 29)) {
    const unsigned Offset = (Word >> 11) & 15u;
    if (!Q && Offset >= 8)
      return false;
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_EXT);
    A.op_count = 4;
    setVector(A.operands[0], Rd, 0, Q, CS_AC_WRITE);
    setVector(A.operands[1], Rn, 0, Q);
    setVector(A.operands[2], Rm, 0, Q);
    setImm(A.operands[3], Offset);
    A.operands[3].access = CS_AC_READ;
    return true;
  }
  const bool Extend = Word & (1u << 12);
  const unsigned Count = 1 + ((Word >> 13) & 3u);
  auto &A = begin(Insn, Detail, Word, Addr,
                  Extend ? AARCH64_INS_TBX : AARCH64_INS_TBL);
  Detail.writeback = Extend;
  A.op_count = Count + 2;
  setVector(A.operands[0], Rd, 0, Q, Extend ? CS_AC_READ_WRITE : CS_AC_WRITE);
  for (unsigned I = 0; I < Count; ++I) {
    auto &Op = A.operands[I + 1];
    setVector(Op, (Rn + I) & 31u, 0, true);
    Op.is_list_member = true;
  }
  setVector(A.operands[Count + 1], Rm, 0, Q);
  return true;
}

/// Widening unsigned multiply / multiply-add. In the lane form the high
/// bit of Rm belongs to the lane number for halfwords only.
inline bool decodeVectorMulLong(uint32_t Word, va_t Addr, cs_insn &Insn,
                                cs_detail &Detail) {
  const unsigned Size = (Word >> 22) & 3u;
  const bool High = Word & (1u << 30);
  const bool Indexed = Word & (1u << 24);
  if (Size == 3 || (Indexed && Size == 0))
    return false;
  const bool Accumulate = !(Word & (1u << (Indexed ? 15 : 14)));
  const unsigned Id = Accumulate
                          ? (High ? AARCH64_INS_UMLAL2 : AARCH64_INS_UMLAL)
                          : (High ? AARCH64_INS_UMULL2 : AARCH64_INS_UMULL);
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  Detail.writeback = Accumulate;
  A.op_count = 3;
  setVector(A.operands[0], Word & 31u, Size + 1, true,
            Accumulate ? CS_AC_READ_WRITE : CS_AC_WRITE);
  setVector(A.operands[1], (Word >> 5) & 31u, Size, High);
  const unsigned Rm = (Word >> 16) & 31u;
  if (Indexed) {
    const unsigned HL = (((Word >> 11) & 1u) << 1) | ((Word >> 21) & 1u);
    if (Size == 1)
      setLane(A.operands[2], Rm & 15u, Size, (HL << 1) | (Rm >> 4));
    else
      setLane(A.operands[2], Rm, Size, HL);
  } else
    setVector(A.operands[2], Rm, Size, High);
  return true;
}

inline bool decodeVectorRegisters(uint32_t Word, va_t Addr, cs_insn &Insn,
                                  cs_detail &Detail) {
  const bool Q = Word & (1u << 30);
  const unsigned Rd = Word & 31u, Rn = (Word >> 5) & 31u,
                 Rm = (Word >> 16) & 31u;
  unsigned Size = (Word >> 22) & 3u;
  if ((Word & 0xbf20fc00u) == 0x0e20e000u) {
    if (Size != 0 && Size != 3)
      return false;
    auto &A = begin(Insn, Detail, Word, Addr,
                    Q ? AARCH64_INS_PMULL2 : AARCH64_INS_PMULL);
    A.op_count = 3;
    setVector(A.operands[0], Rd, 1, true, CS_AC_WRITE);
    if (Size == 3)
      A.operands[0].vas = AARCH64LAYOUT_VL_1Q;
    setVector(A.operands[1], Rn, Size, Q);
    setVector(A.operands[2], Rm, Size, Q);
    return true;
  }
  if ((Word & 0xbf3ffc00u) == 0x0e31a800u && Size < (Q ? 3u : 2u)) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_SMINV);
    A.op_count = 2;
    setReg(A.operands[0], fpReg(Rd, 1u << Size));
    A.operands[0].access = CS_AC_WRITE;
    setVector(A.operands[1], Rn, Size, Q);
    return true;
  }
  if ((Word & 0xbffffc00u) == 0x2e205800u) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_NOT);
    setAlias(Insn, AARCH64_INS_ALIAS_MVN);
    A.op_count = 2;
    setVector(A.operands[0], Rd, 0, Q, CS_AC_WRITE);
    setVector(A.operands[1], Rn, 0, Q);
    return true;
  }
  if ((Word & 0x9f3ffc00u) == 0x0e200800u) {
    const bool Rev32 = Word & (1u << 29);
    if (Size >= (Rev32 ? 2u : 3u))
      return false;
    auto &A = begin(Insn, Detail, Word, Addr,
                    Rev32 ? AARCH64_INS_REV32 : AARCH64_INS_REV64);
    A.op_count = 2;
    setVector(A.operands[0], Rd, Size, Q, CS_AC_WRITE);
    setVector(A.operands[1], Rn, Size, Q);
    return true;
  }
  if ((Word & 0xff3ffc00u) == 0x0e212800u && Size < 3) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_XTN);
    A.op_count = 2;
    setVector(A.operands[0], Rd, Size, false, CS_AC_WRITE);
    setVector(A.operands[1], Rn, Size + 1, true);
    return true;
  }
  unsigned Id;
  switch (Word & 0xbf20fc00u) {
  case 0x2e209c00u:
    if (Size)
      return false;
    Id = AARCH64_INS_PMUL;
    break;
  case 0x2e208400u:
    Id = AARCH64_INS_SUB;
    break;
  case 0x0e208400u:
    Id = AARCH64_INS_ADD;
    break;
  case 0x0e20bc00u:
    Id = AARCH64_INS_ADDP;
    break;
  case 0x2e208c00u:
    Id = AARCH64_INS_CMEQ;
    break;
  case 0x0e002800u:
    Id = AARCH64_INS_TRN1;
    break;
  case 0x0e006800u:
    Id = AARCH64_INS_TRN2;
    break;
  case 0x0e003800u:
    Id = AARCH64_INS_ZIP1;
    break;
  case 0x0e007800u:
    Id = AARCH64_INS_ZIP2;
    break;
  case 0x0e001800u:
    Id = AARCH64_INS_UZP1;
    break;
  case 0x0e005800u:
    Id = AARCH64_INS_UZP2;
    break;
  case 0x0e201c00u:
    if (Size != 0 && Size != 2)
      return false;
    Id = Size == 0 ? AARCH64_INS_AND : AARCH64_INS_ORR;
    Size = 0;
    break;
  case 0x2e201c00u: {
    static constexpr unsigned Logic[] = {AARCH64_INS_EOR, AARCH64_INS_BSL,
                                         AARCH64_INS_BIT, AARCH64_INS_BIF};
    Id = Logic[Size];
    Size = 0;
    break;
  }
  default:
    return false;
  }
  if (Size == 3 && !Q)
    return false;
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  Detail.writeback =
      Id == AARCH64_INS_BIF || Id == AARCH64_INS_BIT || Id == AARCH64_INS_BSL;
  setVector(A.operands[0], Rd, Size, Q,
            Detail.writeback ? CS_AC_READ_WRITE : CS_AC_WRITE);
  setVector(A.operands[1], Rn, Size, Q);
  if (Id == AARCH64_INS_ORR && Rn == Rm) {
    setAlias(Insn, AARCH64_INS_ALIAS_MOV);
    setMnem(Insn, "mov");
    A.op_count = 2;
  } else {
    A.op_count = 3;
    setVector(A.operands[2], Rm, Size, Q);
  }
  return true;
}

} // namespace neverd::a64native

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODENEON_H
