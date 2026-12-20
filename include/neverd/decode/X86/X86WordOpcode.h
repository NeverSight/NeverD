//===- X86WordOpcode.h - Opcode names in 16-bit mode -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the NE listing and the x86 lifter in agreement about implicit
/// operand widths. Only use this after decoding in CS_MODE_16.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_X86_X86WORDOPCODE_H
#define NEVERD_DECODE_X86_X86WORDOPCODE_H

#include "capstone/capstone.h"

namespace neverd {

struct X86WordOpcode {
  unsigned Id;
  const char *Mnemonic;
};

/// Capstone groups these with relative branches but omits CS_GRP_JUMP.
inline bool isX86LoopOpcode(unsigned Id) {
  return Id == X86_INS_LOOP || Id == X86_INS_LOOPE || Id == X86_INS_LOOPNE;
}

inline X86WordOpcode x86WordOpcode(const cs_insn &I) {
  // Capstone reports the 32-bit siblings in either operand size. An
  // address-size prefix alone does not change the width of AX.
  if (I.detail && I.detail->x86.prefix[2] != X86_PREFIX_OPSIZE &&
      !I.detail->x86.op_count) {
    if (I.id == X86_INS_CWDE && I.detail->x86.opcode[0] == 0x98)
      return {X86_INS_CBW, "cbw"};
    if (I.id == X86_INS_CDQ && I.detail->x86.opcode[0] == 0x99)
      return {X86_INS_CWD, "cwd"};
  }
  return {I.id, I.mnemonic};
}

} // namespace neverd

#endif // NEVERD_DECODE_X86_X86WORDOPCODE_H
