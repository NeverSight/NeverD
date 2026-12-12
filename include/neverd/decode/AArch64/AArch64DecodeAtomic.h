//===- AArch64DecodeAtomic.h - Atomic and exclusive operands -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Native operand decoding for ordered, exclusive and LSE transfers.

#ifndef NEVERD_DECODE_AARCH64_AARCH64DECODEATOMIC_H
#define NEVERD_DECODE_AARCH64_AARCH64DECODEATOMIC_H

#include "neverd/decode/AArch64/AArch64AtomicEncoding.h"
#include "neverd/decode/AArch64/AArch64DecodeOperands.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <cstdint>

namespace neverd::a64native {

/// Scalar ordered transfers use [Xn|SP] without writeback. B/H transfer
/// W registers but their mnemonic suffix selects the actual access width.
inline bool decodeOrderedGpr(uint32_t Word, va_t Addr, cs_insn &Insn,
                             cs_detail &Detail, bool RCpc) {
  static constexpr a64atomic::Opcode Forms[][3] = {
      {{AARCH64_INS_STLRB, "STLRB"},
       {AARCH64_INS_STLRH, "STLRH"},
       {AARCH64_INS_STLR, "STLR"}},
      {{AARCH64_INS_LDARB, "LDARB"},
       {AARCH64_INS_LDARH, "LDARH"},
       {AARCH64_INS_LDAR, "LDAR"}},
      {{AARCH64_INS_LDAPRB, "LDAPRB"},
       {AARCH64_INS_LDAPRH, "LDAPRH"},
       {AARCH64_INS_LDAPR, "LDAPR"}}};
  const bool Load = RCpc || (Word & (1u << 22));
  const unsigned Size = Word >> 30;
  const auto &Op = Forms[RCpc ? 2 : Load][std::min(Size, 2u)];
  auto &A = begin(Insn, Detail, Word, Addr, Op.Id);
  if (Size < 2)
    setMnem(Insn, Op.Name);
  A.op_count = 2;
  setReg(A.operands[0], gpr(Word & 31u, Size == 3));
  A.operands[0].access = Load ? CS_AC_WRITE : CS_AC_READ;
  setMem(A.operands[1], gprSP((Word >> 5) & 31u, true), 0);
  A.operands[1].access = Load ? CS_AC_READ : CS_AC_WRITE;
  return true;
}

/// Baseline exclusives: the optional status result is always W, even
/// for STXP of two X registers. Reuse the exact fixed register masks.
inline bool decodeExclusive(uint32_t Word, va_t Addr, cs_insn &Insn,
                            cs_detail &Detail) {
  enum Kind { Load, Store, Clear };
  struct Form {
    uint32_t Mask, Value;
    a64atomic::Opcode Op;
    Kind Action;
    unsigned Width, Count;
  };
  static constexpr Form Forms[] = {
#define NEVERD_AARCH64_EXCLUSIVE(Name, Mask, Value, Action, Width, Count)      \
  {Mask, Value, {AARCH64_INS_##Name, #Name}, Action, Width, Count},
#include "neverd/decode/AArch64/AArch64ExclusiveInstructions.def"
#undef NEVERD_AARCH64_EXCLUSIVE
  };
  for (const auto &F : Forms) {
    if ((Word & F.Mask) != F.Value)
      continue;
    if (F.Action == Clear) {
      auto &A = begin(Insn, Detail, Word, Addr, F.Op.Id);
      const unsigned Imm = (Word >> 8) & 15;
      if (Imm == 15)
        setAlias(Insn, AARCH64_INS_ALIAS_CLREX);
      else {
        setImm(A.operands[0], Imm);
        A.operands[0].access = CS_AC_READ;
        A.op_count = 1;
      }
      return true;
    }
    const unsigned Rt = Word & 31u, Rt2 = (Word >> 10) & 31u;
    if (F.Action == Load && F.Count == 2 && Rt == Rt2)
      return false; // Preserve the full decoder's illegal flag.
    auto &A = begin(Insn, Detail, Word, Addr, F.Op.Id);
    if (F.Width < 4)
      setMnem(Insn, F.Op.Name);
    if (F.Action == Store) {
      setReg(A.operands[0], gpr((Word >> 16) & 31u, false));
      A.operands[0].access = CS_AC_WRITE;
      ++A.op_count;
    }
    for (unsigned I = 0; I < F.Count; ++I) {
      auto &Data = A.operands[A.op_count++];
      setReg(Data, gpr(I ? Rt2 : Rt, F.Width == 8));
      Data.access = F.Action == Load ? CS_AC_WRITE : CS_AC_READ;
    }
    auto &Mem = A.operands[A.op_count++];
    setMem(Mem, gprSP((Word >> 5) & 31u, true), 0);
    Mem.access = CS_AC_READ_WRITE;
    return true;
  }
  return false;
}

/// Only a non-acquiring arithmetic/logical RMW with Rt=ZR has a
/// two-operand store alias. SWP and the compare families never do.
inline unsigned atomicStoreAlias(uint32_t Word) {
#define STORE_WIDTHS(Name)                                                     \
  {AARCH64_INS_ALIAS_##Name##B, AARCH64_INS_ALIAS_##Name##H,                   \
   AARCH64_INS_ALIAS_##Name}
#define STORE_OP(Name)                                                         \
  {                                                                            \
    STORE_WIDTHS(Name), STORE_WIDTHS(Name##L)                                  \
  }
  static constexpr unsigned Ids[][2][3] = {
      STORE_OP(STADD),  STORE_OP(STCLR),  STORE_OP(STEOR),  STORE_OP(STSET),
      STORE_OP(STSMAX), STORE_OP(STSMIN), STORE_OP(STUMAX), STORE_OP(STUMIN)};
#undef STORE_OP
#undef STORE_WIDTHS
  return Ids[(Word >> 12) & 7][(Word >> a64atomic::RMWReleaseShift) & 1]
            [std::min(Word >> 30, 2u)];
}

inline bool decodeLSE(uint32_t Word, va_t Addr, cs_insn &Insn,
                      cs_detail &Detail) {
  using a64atomic::Operation;
  for (const auto &E : a64atomic::Encodings) {
    if ((Word & E.Mask) != E.Value)
      continue;
    const unsigned Rs = (Word >> 16) & 31u, Rt = Word & 31u;
    const bool Pair = E.pair();
    if (Pair && ((Rs | Rt) & 1))
      return false;
    const bool Compare = Pair || E.Kind == Operation::Compare;
    const bool Swap = E.Kind == Operation::Swap;
    const bool Store = !Compare && !Swap && Rt == 31 &&
                       !(Word & (1u << a64atomic::RMWAcquireShift));
    const auto &Op = E.opcode(Word);
    auto &A = begin(Insn, Detail, Word, Addr, Op.Id);
    setMnem(Insn, Op.Name);
    if (Store) {
      setAlias(Insn, atomicStoreAlias(Word));
      Insn.mnemonic[0] = 's';
      Insn.mnemonic[1] = 't';
    }
    Detail.writeback = Compare;
    const bool Is64 = E.sizeIndex(Word) == (Pair ? 1u : 3u);
    auto Add = [&](unsigned Reg, cs_ac_type Access) {
      auto &Operand = A.operands[A.op_count++];
      setReg(Operand, gpr(Reg, Is64));
      Operand.access = Access;
    };
    Add(Rs, Pair ? CS_AC_READ_WRITE : CS_AC_READ);
    if (Pair)
      Add(Rs + 1, CS_AC_READ_WRITE);
    if (!Store)
      Add(Rt, Compare ? CS_AC_READ : CS_AC_WRITE);
    if (Pair)
      Add(Rt + 1, CS_AC_READ);
    auto &Mem = A.operands[A.op_count++];
    setMem(Mem, gprSP((Word >> 5) & 31u, true), 0);
    if (!Swap)
      Mem.access = CS_AC_READ_WRITE;
    return true;
  }
  return false;
}

} // namespace neverd::a64native

#endif // NEVERD_DECODE_AARCH64_AARCH64DECODEATOMIC_H
