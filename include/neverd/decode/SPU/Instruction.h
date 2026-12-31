//===- Instruction.h - Cell SPU instruction fields ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Decode SPU words using ISA v1.2 section 2.3. Local-store PCs wrap at
/// 18 bits. Opcode numbers include only the prefix, without operand bits.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_SPU_INSTRUCTION_H
#define NEVERD_DECODE_SPU_INSTRUCTION_H

#include "llvm/Support/MathExtras.h"

#include <array>
#include <cstdint>
#include <iterator>

namespace neverd::spu {

inline constexpr unsigned kRegisterCount = 128;
inline constexpr unsigned kQuadwordBytes = 16;
inline constexpr unsigned kWordBytes = 4;
inline constexpr unsigned kInstructionBytes = 4;
inline constexpr uint32_t kLocalStoreBytes = 1u << 18;
inline constexpr uint32_t kInstructionMask =
    kLocalStoreBytes - kInstructionBytes;
inline constexpr uint32_t kQuadwordMask = kLocalStoreBytes - kQuadwordBytes;

constexpr bool validPC(uint64_t PC) {
  return (PC & ~uint64_t(kInstructionMask)) == 0;
}

constexpr uint32_t nextPC(uint32_t PC) {
  return (PC + kInstructionBytes) & kInstructionMask;
}

enum class Opcode : uint8_t {
  Invalid,
#define NEVERD_SPU_INSTRUCTION(ID, Name, Form, Code) ID,
#include "neverd/decode/SPU/Opcodes.def"
};

enum class Format : uint8_t {
  RR,
  RRR,
  Unary,
  RI7,
  RI10,
  RI16,
  RI18,
  Disp,
  ControlDisp,
  Address,
  Relative,
  Jump,
  Indirect,
  IndirectPair,
  NoOperands,
  Hint
};

namespace detail {

struct Encoding {
  const char *Name;
  Format Form;
  uint16_t Code;
};

inline constexpr Encoding Encodings[] = {
    {"", Format::NoOperands, 0},
#define NEVERD_SPU_INSTRUCTION(ID, Name, Form, Code) {Name, Format::Form, Code},
#include "neverd/decode/SPU/Opcodes.def"
};

constexpr unsigned opcodeWidth(Format Form) {
  switch (Form) {
  case Format::RRR:
    return 4;
  case Format::RI18:
    return 7;
  case Format::RI10:
  case Format::Disp:
    return 8;
  case Format::RI16:
  case Format::Relative:
  case Format::Address:
  case Format::Jump:
    return 9;
  default:
    return 11;
  }
}

// Every valid 11-bit prefix names at most one instruction. Expand the
// shorter prefixes once, including every possible high operand bit.
struct PrefixTable {
  static constexpr unsigned Width = 11;
  std::array<Opcode, 1u << Width> Index{};
  bool Valid = true;

  constexpr PrefixTable() {
    for (unsigned I = 1; I < std::size(Encodings); ++I) {
      const auto &E = Encodings[I];
      const unsigned Count = 1u << (Width - opcodeWidth(E.Form));
      for (unsigned J = 0; J < Count; ++J) {
        const unsigned Slot = E.Code * Count + J;
        if (Slot >= Index.size() || Index[Slot] != Opcode::Invalid) {
          Valid = false;
          return;
        }
        Index[Slot] = static_cast<Opcode>(I);
      }
    }
  }
};

inline constexpr PrefixTable Prefixes;
static_assert(Prefixes.Valid);

constexpr uint32_t reservedMask(Format Form) {
  switch (Form) {
  case Format::NoOperands:
    return 0x1fffff;
  case Format::Hint:
    return 0x1fff80;
  case Format::Jump:
    return 0x7f;
  case Format::Indirect:
    return 0x1fc07f;
  case Format::Unary:
  case Format::IndirectPair:
    return 0x1fc000;
  default:
    return 0;
  }
}

} // namespace detail

class Instruction {
  uint32_t Word;
  Opcode ID;

  constexpr const detail::Encoding &encoding() const {
    return detail::Encodings[static_cast<unsigned>(ID)];
  }

public:
  explicit constexpr Instruction(uint32_t Word)
      : Word(Word),
        ID(detail::Prefixes.Index[Word >> (32 - detail::PrefixTable::Width)]) {
    // In particular, do not silently drop interrupt-control bits on BI.
    if (Word & detail::reservedMask(format()))
      ID = Opcode::Invalid;
  }
  constexpr Opcode opcode() const { return ID; }
  constexpr Format format() const { return encoding().Form; }
  constexpr const char *name() const { return encoding().Name; }
  constexpr unsigned rc() const { return Word & 0x7f; }
  constexpr unsigned ra() const { return (Word >> 7) & 0x7f; }
  constexpr unsigned rb() const { return (Word >> 14) & 0x7f; }
  constexpr unsigned rt() const {
    return format() == Format::RRR ? (Word >> 21) & 0x7f : rc();
  }
  constexpr unsigned i16() const { return (Word >> 7) & 0xffff; }
  constexpr unsigned i18() const { return (Word >> 7) & 0x3ffff; }
  constexpr int32_t signed7() const { return llvm::SignExtend32<7>(rb()); }
  constexpr int32_t signed10() const {
    return llvm::SignExtend32<10>(Word >> 14);
  }
  constexpr int32_t signed16() const { return llvm::SignExtend32<16>(i16()); }
  constexpr int32_t displacement() const {
    return signed10() * static_cast<int32_t>(kQuadwordBytes);
  }
  constexpr uint32_t target(uint32_t PC) const {
    const bool Relative = format() == Format::Relative || ID == Opcode::BR;
    // Sign extension adds no bits inside the local-store address.
    return ((Relative ? PC : 0u) + i16() * kInstructionBytes) &
           kInstructionMask;
  }
};

} // namespace neverd::spu

#endif // NEVERD_DECODE_SPU_INSTRUCTION_H
