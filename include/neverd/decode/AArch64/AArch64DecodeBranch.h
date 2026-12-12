//===- AArch64DecodeBranch.h - Native decode of branches -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Operand decode of the AArch64 control-flow and system classes: selected
/// HINT aliases, PC-relative and register branches, ERET, UDF and the
/// exception-generation instructions. The caller dispatches the HINT
/// class before the rest of the system instructions. Include
/// neverd/decode/AArch64/AArch64NativeDecode.h instead of this header.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODEBRANCH_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODEBRANCH_H

#include "neverd/Common.h"
#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <capstone/capstone.h>
#include <cstdint>

namespace neverd {
namespace a64native {

/// HINT aliases share an instruction id but not their implicit effects.
/// Preserve the alias even for NOP: consumers also identify landing pads and
/// padding by alias_id. Unknown hints must still take the full decoder.
inline bool decodeHint(uint32_t Word, va_t Addr, cs_insn &Insn,
                       cs_detail &Detail) {
  unsigned Alias;
  switch (Word) {
  case 0xd503201fu:
    Alias = AARCH64_INS_ALIAS_NOP;
    break;
  case 0xd503203fu:
    Alias = AARCH64_INS_ALIAS_YIELD;
    break;
  case 0xd503205fu:
    Alias = AARCH64_INS_ALIAS_WFE;
    break;
  case 0xd503207fu:
    Alias = AARCH64_INS_ALIAS_WFI;
    break;
  case 0xd503209fu:
    Alias = AARCH64_INS_ALIAS_SEV;
    break;
  case 0xd50320bfu:
    Alias = AARCH64_INS_ALIAS_SEVL;
    break;
  case 0xd50320dfu:
    Alias = AARCH64_INS_ALIAS_DGH;
    break;
  case 0xd503227fu:
    Alias = AARCH64_INS_ALIAS_GCSB;
    break;
  case 0xd503221fu:
    Alias = AARCH64_INS_ALIAS_ESB;
    break;
  case 0xd503223fu:
    Alias = AARCH64_INS_ALIAS_PSB;
    break;
  case 0xd503225fu: {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_TSB);
    A.op_count = 1;
    setSysAlias(A.operands[0], AARCH64_OP_TSB, AARCH64_TSB_CSYNC);
    return true;
  }
  case 0xd503229fu:
    Alias = AARCH64_INS_ALIAS_CSDB;
    break;
  case 0xd50322dfu:
    Alias = AARCH64_INS_ALIAS_CLRBHB;
    break;
#define NEVERD_A64_PAUTH_HINT(Name, Encoding, Id, Pointer, Modifier)           \
  case Encoding:                                                               \
    Alias = AARCH64_INS_ALIAS_##Name;                                          \
    break;
#define NEVERD_A64_PAUTH_STRIP_HINT(Name, Encoding, Id, Pointer)               \
  NEVERD_A64_PAUTH_HINT(Name, Encoding, Id, Pointer, Zero)
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.def"
  default:
    // BTI, BTI c, BTI j and BTI jc vary only in bits [7:6].
    if ((Word & ~0xc0u) != 0xd503241fu)
      return false;
    Alias = AARCH64_INS_ALIAS_BTI;
    break;
  }

  cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_HINT);
  setAlias(Insn, Alias);
  if (Alias == AARCH64_INS_ALIAS_BTI && (Word & 0xc0u)) {
    A.op_count = 1;
    setSysAlias(A.operands[0], AARCH64_OP_BTI, (Word >> 5) & 6u);
  } else if (Alias == AARCH64_INS_ALIAS_PSB) {
    A.op_count = 1;
    setSysAlias(A.operands[0], AARCH64_OP_PSB, AARCH64_PSB_CSYNC);
  }
  return true;
}

/// Control flow.  Capstone surfaces the branch target as an absolute VA in
/// operands[0] (or [1]/[2] for the compare/test-and-branch forms) and the
/// condition of a `b.cond` in cc; the lifter reads exactly those.  RET/BR/BLR
/// reuse the fixed-width masks already proven bit-exact in the classifier
/// (the PAC-authenticated RETAA/BRAA/... forms have distinct ids and are
/// excluded by the reserved-bit portion of the mask, so Capstone handles
/// them).
inline bool decodeControlFlow(uint32_t Word, va_t Addr, cs_insn &Insn,
                              cs_detail &Detail) {
  auto sext = [](uint32_t V, unsigned Bits) -> int64_t {
    int64_t X = static_cast<int64_t>(V);
    int64_t M = int64_t(1) << (Bits - 1);
    return (X ^ M) - M;
  };
  auto pcRel = [&](uint32_t ImmField, unsigned Bits) -> int64_t {
    return static_cast<int64_t>(Addr) + (sext(ImmField, Bits) << 2);
  };

  // B (unconditional): bits[31:26]==0b000101.
  if ((Word >> 26) == 0x05u) {
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_B);
    A.op_count = 1;
    setImm(A.operands[0], pcRel(Word & 0x03FFFFFFu, 26));
    A.operands[0].access = CS_AC_READ;
    return true;
  }
  // BL: bits[31:26]==0b100101.
  if ((Word >> 26) == 0x25u) {
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_BL);
    A.op_count = 1;
    setImm(A.operands[0], pcRel(Word & 0x03FFFFFFu, 26));
    A.operands[0].access = CS_AC_READ;
    return true;
  }
  // B.cond: bits[31:24]==0x54, bit4==0 (bit4==1 is ARMv8.8 BC.cond, id 53,
  // declined).  cc = bits[3:0].
  if ((Word >> 24) == 0x54u && ((Word >> 4) & 1u) == 0u) {
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_B);
    A.cc = static_cast<AArch64CC_CondCode>(Word & 0xFu);
    A.op_count = 1;
    setImm(A.operands[0], pcRel((Word >> 5) & 0x7FFFFu, 19));
    A.operands[0].access = CS_AC_READ;
    return true;
  }
  // CBZ / CBNZ: bits[30:25]==0b011010, bit24 selects Z(0)/NZ(1).  sf=bit31.
  if (((Word >> 25) & 0x3Fu) == 0x1Au) {
    const bool Is64 = (Word >> 31) & 1u;
    const bool IsNZ = (Word >> 24) & 1u;
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr,
                          IsNZ ? AARCH64_INS_CBNZ : AARCH64_INS_CBZ);
    A.op_count = 2;
    setReg(A.operands[0], gpr(Word & 0x1Fu, Is64));
    A.operands[0].access = CS_AC_READ;
    setImm(A.operands[1], pcRel((Word >> 5) & 0x7FFFFu, 19));
    A.operands[1].access = CS_AC_READ;
    return true;
  }
  // TBZ / TBNZ: bits[30:25]==0b011011, bit24 selects Z(0)/NZ(1).  The tested
  // register is X when the high bit index (b5=bit31) is set, else W; the bit
  // position is b5:b40 (bits[23:19]); the target is a 14-bit PC-rel offset.
  if (((Word >> 25) & 0x3Fu) == 0x1Bu) {
    const bool IsNZ = (Word >> 24) & 1u;
    const unsigned B5 = (Word >> 31) & 1u;
    const unsigned B40 = (Word >> 19) & 0x1Fu;
    const unsigned BitPos = (B5 << 5) | B40;
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr,
                          IsNZ ? AARCH64_INS_TBNZ : AARCH64_INS_TBZ);
    A.op_count = 3;
    setReg(A.operands[0], gpr(Word & 0x1Fu, /*Is64=*/B5 != 0));
    A.operands[0].access = CS_AC_READ;
    setImm(A.operands[1], static_cast<int64_t>(BitPos));
    A.operands[1].access = CS_AC_READ;
    setImm(A.operands[2], pcRel((Word >> 5) & 0x3FFFu, 14));
    A.operands[2].access = CS_AC_READ;
    return true;
  }
  // RET {Xn}: 0xD65F0000 | (Rn<<5), excluding RETAA/RETAB (bits[11:10]).
  if ((Word & 0xFFFFFC1Fu) == 0xD65F0000u) {
    const unsigned Rn = (Word >> 5) & 0x1Fu;
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_RET);
    if (Rn == 30) {
      Insn.is_alias = true; // Capstone renders the Rn==LR form as `ret`.
      A.op_count = 0;
    } else {
      A.op_count = 1;
      setReg(A.operands[0], gpr(Rn, /*Is64=*/true));
      A.operands[0].access = CS_AC_READ;
    }
    return true;
  }
  // BR Xn: 0xD61F0000 | (Rn<<5), excluding BRAA/BRAB.
  if ((Word & 0xFFFFFC1Fu) == 0xD61F0000u) {
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_BR);
    A.op_count = 1;
    setReg(A.operands[0], gpr((Word >> 5) & 0x1Fu, /*Is64=*/true));
    A.operands[0].access = CS_AC_READ;
    return true;
  }
  // BLR Xn: 0xD63F0000 | (Rn<<5), excluding BLRAA/BLRAB.
  if ((Word & 0xFFFFFC1Fu) == 0xD63F0000u) {
    cs_aarch64 &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_BLR);
    A.op_count = 1;
    setReg(A.operands[0], gpr((Word >> 5) & 0x1Fu, /*Is64=*/true));
    A.operands[0].access = CS_AC_READ;
    return true;
  }
  if (Word == 0xd69f03e0u) {
    begin(Insn, Detail, Word, Addr, AARCH64_INS_ERET);
    return true;
  }
  // UDF encodes its immediate in bits [15:0], unlike exception generation.
  unsigned Id;
  unsigned Imm = (Word >> 5) & 0xffffu;
  switch (Word & 0xffe0001fu) {
  case 0xd4400000u:
    Id = AARCH64_INS_HLT;
    break;
  case 0xd4200000u:
    Id = AARCH64_INS_BRK;
    break;
  case 0xd4000001u:
    Id = AARCH64_INS_SVC;
    break;
  case 0xd4000002u:
    Id = AARCH64_INS_HVC;
    break;
  case 0xd4000003u:
    Id = AARCH64_INS_SMC;
    break;
  default:
    if (Word > 0xffffu)
      return false;
    Id = AARCH64_INS_UDF;
    Imm = Word;
    break;
  }
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  A.op_count = 1;
  setImm(A.operands[0], Imm);
  A.operands[0].access = CS_AC_READ;
  return true;
}

} // namespace a64native
} // namespace neverd

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODEBRANCH_H
