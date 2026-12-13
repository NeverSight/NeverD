//===- X86StackFrameRules.h - Stack-frame operand rules --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared operand widths and nesting rules for x86 stack frames.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_X86_X86STACKFRAMERULES_H
#define NEVERD_IR_X86_X86STACKFRAMERULES_H

#include <cstdint>

namespace neverd {

constexpr unsigned x86EnterNestingLevel(uint64_t Immediate) {
  return Immediate & 31;
}

/// CS and SS carry only a selector. Slot spacing still uses the operand
/// width for every entry of a far or interrupt return frame.
constexpr uint16_t x86ReturnFrameLoadBytes(unsigned Index, uint16_t SlotBytes) {
  return Index == 1 || Index == 4 ? 2 : SlotBytes;
}

} // namespace neverd

#endif // NEVERD_IR_X86_X86STACKFRAMERULES_H
