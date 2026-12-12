//===- AArch64DecodeSVE.h - SVE register-state transfers -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Native scalable vector, predicate and first-fault state operands.

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODESVE_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODESVE_H

#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <capstone/capstone.h>
#include <cstdint>

namespace neverd::a64native {

inline void setPredicate(cs_aarch64_op &Op, unsigned Index, cs_ac_type Access) {
  clearOp(Op);
  Op.type = AARCH64_OP_PRED;
  Op.pred.reg = static_cast<aarch64_reg>(AARCH64_REG_P0 + Index);
  Op.pred.imm_index = -1;
  Op.access = Access;
}

/// Preserve a signed displacement in units of VL (or PL), not a byte
/// displacement at an assumed vector length. The immediate is split 6:3.
inline bool decodeSVETransfer(uint32_t Word, va_t Addr, cs_insn &Insn,
                              cs_detail &Detail) {
  const bool Vector = Word & (1u << 14);
  const unsigned Rt = Word & 31u;
  if (!Vector && Rt >= 16)
    return false;
  const bool Load = !(Word & (1u << 30));
  const int64_t Field = (((Word >> 16) & 63u) << 3) | ((Word >> 10) & 7u);
  auto &A =
      begin(Insn, Detail, Word, Addr, Load ? AARCH64_INS_LDR : AARCH64_INS_STR);
  if (!Field)
    setAlias(Insn, Load ? AARCH64_INS_ALIAS_LDR : AARCH64_INS_ALIAS_STR);
  A.op_count = 2;
  const cs_ac_type Access = Load ? CS_AC_WRITE : CS_AC_READ;
  if (Vector) {
    setReg(A.operands[0], static_cast<aarch64_reg>(AARCH64_REG_Z0 + Rt));
    A.operands[0].access = Access;
  } else
    setPredicate(A.operands[0], Rt, Access);
  setMem(A.operands[1], gprSP((Word >> 5) & 31u, true), (Field ^ 256) - 256);
  A.operands[1].access = Load ? CS_AC_READ : CS_AC_WRITE;
  return true;
}

inline bool decodeSVEState(uint32_t Word, va_t Addr, cs_insn &Insn,
                           cs_detail &Detail) {
  if ((Word & 0xfffff000u) == 0x04bf5000u) {
    const int64_t Imm = (Word >> 5) & 63u;
    auto &A = begin(Insn, Detail, Word, Addr,
                    Word & 0x800u ? AARCH64_INS_RDSVL : AARCH64_INS_RDVL);
    A.op_count = 2;
    setReg(A.operands[0], gpr(Word & 31u, true));
    A.operands[0].access = CS_AC_WRITE;
    setImm(A.operands[1], (Imm ^ 32) - 32);
    A.operands[1].access = CS_AC_READ;
    return true;
  }
  unsigned Id;
  if ((Word & 0xfffffff0u) == 0x2518e400u)
    Id = AARCH64_INS_PFALSE;
  else if ((Word & 0xfffffff0u) == 0x2519f000u)
    Id = AARCH64_INS_RDFFR;
  else if ((Word & 0xfffffe1fu) == 0x25289000u)
    Id = AARCH64_INS_WRFFR;
  else
    return false;
  const bool Source = Id == AARCH64_INS_WRFFR;
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  A.op_count = 1;
  setPredicate(A.operands[0], (Source ? Word >> 5 : Word) & 15u,
               Source ? CS_AC_READ : CS_AC_WRITE);
  A.operands[0].vas = AARCH64LAYOUT_VL_B;
  return true;
}

/// Matrix slice and lookup-table storage have different operand kinds.
/// In particular ZA is not a Z register. Surface the real SME operand so
/// an unsupported slice lift remains a refusal, never an ordinary LDR.
inline bool decodeSMETransfer(uint32_t Word, va_t Addr, cs_insn &Insn,
                              cs_detail &Detail) {
  const bool Table = (Word & 0xffdffc1fu) == 0xe11f8000u;
  if (!Table && (Word & 0xffdf9c10u) != 0xe1000000u)
    return false;
  const bool Store = Word & (1u << 21);
  const unsigned Offset = Word & 15u;
  auto &A = begin(Insn, Detail, Word, Addr,
                  Store ? AARCH64_INS_STR : AARCH64_INS_LDR);
  A.op_count = 2;
  auto &Op = A.operands[0];
  if (Table)
    setReg(Op, AARCH64_REG_ZT0);
  else {
    // The lift rejection carries the instruction name even without a
    // rendered listing. Keep the slice itself in the typed operand.
    setMnem(Insn, Store ? "str" : "ldr");
    if (!Offset)
      setAlias(Insn, Store ? AARCH64_INS_ALIAS_STR : AARCH64_INS_ALIAS_LDR);
    clearOp(Op);
    Op.type = AARCH64_OP_SME;
    Op.sme.type = AARCH64_SME_OP_TILE_VEC;
    Op.sme.tile = AARCH64_REG_ZA;
    Op.sme.slice_reg = gpr(12 + ((Word >> 13) & 3u), false);
    Op.sme.slice_offset.imm = Offset;
  }
  Op.access = Store ? CS_AC_READ : CS_AC_WRITE;
  setMem(A.operands[1], gprSP((Word >> 5) & 31u, true), Offset);
  A.operands[1].access = Store ? CS_AC_WRITE : CS_AC_READ;
  return true;
}

} // namespace neverd::a64native

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODESVE_H
