//===- AArch64RegisterCopy.h - Register and byte transfers -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize complete GPR copies and the sources of individual result bytes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_AARCH64_AARCH64REGISTERCOPY_H
#define NEVERD_DECODE_AARCH64_AARCH64REGISTERCOPY_H

#include "neverd/decode/Decoder.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd::aarch64 {

/// The destination receives every bit of one source. Equal sources describe
/// an unconditional copy. A conditional select requires proof for both.
struct RegisterTransfer {
  aarch64_reg Destination, First, Second;
};

inline std::optional<RegisterTransfer>
fullWidthRegisterTransfer(const DecodedInsn &I) {
  const auto &D = I.Raw->detail->aarch64;
  if (D.op_count < 2 || D.operands[0].type != AARCH64_OP_REG ||
      D.operands[1].type != AARCH64_OP_REG)
    return std::nullopt;
  const auto Wide = [](aarch64_reg R) {
    return (R >= AARCH64_REG_X0 && R <= AARCH64_REG_X28) ||
           R == AARCH64_REG_FP || R == AARCH64_REG_LR || R == AARCH64_REG_SP;
  };
  const auto Plain = [](const cs_aarch64_op &Op) {
    return Op.ext == AARCH64_EXT_INVALID && !Op.shift.value;
  };
  const auto Dest = D.operands[0].reg;
  if (!Wide(Dest))
    return std::nullopt;
  const auto From = [&](aarch64_reg Src) -> std::optional<RegisterTransfer> {
    if (Wide(Src))
      return RegisterTransfer{Dest, Src, Src};
    return std::nullopt;
  };
  const auto &Left = D.operands[1];
  if (D.op_count == 2) {
    // Capstone attaches immediate and register shifts to the source operand.
    switch (I.Raw->alias_id) {
    case AARCH64_INS_ALIAS_ASR:
    case AARCH64_INS_ALIAS_LSL:
    case AARCH64_INS_ALIAS_LSR:
    case AARCH64_INS_ALIAS_ROR:
    case AARCH64_INS_ALIAS_MOV:
      return Plain(Left) ? From(Left.reg) : std::nullopt;
    }
    switch (I.Id) {
    case AARCH64_INS_MOV:
      return Plain(Left) ? From(Left.reg) : std::nullopt;
    case AARCH64_INS_ASR:
    case AARCH64_INS_LSL:
    case AARCH64_INS_LSR:
    case AARCH64_INS_ROR:
      return Left.shift.type >= AARCH64_SFT_LSL_REG &&
                     Left.shift.value == AARCH64_REG_XZR
                 ? From(Left.reg)
                 : std::nullopt;
    default:
      return std::nullopt;
    }
  }
  const auto &Right = D.operands[2];
  if (D.op_count == 4 && I.Id == AARCH64_INS_EXTR &&
      Right.type == AARCH64_OP_REG && D.operands[3].type == AARCH64_OP_IMM &&
      D.operands[3].imm == 0)
    return From(Right.reg);
  // A zero product leaves the full accumulator unchanged, including in
  // widening operations whose multiplicands use the W view.
  if (D.op_count == 4 && Right.type == AARCH64_OP_REG &&
      D.operands[3].type == AARCH64_OP_REG) {
    switch (I.Id) {
#define NEVERD_A64_ZERO_PRODUCT(Name, Zero)                                    \
  case AARCH64_INS_##Name:                                                     \
    if (Left.reg == AARCH64_REG_##Zero || Right.reg == AARCH64_REG_##Zero)     \
      return From(D.operands[3].reg);                                          \
    return std::nullopt;
#include "neverd/decode/AArch64/AArch64RegisterCopy.def"
    default:
      return std::nullopt;
    }
  }
  if (D.op_count != 3)
    return std::nullopt;
  const bool Add = I.Id == AARCH64_INS_ADD || I.Id == AARCH64_INS_ADDS;
  const bool AddSub =
      Add || I.Id == AARCH64_INS_SUB || I.Id == AARCH64_INS_SUBS;
  const bool OrXor = I.Id == AARCH64_INS_ORR || I.Id == AARCH64_INS_EOR;
  if (Right.type == AARCH64_OP_IMM && AddSub && Right.imm == 0)
    return From(Left.reg);
  if (Right.type != AARCH64_OP_REG)
    return std::nullopt;
  switch (I.Id) {
  case AARCH64_INS_CSEL:
  case AARCH64_INS_CSINC:
  case AARCH64_INS_CSINV:
  case AARCH64_INS_CSNEG:
    if (D.cc == AArch64CC_AL || D.cc == AArch64CC_NV)
      return From(Left.reg);
    if (I.Id == AARCH64_INS_CSEL && Wide(Left.reg) && Wide(Right.reg))
      return RegisterTransfer{Dest, Left.reg, Right.reg};
    return std::nullopt;
  default:
    break;
  }
  // Shifting or extending the zero operand leaves it zero.
  if ((Right.reg == AARCH64_REG_XZR || Right.reg == AARCH64_REG_WZR) &&
      (AddSub || OrXor || I.Id == AARCH64_INS_BIC || I.Id == AARCH64_INS_BICS))
    return From(Left.reg);
  if (!Plain(Right))
    return std::nullopt;
  if (Left.reg == AARCH64_REG_XZR && (Add || OrXor))
    return From(Right.reg);
  if (Left.reg == Right.reg &&
      (I.Id == AARCH64_INS_AND || I.Id == AARCH64_INS_ANDS ||
       I.Id == AARCH64_INS_ORR))
    return From(Left.reg);
  return std::nullopt;
}

/// Each lane identifies the unchanged source byte in First or Second.
/// A conditional select can demand the same byte from both operands.
struct RegisterByteTransfer {
  struct Lane {
    enum Source : uint8_t { None, First, Second, Both } From = None;
    uint8_t Index = 0;
  };
  aarch64_reg Destination, First, Second = AARCH64_REG_INVALID;
  std::array<Lane, sizeof(uint64_t)> Lanes{};
};

/// Describe only complete source bytes. Fill bits, partial bytes and the upper
/// half of a W write have no source byte.
std::optional<RegisterByteTransfer> registerByteTransfer(const DecodedInsn &I);

/// Return the unique source for callers that cannot prove a two-input select.
inline std::optional<std::pair<aarch64_reg, aarch64_reg>>
fullWidthRegisterCopy(const DecodedInsn &I) {
  if (const auto Copy = fullWidthRegisterTransfer(I);
      Copy && Copy->First == Copy->Second)
    return std::pair(Copy->Destination, Copy->First);
  return std::nullopt;
}

} // namespace neverd::aarch64

#endif // NEVERD_DECODE_AARCH64_AARCH64REGISTERCOPY_H
