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

#include <functional>

namespace neverd {

struct MedFunc;

/// Lowers each return whose RET pops a word other than the caller's return
/// address to the X86ReturnTransfer intrinsic, the jump to that word, which
/// ends the block.  That holds where the stack pointer lies at an
/// exact offset from the entry stack pointer that is not a whole number of
/// slots, as a 16-bit LEAVE after a 32-bit push leaves it: the RET pops bytes
/// of the caller's return address together with bytes beside them.  The word
/// is read as the two whole slots it straddles, whose values later passes
/// name.  A whole-slot offset, as a stack probe that moves its return address
/// leaves, stays a return for the analyses that prove what the slot holds.
/// \p NewTemp numbers the temporaries the lowering adds.  Returns whether it
/// lowered a return.
bool lowerX86ReturnTransfers(MedFunc &Func, Arch Architecture,
                             BinaryFormat Format,
                             const std::function<int()> &NewTemp);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86RETURNSLOT_H
