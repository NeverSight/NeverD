//===- InstructionIDs.h - Native 68000 instruction IDs ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Additional physical instruction IDs for encodings with no Capstone ID.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_M68K_INSTRUCTIONIDS_H
#define NEVERD_DECODE_M68K_INSTRUCTIONIDS_H

#include "capstone/capstone.h"

namespace neverd::m68k {

/// On the original 68000 the two emulator lines take different exceptions.
/// Keep them distinct from ILLEGAL, TRAP and later coprocessor instructions.
inline constexpr unsigned LineAId = M68K_INS_ENDING + 1;
inline constexpr unsigned LineFId = M68K_INS_ENDING + 2;

} // namespace neverd::m68k

#endif // NEVERD_DECODE_M68K_INSTRUCTIONIDS_H
