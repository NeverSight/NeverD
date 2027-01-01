//===- COFFThumbMove.h - COFF and PE Thumb address pairs -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MOV32T relocates a Thumb-2 MOVW followed by MOVT. The two immediates
/// share a destination register and together encode one 32-bit value.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_OBJECT_COFFTHUMBMOVE_H
#define NEVERD_OBJECT_COFFTHUMBMOVE_H

#include "neverd/support/BranchEncoding.h"

#include "llvm/Support/Endian.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct COFFThumbMove {
  static constexpr unsigned TopOffset = branch::ThumbWideInstructionBytes;
  static constexpr unsigned Size = 2 * TopOffset;

  uint32_t Value;
  unsigned Register;

  /// The caller owns Size consecutive bytes beginning at Code.
  static std::optional<COFFThumbMove> read(const uint8_t *Code) {
    using llvm::support::endian::read16le;
    const uint16_t W1 = read16le(Code);
    const uint16_t W2 = read16le(Code + 2);
    const uint16_t T1 = read16le(Code + TopOffset);
    const uint16_t T2 = read16le(Code + TopOffset + 2);
    constexpr BitField Destination{8, 4};
    const unsigned Rd = Destination.extract(W2);
    if (!branch::ThumbMoveWideToIPHigh.matches(W1) ||
        !branch::ThumbMoveTopToIPHigh.matches(T1) || ((W2 | T2) & 0x8000) ||
        Destination.extract(T2) != Rd || Rd == 13 || Rd == 15)
      return std::nullopt;
    auto Immediate = [](uint16_t First, uint16_t Second) {
      BitString Bits;
      Bits.append(branch::ThumbMoveImm4, First)
          .append(branch::ThumbMoveI, First)
          .append(branch::ThumbMoveImm3, Second)
          .append(branch::ThumbMoveImm8, Second);
      return static_cast<uint32_t>(Bits.zeroExtended());
    };
    return COFFThumbMove{Immediate(W1, W2) | (Immediate(T1, T2) << 16), Rd};
  }

  /// Install the relocated value in the same validated pair.
  static void write(uint8_t *Code, uint32_t Value) {
    auto Encode = [](uint8_t *P, uint16_t Imm) {
      using llvm::support::endian::read16le;
      using llvm::support::endian::write16le;
      write16le(P, (read16le(P) & 0xfbf0) | (Imm >> 12) | ((Imm & 0x800) >> 1));
      write16le(P + 2, (read16le(P + 2) & 0x8f00) | ((Imm & 0x700) << 4) |
                           (Imm & 0xff));
    };
    Encode(Code, Value);
    Encode(Code + TopOffset, Value >> 16);
  }
};

} // namespace neverd

#endif // NEVERD_OBJECT_COFFTHUMBMOVE_H
