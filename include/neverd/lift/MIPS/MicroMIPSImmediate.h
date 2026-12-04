//===- MicroMIPSImmediate.h - microMIPS scalar immediates -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_MIPS_MICROMIPSIMMEDIATE_H
#define NEVERD_LIFT_MIPS_MICROMIPSIMMEDIATE_H

#include <cstdint>

namespace neverd::mips {
/// Canonical I-format word from the decoded register fields and immediate.
constexpr uint32_t immediateForm(unsigned Opcode, unsigned RT, unsigned RS,
                                 uint16_t Immediate) {
  return (Opcode << 26) | (RS << 21) | (RT << 16) | Immediate;
}

constexpr bool isMicroUpperImmediate(unsigned Major, unsigned RT,
                                     bool Release6) {
  return Release6 ? Major == 4 : Major == 0x10 && RT == 13;
}

/// Pre-R6 LUI places its destination in rs. R6 AUI exchanges rs and rt,
/// and uses a zero source for LUI.
constexpr uint32_t microUpperImmediateWord(unsigned RT, unsigned RS,
                                           uint16_t Immediate, bool Release6) {
  return Release6 ? immediateForm(15, RT, RS, Immediate)
                  : immediateForm(15, RS, 0, Immediate);
}
} // namespace neverd::mips

#endif // NEVERD_LIFT_MIPS_MICROMIPSIMMEDIATE_H
