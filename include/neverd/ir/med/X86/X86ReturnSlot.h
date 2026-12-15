//===- X86ReturnSlot.h - The slot an x86 RET pops ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A near RET pops its target from the stack pointer's slot, which a
/// balanced function leaves at the caller's return address.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86RETURNSLOT_H
#define NEVERD_IR_MED_X86_X86RETURNSLOT_H

#include "neverd/Common.h"

namespace neverd {

struct MedFunc;

/// Refuses \p Func with a LowToMedConversionError where a return leaves the
/// stack pointer at an exact offset from the entry stack pointer that is not
/// a whole number of slots. The RET then pops bytes of the caller's return
/// address together with others, as a 16-bit LEAVE after a 32-bit push
/// leaves it, and goes to no caller a C return names. A whole-slot offset,
/// as a stack probe that moves its return address leaves, stays for the
/// analyses that prove what the slot holds.
void requireX86ReturnSlots(const MedFunc &Func, Arch Architecture,
                           BinaryFormat Format);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86RETURNSLOT_H
