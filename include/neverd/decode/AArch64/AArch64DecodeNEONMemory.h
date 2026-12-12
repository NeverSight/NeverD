//===- AArch64DecodeNEONMemory.h - SIMD structure transfers -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Native structure and lane transfer lists and post-index operands.

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODENEONMEMORY_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODENEONMEMORY_H

#include "neverd/decode/AArch64/AArch64DecodeNEON.h"
#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <capstone/capstone.h>
#include <cstdint>

namespace neverd::a64native {

/// LD1/ST1 multiple structures, LD1R..LD4R replication, and ST1..4 lanes.
/// Lists wrap at V31. With writeback, Rm=31 means the natural increment;
/// other Rm values are explicit register operands, not displacements.
inline bool decodeStructure(uint32_t Word, va_t Addr, cs_insn &Insn,
                            cs_detail &Detail) {
  const bool Post = Word & (1u << 23);
  const unsigned Rm = (Word >> 16) & 31u;
  if (!Post && Rm)
    return false;
  const bool Load = Word & (1u << 22), Q = Word & (1u << 30);
  const unsigned Opcode = (Word >> 12) & 15u;
  unsigned Size = (Word >> 10) & 3u;
  unsigned Count, Id, Alias;
  int Lane = -1;
  unsigned Bytes;
  if (!(Word & (1u << 24))) {
    if (Word & (1u << 21))
      return false;
    switch (Opcode) {
    case 7:
      Count = 1;
      break;
    case 10:
      Count = 2;
      break;
    case 6:
      Count = 3;
      break;
    case 2:
      Count = 4;
      break;
    default:
      return false;
    }
    Id = Load ? AARCH64_INS_LD1 : AARCH64_INS_ST1;
    Alias = Load ? AARCH64_INS_ALIAS_LD1 : AARCH64_INS_ALIAS_ST1;
    Bytes = Count * (Q ? 16 : 8);
  } else if (Load) {
    if (Opcode != 12 && Opcode != 14)
      return false;
    // The increment counts loaded elements, not the replicated vectors.
    Count = 1 + (Opcode & 2) + ((Word >> 21) & 1u);
    static constexpr unsigned Ids[] = {AARCH64_INS_LD1R, AARCH64_INS_LD2R,
                                       AARCH64_INS_LD3R, AARCH64_INS_LD4R};
    static constexpr unsigned Aliases[] = {
        AARCH64_INS_ALIAS_LD1R, AARCH64_INS_ALIAS_LD2R, AARCH64_INS_ALIAS_LD3R,
        AARCH64_INS_ALIAS_LD4R};
    Id = Ids[Count - 1];
    Alias = Aliases[Count - 1];
    Bytes = Count << Size;
  } else {
    // Q:S:size is the byte index. The element type fixes the low
    // bits, and R and opcode<0> encode the number of structures.
    const unsigned Scale = Opcode >> 2;
    const unsigned Index = (unsigned(Q) << 3) | ((Opcode & 1) << 2) | Size;
    if (Scale == 3 || (Scale == 1 && (Size & 1)) ||
        (Scale == 2 && (Size > 1 || (Size == 1 && (Opcode & 1)))))
      return false;
    Size = Scale == 2 && Size == 1 ? 3 : Scale;
    Lane = Index >> Size;
    Count = 1 + (Opcode & 2) + ((Word >> 21) & 1u);
    static constexpr unsigned Ids[] = {AARCH64_INS_ST1, AARCH64_INS_ST2,
                                       AARCH64_INS_ST3, AARCH64_INS_ST4};
    static constexpr unsigned Aliases[] = {
        AARCH64_INS_ALIAS_ST1, AARCH64_INS_ALIAS_ST2, AARCH64_INS_ALIAS_ST3,
        AARCH64_INS_ALIAS_ST4};
    Id = Ids[Count - 1];
    Alias = Aliases[Count - 1];
    Bytes = Count << Size;
  }
  auto &A = begin(Insn, Detail, Word, Addr, Id);
  Detail.writeback = A.post_index = Post;
  const cs_ac_type Access = Load ? CS_AC_WRITE : CS_AC_READ;
  for (unsigned I = 0; I < Count; ++I) {
    auto &Op = A.operands[A.op_count++];
    const unsigned Reg = (Word + I) & 31u;
    if (Lane >= 0)
      setLane(Op, Reg, Size, Lane, Access);
    else {
      // Structure lists always name Q registers, even for .8B/.1D.
      setFullVector(Op, Reg, Size, Q, Access);
    }
    Op.is_list_member = true;
  }
  auto &Mem = A.operands[A.op_count++];
  setMem(Mem, gprSP((Word >> 5) & 31u, true), Post && Rm == 31 ? Bytes : 0);
  Mem.access = Load ? CS_AC_READ : CS_AC_WRITE;
  if (Post && Rm == 31)
    setAlias(Insn, Alias);
  else if (Post) {
    auto &Offset = A.operands[A.op_count++];
    setReg(Offset, gpr(Rm, true));
    Offset.access = CS_AC_READ;
  }
  return true;
}

} // namespace neverd::a64native

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODENEONMEMORY_H
