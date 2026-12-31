//===- InstructionIDs.h - Native 68000 instruction IDs ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Physical instruction IDs and shared condition-code mappings.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_M68K_INSTRUCTIONIDS_H
#define NEVERD_DECODE_M68K_INSTRUCTIONIDS_H

#include "capstone/capstone.h"

namespace neverd::m68k {

/// On the original 68000 the two emulator lines take different exceptions.
/// Keep them distinct from ILLEGAL, TRAP and later coprocessor instructions.
inline constexpr unsigned LineAId = M68K_INS_ENDING + 1;
inline constexpr unsigned LineFId = M68K_INS_ENDING + 2;

struct Opcode {
  unsigned Id;
  const char *Name;
};

/// The physical IDs include aliases and do not run in condition order.
inline constexpr Opcode TrapConditions[] = {
    {M68K_INS_TRAPT, "trapt"},   {M68K_INS_TRAPF, "trapf"},
    {M68K_INS_TRAPHI, "traphi"}, {M68K_INS_TRAPLS, "trapls"},
    {M68K_INS_TRAPCC, "trapcc"}, {M68K_INS_TRAPCS, "trapcs"},
    {M68K_INS_TRAPNE, "trapne"}, {M68K_INS_TRAPEQ, "trapeq"},
    {M68K_INS_TRAPVC, "trapvc"}, {M68K_INS_TRAPVS, "trapvs"},
    {M68K_INS_TRAPPL, "trappl"}, {M68K_INS_TRAPMI, "trapmi"},
    {M68K_INS_TRAPGE, "trapge"}, {M68K_INS_TRAPLT, "traplt"},
    {M68K_INS_TRAPGT, "trapgt"}, {M68K_INS_TRAPLE, "traple"}};

} // namespace neverd::m68k

#endif // NEVERD_DECODE_M68K_INSTRUCTIONIDS_H
