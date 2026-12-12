//===- AArch64DecodeSystem.h - System instructions -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Native system register, PSTATE, SYS alias and barrier operands.

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODESYSTEM_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODESYSTEM_H

#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <capstone/capstone.h>
#include <cstdint>
#include <string_view>

namespace neverd::a64native {

consteval unsigned systemAliasId(std::string_view Mnemonic) {
  if (Mnemonic == "dc")
    return AARCH64_INS_ALIAS_DC;
  if (Mnemonic == "ic")
    return AARCH64_INS_ALIAS_IC;
  if (Mnemonic == "at")
    return AARCH64_INS_ALIAS_AT;
  if (Mnemonic == "tlbi")
    return AARCH64_INS_ALIAS_TLBI;
  return AARCH64_INS_INVALID;
}

/// Only decode named SYS operations. Reuse the same encoding and register
/// policy as the instruction renderer, including operand-less invalidations.
inline bool decodeSysAlias(uint32_t Word, va_t Addr, cs_insn &Insn,
                           cs_detail &Detail) {
  const unsigned Field = (Word >> 5) & 0x3fffu;
  unsigned Alias;
  bool TakesReg;
  switch (Field) {
#define NEVERD_A64_SYS_ALIAS(Mnemonic, Name, Encoding, TakesRegister)          \
  case Encoding:                                                               \
    static_assert(systemAliasId(Mnemonic) != AARCH64_INS_INVALID);             \
    Alias = systemAliasId(Mnemonic);                                           \
    TakesReg = TakesRegister;                                                  \
    break;
#include "neverd/ir/intrinsics/AArch64/AArch64SystemOperands.def"
  default:
    return false;
  }
  auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_SYS);
  setAlias(Insn, Alias);
  auto &Op = A.operands[0];
  if (Alias == AARCH64_INS_ALIAS_TLBI || Alias == AARCH64_INS_ALIAS_IC) {
    clearOp(Op);
    Op.type = AARCH64_OP_SYSREG;
    Op.sysop.sub_type =
        Alias == AARCH64_INS_ALIAS_IC ? AARCH64_OP_IC : AARCH64_OP_TLBI;
    Op.sysop.reg.raw_val = Field;
  } else {
    setSysAlias(Op,
                Alias == AARCH64_INS_ALIAS_AT ? AARCH64_OP_AT : AARCH64_OP_DC,
                Field);
  }
  A.op_count = 1;
  if (TakesReg) {
    setReg(A.operands[1], gpr(Word & 31u, true));
    A.operands[1].access = CS_AC_READ;
    ++A.op_count;
  }
  return true;
}

/// Generic SYS/SYSL operands for the CRn=12 system control space.
/// The no-source spelling of SYS drops Rt; SYSL always names its result.
inline bool decodeSystemControl(uint32_t Word, va_t Addr, cs_insn &Insn,
                                cs_detail &Detail) {
  const bool Read = Word & (1u << 21);
  const unsigned Rt = Word & 31u;
  auto &A = begin(Insn, Detail, Word, Addr,
                  Read ? AARCH64_INS_SYSL : AARCH64_INS_SYS);
  if (Read) {
    setReg(A.operands[0], gpr(Rt, true));
    A.operands[0].access = CS_AC_WRITE;
    ++A.op_count;
  }
  auto Add = [&](unsigned Imm, aarch64_op_type Type) {
    auto &Op = A.operands[A.op_count++];
    setImm(Op, Imm);
    Op.type = Type;
    Op.access = CS_AC_READ;
  };
  Add((Word >> 16) & 7u, AARCH64_OP_IMM);
  Add((Word >> 12) & 15u, AARCH64_OP_CIMM);
  Add((Word >> 8) & 15u, AARCH64_OP_CIMM);
  Add((Word >> 5) & 7u, AARCH64_OP_IMM);
  if (!Read) {
    if (Rt == 31)
      setAlias(Insn, AARCH64_INS_ALIAS_SYS);
    else {
      auto &Op = A.operands[A.op_count++];
      setReg(Op, gpr(Rt, true));
      Op.access = CS_AC_READ;
    }
  }
  return true;
}

inline bool decodeSystem(uint32_t Word, va_t Addr, cs_insn &Insn,
                         cs_detail &Detail) {
  // op0=2/3: all system register names, including unnamed encodings,
  // have the same operand layout. Preserve the full field for NZCV/FPCR/FPSR.
  if (Word & (1u << 20)) {
    const bool Read = Word & (1u << 21);
    auto &A = begin(Insn, Detail, Word, Addr,
                    Read ? AARCH64_INS_MRS : AARCH64_INS_MSR);
    A.op_count = 2;
    auto &Sys = A.operands[Read ? 1 : 0];
    clearOp(Sys);
    Sys.type = AARCH64_OP_SYSREG;
    Sys.sysop.sub_type = Read ? AARCH64_OP_REG_MRS : AARCH64_OP_REG_MSR;
    Sys.sysop.reg.raw_val = (Word >> 5) & 0xffffu;
    // Capstone's flag-writing register set also includes writes to the
    // PMU overflow flags. Only a genuine NZCV write lifts as NZCV.
    if (!Read) {
      switch (Sys.sysop.reg.raw_val) {
      case AARCH64_SYSREG_NZCV:
      case AARCH64_SYSREG_PMOVSCLR_EL0:
      case AARCH64_SYSREG_PMOVSSET_EL0:
      case AARCH64_SYSREG_SPMOVSCLR_EL0:
      case AARCH64_SYSREG_SPMOVSSET_EL0:
        A.update_flags = true;
        break;
      }
    }
    auto &Rt = A.operands[Read ? 0 : 1];
    setReg(Rt, gpr(Word & 31u, true));
    Rt.access = Read ? CS_AC_WRITE : CS_AC_READ;
    return true;
  }
  if ((Word & 0xffd8f000u) == 0xd508c000u)
    return decodeSystemControl(Word, Addr, Insn, Detail);
  if ((Word & ~0x20u) == 0xd509729fu) {
    begin(Insn, Detail, Word, Addr, AARCH64_INS_BRB);
    return true;
  }
  if ((Word & ~0x3fu) == 0xd5031000u) {
    auto &A = begin(Insn, Detail, Word, Addr,
                    Word & 32u ? AARCH64_INS_WFIT : AARCH64_INS_WFET);
    A.op_count = 1;
    setReg(A.operands[0], gpr(Word & 31u, true));
    A.operands[0].access = CS_AC_READ;
    return true;
  }
  if ((Word & 0xfff80000u) == 0xd5080000u)
    return decodeSysAlias(Word, Addr, Insn, Detail);

  const unsigned CRm = (Word >> 8) & 15u;
  if ((Word & 0xfff8f01fu) == 0xd500401fu) {
    // SVCR aliases use CRm<2:1> for the affected state and bit 0 for
    // start/stop. Only the qualified start forms expose a typed operand.
    if ((Word & ~0x700u) == 0xd503407fu && CRm >= 2) {
      const bool Start = CRm & 1;
      auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_MSR);
      setAlias(Insn,
               Start ? AARCH64_INS_ALIAS_SMSTART : AARCH64_INS_ALIAS_SMSTOP);
      if (Start && CRm != 7) {
        A.op_count = 1;
        setSysAlias(A.operands[0], AARCH64_OP_SVCR, CRm >> 1);
      }
      return true;
    }
    // Four-bit PSTATE immediates have no opcode embedded in CRm.
    const unsigned Field = ((Word >> 13) & 0x38u) | ((Word >> 5) & 7u);
    switch (Field) {
    case AARCH64_PSTATEIMM0_15_UAO:
    case AARCH64_PSTATEIMM0_15_PAN:
    case AARCH64_PSTATEIMM0_15_SPSEL:
    case AARCH64_PSTATEIMM0_15_SSBS:
    case AARCH64_PSTATEIMM0_15_DIT:
    case AARCH64_PSTATEIMM0_15_TCO:
    case AARCH64_PSTATEIMM0_15_DAIFSET:
    case AARCH64_PSTATEIMM0_15_DAIFCLR:
      break;
    default:
      return false;
    }
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_MSR);
    A.op_count = 2;
    setSysAlias(A.operands[0], AARCH64_OP_PSTATEIMM0_15, Field);
    setImm(A.operands[1], CRm);
    A.operands[1].access = CS_AC_READ;
    return true;
  }
  if (Word == 0xd50330ffu) {
    begin(Insn, Detail, Word, Addr, AARCH64_INS_SB);
    return true;
  }
  unsigned Id;
  switch (Word & ~0xf00u) {
  case 0xd503309fu:
    Id = AARCH64_INS_DSB;
    break;
  case 0xd50330bfu:
    Id = AARCH64_INS_DMB;
    break;
  case 0xd50330dfu:
    Id = AARCH64_INS_ISB;
    break;
  default:
    return false;
  }
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  if (Id == AARCH64_INS_ISB && CRm == 15)
    setAlias(Insn, AARCH64_INS_ALIAS_ISB);
  else if (Id == AARCH64_INS_DSB && (CRm == 0 || CRm == 4 || CRm == 12))
    setAlias(Insn, CRm == 0   ? AARCH64_INS_ALIAS_SSBB
                   : CRm == 4 ? AARCH64_INS_ALIAS_PSSBB
                              : AARCH64_INS_ALIAS_DFB);
  else {
    A.op_count = 1;
    setSysAlias(A.operands[0],
                Id == AARCH64_INS_ISB ? AARCH64_OP_ISB : AARCH64_OP_DB, CRm);
  }
  return true;
}

} // namespace neverd::a64native

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODESYSTEM_H
