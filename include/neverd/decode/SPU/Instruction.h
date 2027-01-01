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
  SingleRegister,
  StopSignal,
  ReadChannel,
  WriteChannel,
  HintRegister,
  HintAbsolute,
  HintRelative,
  Scale,
  Unsigned7,
  ReadSpecial,
  WriteSpecial,
  Synchronize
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
  case Format::HintAbsolute:
  case Format::HintRelative:
  case Format::RI18:
    return 7;
  case Format::Scale:
    return 10;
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
  case Format::SingleRegister:
    return 0x1fff80;
  case Format::Jump:
    return 0x7f;
  case Format::Indirect:
    return 0x13c07f;
  case Format::IndirectPair:
    return 0x13c000;
  case Format::HintRegister:
    return 0x0f0000;
  case Format::Synchronize:
    return 0x0fffff;
  case Format::StopSignal:
  case Format::ReadChannel:
  case Format::WriteChannel:
  case Format::ReadSpecial:
  case Format::WriteSpecial:
  case Format::Unary:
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
    // D and E together are undefined. HBR with P set requires RO=0.
    if ((Word & detail::reservedMask(format())) || interruptBits() == 3 ||
        (prefetch() && branchOffset() != 0) ||
        (format() == Format::Scale && scale() > 0x7f))
      ID = Opcode::Invalid;
  }
  constexpr Opcode opcode() const { return ID; }
  constexpr Format format() const { return encoding().Form; }
  constexpr const char *name() const { return encoding().Name; }
  constexpr unsigned interruptBits() const {
    if (format() == Format::Indirect || format() == Format::IndirectPair)
      return (Word >> 18) & 3;
    return 0;
  }
  constexpr bool prefetch() const {
    return ID == Opcode::HBR && (Word & (1u << 20));
  }
  constexpr bool synchronizesChannels() const {
    return ID == Opcode::SYNC && (Word & (1u << 20));
  }
  constexpr const char *suffix() const {
    if (prefetch())
      return "p";
    if (synchronizesChannels())
      return "c";
    switch (interruptBits()) {
    case 1:
      return "e";
    case 2:
      return "d";
    default:
      return "";
    }
  }
  constexpr unsigned rc() const { return Word & 0x7f; }
  constexpr unsigned ra() const { return (Word >> 7) & 0x7f; }
  constexpr unsigned rb() const { return (Word >> 14) & 0x7f; }
  constexpr unsigned rt() const {
    return format() == Format::RRR ? (Word >> 21) & 0x7f : rc();
  }
  constexpr unsigned signal() const { return Word & 0x3fff; }
  constexpr unsigned scale() const {
    const unsigned Bias =
        ID == Opcode::CFLTS || ID == Opcode::CFLTU ? 173u : 155u;
    return Bias - ((Word >> 14) & 0xff);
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
  constexpr int32_t branchOffset() const {
    const unsigned Shift = format() == Format::HintRegister ? 14 : 23;
    const unsigned RO = ((Word >> Shift) & 3) << 7 | rc();
    return llvm::SignExtend32<9>(RO);
  }
  constexpr uint32_t hintedBranch(uint32_t PC) const {
    return (PC + branchOffset() * kInstructionBytes) & kInstructionMask;
  }
  constexpr uint32_t target(uint32_t PC) const {
    const bool Relative = format() == Format::Relative ||
                          format() == Format::HintRelative || ID == Opcode::BR;
    // Sign extension adds no bits inside the local-store address.
    return ((Relative ? PC : 0u) + i16() * kInstructionBytes) &
           kInstructionMask;
  }
};

} // namespace neverd::spu

#endif // NEVERD_DECODE_SPU_INSTRUCTION_H
