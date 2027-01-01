//===- AArch64DecodeDispatch.h - Native decode class dispatch -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The single entry point of the Capstone-free AArch64 operand decoder,
/// tryDecode, and the ordered table of encoding-class masks it dispatches on.
///
/// Every mask lives here rather than inside the per-class headers because the
/// order the masks are tested in is part of the decoder's meaning: some class
/// masks overlap, and a word is decoded by the first one that matches.  Each
/// per-class function assumes its mask has already matched and always returns
/// — true when it populated \p Insn, false to decline that encoding to
/// Capstone — so control never falls from one class into the next.
///
/// Include neverd/decode/AArch64/AArch64NativeDecode.h instead of this header;
/// it documents the strict-subset and lift-parity contract every class obeys.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODEDISPATCH_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODEDISPATCH_H

#include "neverd/Common.h"
#include "neverd/decode/AArch64/AArch64DecodeArith.h"
#include "neverd/decode/AArch64/AArch64DecodeAtomic.h"
#include "neverd/decode/AArch64/AArch64DecodeBranch.h"
#include "neverd/decode/AArch64/AArch64DecodeCond.h"
#include "neverd/decode/AArch64/AArch64DecodeFP.h"
#include "neverd/decode/AArch64/AArch64DecodeLoadStore.h"
#include "neverd/decode/AArch64/AArch64DecodeLogical.h"
#include "neverd/decode/AArch64/AArch64DecodeMove.h"
#include "neverd/decode/AArch64/AArch64DecodeMulDiv.h"
#include "neverd/decode/AArch64/AArch64DecodeNEON.h"
#include "neverd/decode/AArch64/AArch64DecodeNEONImmediate.h"
#include "neverd/decode/AArch64/AArch64DecodeNEONMemory.h"
#include "neverd/decode/AArch64/AArch64DecodeSVE.h"
#include "neverd/decode/AArch64/AArch64DecodeSystem.h"
#include "neverd/support/ISAEncoding.h"

#include <capstone/capstone.h>
#include <cstdint>

namespace neverd {
namespace a64native {

/// Vector classes are cold on scalar code. Keep their overlapping mask
/// tests behind the major opcode check, in particular modified immediates
/// before shifts and indexed long multiplies before other register forms.
inline bool decodeAdvancedSIMD(uint32_t Word, va_t Addr, cs_insn &Insn,
                               cs_detail &Detail) {
  if ((Word & 0x9ff80c00u) == 0x0f000400u)
    return decodeVectorModifiedImm(Word, Addr, Insn, Detail);
  if ((Word & 0xbf20bc00u) == 0x2e208000u ||
      (Word & 0xbf007400u) == 0x2f002000u)
    return decodeVectorMulLong(Word, Addr, Insn, Detail);
  if ((Word & 0x9f000000u) == 0x0f000000u)
    return decodeVectorShift(Word, Addr, Insn, Detail);
  if ((Word & 0xbfe08c00u) == 0x0e000000u ||
      (Word & 0xbfe08400u) == 0x2e000000u)
    return decodeVectorTable(Word, Addr, Insn, Detail);
  if ((Word & 0x9fe08400u) == 0x0e000400u ||
      (Word & 0xffe0fc00u) == 0x5e000400u)
    return decodeVectorCopy(Word, Addr, Insn, Detail);
  if ((Word & 0xffffcc00u) == 0x4e284800u || (Word >> 24) == 0x5e)
    return decodeCrypto(Word, Addr, Insn, Detail);
  return decodeVectorRegisters(Word, Addr, Insn, Detail);
}

/// Bits [28:25] = x1x0. Keep the common unsigned and pair forms out
/// of the less frequent ordered, exclusive and structure dispatch.
inline bool decodeMemory(uint32_t Word, va_t Addr, cs_insn &Insn,
                         cs_detail &Detail) {
  if (aarch64::isUnsignedOffsetMemory(Word))
    return decodeLdStUnsignedImm(Word, Addr, Insn, Detail);
  if ((Word & 0x3e000000u) == 0x28000000u)
    return decodeLdStPair(Word, Addr, Insn, Detail);
  if ((Word & 0x3f000000u) == 0x38000000u)
    return decodeLdStImm9OrReg(Word, Addr, Insn, Detail);
  if ((Word & 0x3f000000u) == 0x3d000000u)
    return decodeLdStUnsignedImmFP(Word, Addr, Insn, Detail);
  if ((Word & 0x3f000000u) == 0x3c000000u)
    return decodeLdStImm9OrRegFP(Word, Addr, Insn, Detail);
  if ((Word & 0x3e000000u) == 0x2c000000u)
    return decodeLdStPairFP(Word, Addr, Insn, Detail);
  if (aarch64::isLiteralMemory(Word))
    return decodeLiteral(Word, Addr, Insn, Detail);
  if ((Word & 0xfb200c00u) == 0x19000400u)
    return decodeMOPS(Word, Addr, Insn, Detail);
  if ((Word & 0xfffffc00u) == 0xd91f1c00u) {
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_GCSSTTR);
    A.op_count = 2;
    setReg(A.operands[0], gpr(Word & 31u, true));
    setReg(A.operands[1], gprSP((Word >> 5) & 31u, true));
    A.operands[0].access = A.operands[1].access = CS_AC_READ;
    return true;
  }
  if ((Word & 0xff200000u) == 0xd9200000u)
    return decodeTagMemory(Word, Addr, Insn, Detail);
  if ((Word & 0x9e000000u) == 0x0c000000u)
    return decodeStructure(Word, Addr, Insn, Detail);
  if ((Word & 0x3f000000u) != 0x08000000u)
    return false;
  if ((Word & 0x3fbffc00u) == 0x089ffc00u)
    return decodeOrderedGpr(Word, Addr, Insn, Detail, /*RCpc=*/false);
  // o1=1 selects either a compare or a pair exclusive. CASP occupies
  // the otherwise unallocated narrow pair slots (size<1> clear).
  if ((Word & (1u << 21)) && ((Word & (1u << 23)) || !(Word & (1u << 31))))
    return decodeLSE(Word, Addr, Insn, Detail);
  return decodeExclusive(Word, Addr, Insn, Detail);
}

/// Decode \p Word at \p Addr into \p Insn (+ \p Detail) if it belongs to a
/// class this native decoder covers; return true on success (Insn is fully
/// populated), false to decline (the caller must fall back to Capstone).
///
/// Covered classes (each a strict subset of Capstone's accept set, lifted
/// identically to Capstone — see the file-level contract):
///   * ADR / ADRP         (PC-relative address, immediate already resolved)
///   * MOVZ / MOVN / MOVK  (16-bit wide immediate move)
///   * ADD/SUB (immediate, shifted register, extended register) + CMP/CMN/MOV
///   * Logical (immediate + shifted register) + the MOV/MVN/TST/ORR-bitmask
///     aliases; bitfield moves (SBFM/BFM/UBFM) and EXTR/ROR
///   * Multiply-accumulate (MADD/MSUB + MUL/MNEG, SMULH/UMULH) and the widening
///     long forms (SMADDL/UMADDL/SMSUBL/UMSUBL + SMULL/UMULL/SMNEGL/UMNEGL)
///   * ADC/SBC, SDIV/UDIV, CRC32, IRG, PACGA and variable shifts
///   * Data-processing 1-source integer (RBIT/REV16/REV32/REV/CLZ/CLS)
///   * Conditional select (CSEL/CSINC/CSINV/CSNEG + cset/cinc/cneg) and
///     conditional compare (CCMP/CCMN)
///   * Integer & FP/SIMD load/store (unsigned-offset, register-offset,
///     unscaled, pre/post-index), pairs, LDTR/STTR, PRFM, literal loads,
///     tag memory, ordered, exclusive, LSE and MOPS transfers
///   * Scalar FP: FMOV (register, general GPR<->FP, 8-bit immediate),
///     FADD/FSUB/FMUL/FDIV/FMAX/FMIN/FMAXNM/FMINNM/FNMUL, FABS/FNEG/FSQRT,
///     FCVT (precision convert), and FCMP/FCMPE
///   * Advanced SIMD register, lane, immediate, crypto and list forms;
///     SVE Z/P transfers, RDVL/RDSVL, PFALSE, FFR, ZA and ZT0 transfers
///   * Control flow, exceptions, HINT aliases, barriers, MRS/MSR and
///     named SYS operations and SYS/SYSL control operands
inline bool tryDecode(uint32_t Word, va_t Addr, cs_insn &Insn,
                      cs_detail &Detail) {
  // Major opcode 101x: a branch need not walk the data, load/store
  // and vector tables. HINT aliases precede the wider system class.
  if (aarch64::isBranchOrSystem(Word)) {
    if ((Word & 0xffc00000u) != 0xd5000000u)
      return decodeControlFlow(Word, Addr, Insn, Detail);
    if ((Word & 0xfffff01fu) == 0xd503201fu)
      return decodeHint(Word, Addr, Insn, Detail);
    if ((Word & 0xfffff0ffu) == 0xd503305fu)
      return decodeExclusive(Word, Addr, Insn, Detail);
    return decodeSystem(Word, Addr, Insn, Detail);
  }
  if ((Word & 0x0a000000u) == 0x08000000u)
    return decodeMemory(Word, Addr, Insn, Detail);

  if ((Word & 0x1F000000u) == 0x10000000u)
    return decodeAdr(Word, Addr, Insn, Detail);

  if (((Word >> 23) & 0x3Fu) == 0x25u)
    return decodeMoveWide(Word, Addr, Insn, Detail);

  if (((Word >> 24) & 0x1Fu) == 0x11u && ((Word >> 23) & 1u) == 0u)
    return decodeAddSubImm(Word, Addr, Insn, Detail);

  if (((Word >> 24) & 0x1Fu) == 0x0Bu && ((Word >> 21) & 1u) == 0u)
    return decodeAddSubShiftedReg(Word, Addr, Insn, Detail);

  if (((Word >> 24) & 0x1Fu) == 0x0Bu && ((Word >> 21) & 1u) == 1u)
    return decodeAddSubExtendedReg(Word, Addr, Insn, Detail);

  if (((Word >> 24) & 0x1Fu) == 0x0Au)
    return decodeLogicalShiftedReg(Word, Addr, Insn, Detail);

  if (((Word >> 24) & 0x7Fu) == 0x1Bu)
    return decodeDataProc3Src(Word, Addr, Insn, Detail);

  if (((Word >> 21) & 0x3FFu) == 0x0D6u)
    return decodeDataProc2Src(Word, Addr, Insn, Detail);

  if (((Word >> 21) & 0x3FFu) == 0x2D6u && ((Word >> 16) & 0x1Fu) == 0u)
    return decodeDataProc1Src(Word, Addr, Insn, Detail);

  if (((Word >> 23) & 0xFFu) == 0x27u &&
      ((Word >> 22) & 1u) == ((Word >> 31) & 1u) && ((Word >> 21) & 1u) == 0u)
    return decodeExtr(Word, Addr, Insn, Detail);

  if (((Word >> 21) & 0xFFu) == 0xD2u && ((Word >> 29) & 1u) == 1u)
    return decodeCondCompare(Word, Addr, Insn, Detail);

  if (((Word >> 21) & 0xFFu) == 0xD4u && ((Word >> 29) & 1u) == 0u &&
      ((Word >> 11) & 1u) == 0u)
    return decodeCondSelect(Word, Addr, Insn, Detail);

  if (((Word >> 23) & 0x3Fu) == 0x26u)
    return decodeBitfield(Word, Addr, Insn, Detail);

  if (((Word >> 23) & 0x3Fu) == 0x24u)
    return decodeLogicalImm(Word, Addr, Insn, Detail);

  if ((Word & 0x1fe0fc00u) == 0x1a000000u)
    return decodeCarry(Word, Addr, Insn, Detail);

  if (((Word >> 24) & 0x7Fu) == 0x1Eu && ((Word >> 21) & 1u) == 1u)
    return decodeScalarFP(Word, Addr, Insn, Detail);

  if ((Word >> 24) == 0xe1)
    return decodeSMETransfer(Word, Addr, Insn, Detail);
  if ((Word >> 24) == 0xce)
    return decodeCrypto(Word, Addr, Insn, Detail);
  if ((Word & 0x9e000000u) == 0x0e000000u || (Word >> 24) == 0x5e)
    return decodeAdvancedSIMD(Word, Addr, Insn, Detail);

  if ((Word & 0x1e000000u) == 0x04000000u) {
    if ((Word & 0xffc0a000u) == 0x85800000u ||
        (Word & 0xffc0a000u) == 0xe5800000u)
      return decodeSVETransfer(Word, Addr, Insn, Detail);
    return decodeSVEState(Word, Addr, Insn, Detail);
  }

  return Word <= 0xffffu && decodeControlFlow(Word, Addr, Insn, Detail);
}

} // namespace a64native
} // namespace neverd

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODEDISPATCH_H
