//===- IntegerTrap.h - 68000 integer exceptions -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check both fault predicates and unconditional 68000 exception opcodes.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_M68K_INTEGERTRAP_H
#define NEVERD_IR_INTRINSICS_M68K_INTEGERTRAP_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <cstdint>
#include <optional>

namespace neverd::m68k {

inline constexpr const char *MalformedTrap = "malformed M68K exception guard";

struct InstructionException {
  enum Kind : uint8_t { Illegal, LineA, LineF, Trap } Operation;
  unsigned Vector;
};

/// MC68000 User's Manual, table 6-2. These instructions enter the exception
/// unconditionally. Retain the whole word because a line handler may read it.
constexpr std::optional<InstructionException>
instructionException(uint64_t Word) {
  if (Word > UINT16_MAX)
    return std::nullopt;
  if (Word == 0x4afc)
    return InstructionException{InstructionException::Illegal, 4};
  if ((Word >> 12) == 0xa)
    return InstructionException{InstructionException::LineA, 10};
  if ((Word >> 12) == 0xf)
    return InstructionException{InstructionException::LineF, 11};
  if ((Word & 0xfff0) == 0x4e40)
    return InstructionException{InstructionException::Trap,
                                32u + unsigned(Word & 15)};
  return std::nullopt;
}

constexpr std::optional<unsigned>
exceptionVector(Intrinsic Id, std::optional<uint64_t> Word = std::nullopt) {
  if (Id == Intrinsic::M68KInstructionException && Word)
    if (const auto Exception = instructionException(*Word))
      return Exception->Vector;
  switch (Id) {
#define NEVERD_M68K_INTEGER_TRAP(Name, Value, Vector, Spelling)                \
  case Intrinsic::Name:                                                        \
    return Vector;
#include "neverd/ir/intrinsics/M68K/IntegerTrap.def"
  default:
    return std::nullopt;
  }
}

constexpr bool hasTrapPredicate(Intrinsic Id) {
  return Id == Intrinsic::M68KInvalidBCD || exceptionVector(Id);
}

constexpr bool isIntegerTrap(Intrinsic Id) {
  return Id == Intrinsic::M68KInstructionException || hasTrapPredicate(Id);
}

constexpr bool validTrap(Arch Target, Intrinsic Id, unsigned OutputBytes,
                         unsigned OperandBytes, bool Plain,
                         std::optional<uint64_t> Constant) {
  if (Target != Arch::M68K || OutputBytes || !Plain)
    return false;
  if (Id == Intrinsic::M68KInstructionException)
    return OperandBytes == sizeof(uint16_t) && exceptionVector(Id, Constant);
  return hasTrapPredicate(Id) && OperandBytes == 1 &&
         (!Constant || *Constant <= 1);
}

} // namespace neverd::m68k

#endif // NEVERD_IR_INTRINSICS_M68K_INTEGERTRAP_H
