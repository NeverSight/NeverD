//===- AArch64DecodeNEONImmediate.h - Advanced SIMD immediates -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Native Advanced SIMD shift and modified immediate operands.

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODENEONIMMEDIATE_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODENEONIMMEDIATE_H

#include "neverd/decode/AArch64/AArch64DecodeNEON.h"
#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <bit>
#include <capstone/capstone.h>
#include <cstdint>

namespace neverd::a64native {

inline bool decodeVectorModifiedImm(uint32_t Word, va_t Addr, cs_insn &Insn,
                                    cs_detail &Detail) {
  const unsigned Mode = (Word >> 12) & 15u;
  const bool Q = Word & (1u << 30), Op = Word & (1u << 29);
  const unsigned Imm = ((Word >> 11) & 0xe0u) | ((Word >> 5) & 31u);
  const unsigned Rd = Word & 31u;
  if (Mode == 14) {
    // MOVI .2D expands each input bit to a whole byte.
    if (Op && !Q)
      return false;
    auto &A = begin(Insn, Detail, Word, Addr, AARCH64_INS_MOVI);
    A.op_count = 2;
    setFullVector(A.operands[0], Rd, Op ? 3 : 0, Q, CS_AC_WRITE);
    uint64_t Value = Imm;
    if (Op) {
      Value = 0;
      for (unsigned I = 0; I < 8; ++I)
        if (Imm & (1u << I))
          Value |= uint64_t{0xff} << (8 * I);
    }
    setImm(A.operands[1], Value);
    A.operands[1].access = CS_AC_READ;
    return true;
  }
  // Odd modes modify the old destination, including ORR with op=0.
  const bool Modify = Mode & 1;
  if (Mode >= 12 || (Op && !Modify))
    return false;
  auto &A = begin(Insn, Detail, Word, Addr,
                  !Modify ? AARCH64_INS_MOVI
                  : Op    ? AARCH64_INS_BIC
                          : AARCH64_INS_ORR);
  Detail.writeback = Modify;
  A.op_count = 2;
  setFullVector(A.operands[0], Rd, Mode < 8 ? 2 : 1, Q,
                Modify ? CS_AC_READ_WRITE : CS_AC_WRITE);
  setImm(A.operands[1], Imm);
  A.operands[1].shift.type = AARCH64_SFT_LSL;
  A.operands[1].shift.value = ((Mode >> 1) & 3u) * 8;
  A.operands[1].access = CS_AC_READ;
  return true;
}

/// The leading bit of immh:immb selects the destination element size.
/// Left shifts count up from the width, right shifts down from twice it.
inline bool decodeVectorShift(uint32_t Word, va_t Addr, cs_insn &Insn,
                              cs_detail &Detail) {
  const unsigned Field = (Word >> 16) & 127u;
  if (Field < 8)
    return false;
  const unsigned Size = std::bit_width(Field) - 4;
  const bool Q = Word & (1u << 30);
  if (Size == 3 && !Q)
    return false;
  unsigned Id;
  switch (Word & 0xbf80fc00u) {
  case 0x0f000400u:
    Id = AARCH64_INS_SSHR;
    break;
  case 0x2f000400u:
    Id = AARCH64_INS_USHR;
    break;
  case 0x0f005400u:
    Id = AARCH64_INS_SHL;
    break;
  case 0x2f005400u:
    Id = AARCH64_INS_SLI;
    break;
  case 0x2f004400u:
    Id = AARCH64_INS_SRI;
    break;
  case 0x0f008400u:
    if (Q)
      return false;
    Id = AARCH64_INS_SHRN;
    break;
  default:
    return false;
  }
  const bool Insert = Id == AARCH64_INS_SLI || Id == AARCH64_INS_SRI;
  const bool Left = Id == AARCH64_INS_SLI || Id == AARCH64_INS_SHL;
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  Detail.writeback = Insert;
  A.op_count = 3;
  setVector(A.operands[0], Word & 31u, Size, Q,
            Insert ? CS_AC_READ_WRITE : CS_AC_WRITE);
  const bool Narrow = Id == AARCH64_INS_SHRN;
  setVector(A.operands[1], (Word >> 5) & 31u, Size + Narrow, Q || Narrow);
  setImm(A.operands[2], Left ? Field - (8u << Size) : (16u << Size) - Field);
  A.operands[2].access = CS_AC_READ;
  return true;
}

} // namespace neverd::a64native

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODENEONIMMEDIATE_H
