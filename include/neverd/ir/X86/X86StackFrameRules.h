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

/// RETF and IRET advance by a whole frame slot, but CS and SS only read
/// the selector. The other bytes may still hold unrelated stack data.
constexpr uint16_t x86ReturnFieldReadSize(unsigned Index, uint16_t SlotBytes) {
  return Index == 1 || Index == 4 ? 2 : SlotBytes;
}

} // namespace neverd

#endif // NEVERD_IR_X86_X86STACKFRAMERULES_H
