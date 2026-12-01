//===- AArch64RegisterCopy.cpp - Scalar GPR byte transfers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Map scalar AArch64 result bytes to their input registers and byte lanes.
//===----------------------------------------------------------------------===//

#include "neverd/decode/AArch64/AArch64RegisterCopy.h"

#include "neverd/support/BinaryEncoding.h"

#include <climits>

namespace neverd::aarch64 {

std::optional<RegisterByteTransfer>
registerByteTransfer(const DecodedInsn &Insn) {
  using Lane = RegisterByteTransfer::Lane;
  const auto &D = Insn.Raw->detail->aarch64;
  const bool ImplicitZero = Insn.Raw->alias_id == AARCH64_INS_ALIAS_BFC;
  if (D.op_count < 2 || D.operands[0].type != AARCH64_OP_REG ||
      (!ImplicitZero && D.operands[1].type != AARCH64_OP_REG))
    return std::nullopt;
  const auto Dest = D.operands[0].reg;
  const bool Narrow = Dest >= AARCH64_REG_W0 && Dest <= AARCH64_REG_W30;
  if (!Narrow && !(Dest >= AARCH64_REG_X0 && Dest <= AARCH64_REG_X28) &&
      Dest != AARCH64_REG_FP && Dest != AARCH64_REG_LR)
    return std::nullopt;
  const unsigned Width = Narrow ? sizeof(uint32_t) : sizeof(uint64_t);
  const auto Zero = Narrow ? AARCH64_REG_WZR : AARCH64_REG_XZR;
  const auto Src = ImplicitZero ? Zero : D.operands[1].reg;
  RegisterByteTransfer T{Dest, Src};
  const auto Set = [&](unsigned Byte, Lane::Source From, unsigned Index) {
    T.Lanes[Byte] = {From, static_cast<uint8_t>(Index)};
  };
  if (Narrow &&
      (Insn.Raw->alias_id == AARCH64_INS_ALIAS_MOV ||
       Insn.Id == AARCH64_INS_MOV) &&
      D.op_count == 2 && Src >= AARCH64_REG_W0 && Src <= AARCH64_REG_W30 &&
      !D.operands[1].shift.value && D.operands[1].ext == AARCH64_EXT_INVALID) {
    for (unsigned I = 0; I < Width; ++I)
      Set(I, Lane::First, I);
    return T;
  }

#define NEVERD_A64_BITFIELD_VALUE(Name, Value) constexpr unsigned Name = Value;
#include "neverd/decode/AArch64/AArch64RegisterCopy.def"
  switch (Insn.Id) {
  case AARCH64_INS_AND:
  case AARCH64_INS_ANDS:
  case AARCH64_INS_ORR:
  case AARCH64_INS_EOR: {
    if (D.op_count != 3 || D.operands[2].type != AARCH64_OP_IMM)
      return std::nullopt;
    // A set bit in Preserved copies the corresponding input bit.
    uint64_t Preserved = static_cast<uint64_t>(D.operands[2].imm);
    if (Insn.Id == AARCH64_INS_ORR || Insn.Id == AARCH64_INS_EOR)
      Preserved = ~Preserved;
    for (unsigned I = 0; I < Width; ++I)
      if (static_cast<uint8_t>(Preserved >> (I * CHAR_BIT)) == UINT8_MAX)
        Set(I, Lane::First, I);
    return T;
  }
  case AARCH64_INS_BFM:
  case AARCH64_INS_UBFM:
  case AARCH64_INS_SBFM: {
    // Decode the underlying range once for every insert/extract/shift alias.
    const auto Word = readLE<uint32_t>(Insn.Raw->bytes);
    const unsigned R = (Word >> kBitfieldRotateShift) & kBitfieldImmediateMask;
    const unsigned S = (Word >> kBitfieldEndShift) & kBitfieldImmediateMask;
    const unsigned Begin = S < R ? Width * CHAR_BIT - R : 0;
    const unsigned SrcBit = S < R ? 0 : R;
    const unsigned End = Begin + S - SrcBit + 1;
    if (Insn.Id == AARCH64_INS_BFM)
      T.Second = Dest;
    for (unsigned I = 0; I < Width; ++I) {
      const unsigned Bit = I * CHAR_BIT;
      if (Bit >= Begin && Bit + CHAR_BIT <= End) {
        const unsigned InputBit = SrcBit + Bit - Begin;
        if (Src != Zero && InputBit % CHAR_BIT == 0)
          Set(I, Lane::First, InputBit / CHAR_BIT);
      } else if (Insn.Id == AARCH64_INS_BFM &&
                 (Bit + CHAR_BIT <= Begin || Bit >= End)) {
        Set(I, Lane::Second, I);
      }
    }
    return T;
  }
  case AARCH64_INS_EXTR: {
    // ROR has the same register on both sides of the concatenation.
    T.Second = D.op_count > 2 && D.operands[2].type == AARCH64_OP_REG
                   ? D.operands[2].reg
                   : Src;
    const unsigned Shift =
        (readLE<uint32_t>(Insn.Raw->bytes) >> kBitfieldEndShift) &
        kBitfieldImmediateMask;
    if (Shift % CHAR_BIT == 0)
      for (unsigned I = 0; I < Width; ++I) {
        const unsigned Byte = I + Shift / CHAR_BIT;
        Set(I, Byte < Width ? Lane::Second : Lane::First, Byte % Width);
      }
    return T;
  }
  case AARCH64_INS_REV:
  case AARCH64_INS_REV16:
  case AARCH64_INS_REV32: {
    const unsigned Group = Insn.Id == AARCH64_INS_REV16   ? sizeof(uint16_t)
                           : Insn.Id == AARCH64_INS_REV32 ? sizeof(uint32_t)
                                                          : Width;
    for (unsigned I = 0; I < Width; ++I)
      Set(I, Lane::First, I ^ (Group - 1));
    return T;
  }
  case AARCH64_INS_CSEL: {
    if (!Narrow || D.op_count != 3 || D.operands[2].type != AARCH64_OP_REG)
      return std::nullopt;
    T.Second = D.operands[2].reg;
    const bool AlwaysFirst =
        Src == T.Second || D.cc == AArch64CC_AL || D.cc == AArch64CC_NV;
    for (unsigned I = 0; I < Width; ++I)
      Set(I, AlwaysFirst ? Lane::First : Lane::Both, I);
    return T;
  }
  default:
    return std::nullopt;
  }
}

} // namespace neverd::aarch64
