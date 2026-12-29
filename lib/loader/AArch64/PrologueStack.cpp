//===- PrologueStack.cpp - What AArch64 code takes of the stack -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PrologueStack.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/Support/MathExtras.h"

namespace neverd {
namespace {

/// The number of the stack pointer where an instruction can name it.
constexpr uint32_t kStackPointer = 31;

constexpr uint32_t field(uint32_t Word, unsigned Low, unsigned Bits) {
  return (Word >> Low) & ((1u << Bits) - 1);
}

/// How far \p Word moves the stack pointer up, 0 where it leaves it alone, and
/// none where the instruction does not state it.
std::optional<int64_t> stackPointerStep(uint32_t Word) {
  const uint32_t Rd = field(Word, 0, 5);
  const uint32_t Rn = field(Word, 5, 5);
  const bool SetsFlags = field(Word, 29, 1);

  // ADD and SUB of an immediate, which name the stack pointer except where
  // they set flags.
  if (field(Word, 23, 6) == 0b100010 && !SetsFlags && Rd == kStackPointer) {
    if (Rn != kStackPointer || !field(Word, 31, 1))
      return std::nullopt;
    const int64_t Bytes = int64_t(field(Word, 10, 12))
                          << (field(Word, 22, 1) ? 12 : 0);
    return field(Word, 30, 1) ? -Bytes : Bytes;
  }
  // The other instructions that can set it: ADD and SUB of an extended
  // register, the tagged ones, the logical ones of an immediate, and those
  // that count in vector lengths.
  if (Rd == kStackPointer &&
      ((field(Word, 24, 5) == 0b01011 && field(Word, 21, 1) && !SetsFlags) ||
       field(Word, 23, 6) == 0b100011 ||
       (field(Word, 23, 6) == 0b100100 && field(Word, 29, 2) != 0b11) ||
       (Word & 0xffa0f000u) == 0x04205000u))
    return std::nullopt;

  if (Rn != kStackPointer)
    return 0;
  // Pairs, whose write-back forms count in the size of one register.
  if (field(Word, 27, 3) == 0b101 && field(Word, 23, 1) &&
      !field(Word, 25, 1)) {
    const uint32_t Size = field(Word, 30, 2);
    const bool Vector = field(Word, 26, 1);
    if (!Vector && Size == 0b01)
      return std::nullopt;
    const unsigned Scale = Vector ? 2 + Size : Size == 0b10 ? 3 : 2;
    return llvm::SignExtend64<7>(field(Word, 15, 7)) * (int64_t(1) << Scale);
  }
  // Single registers with write-back.
  if (field(Word, 27, 3) == 0b111 && !field(Word, 24, 2) &&
      !field(Word, 21, 1) && field(Word, 10, 1))
    return llvm::SignExtend64<9>(field(Word, 12, 9));
  // The write-back forms of several vectors, and of tags.
  if (field(Word, 23, 7) == 0b0011001 || field(Word, 23, 7) == 0b0011011 ||
      (field(Word, 24, 8) == 0b11011001 && field(Word, 10, 1)))
    return std::nullopt;
  return 0;
}

/// Whether \p Word can go on anywhere but behind itself.
bool branches(uint32_t Word) {
  return field(Word, 26, 5) == 0b00101 ||   // B and BL
         field(Word, 25, 7) == 0b0101010 || // B.cond
         field(Word, 26, 5) == 0b01101 ||   // CBZ, CBNZ, TBZ and TBNZ
         field(Word, 25, 7) == 0b1101011 || // BR, BLR and RET
         field(Word, 24, 8) == 0b11010100;  // what raises an exception
}

} // namespace

std::optional<int64_t> aarch64StackBytes(const BinaryImage &Image, va_t Begin,
                                         va_t FrameSet, va_t End) {
  int64_t Bytes = 0;
  for (va_t PC = Begin; PC < End; PC += 4) {
    const uint8_t *Code = Image.readVA(PC, 4);
    if (!Code)
      return std::nullopt;
    const uint32_t Word = uint32_t(Code[0]) | uint32_t(Code[1]) << 8 |
                          uint32_t(Code[2]) << 16 | uint32_t(Code[3]) << 24;
    if (PC >= FrameSet && branches(Word))
      break;
    const std::optional<int64_t> Step = stackPointerStep(Word);
    if (!Step)
      return std::nullopt;
    if (PC >= FrameSet && *Step > 0)
      break;
    Bytes -= *Step;
  }
  return Bytes;
}

} // namespace neverd
