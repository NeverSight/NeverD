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
/// of the caller's return address together with bytes beside them, read as
/// the two whole slots the word straddles, whose values later passes name.
/// It holds too where the RET pops a whole slot at or below the return
/// address that its own block stored a word in that is no copy of the return
/// address, as an overwritten return address or `push reg; ret` leaves.  A
/// return address popped and pushed back elsewhere, as stack probes do, stays
/// a return, and so does a slot above it that the function never wrote.
/// \p NewTemp numbers the temporaries the lowering adds.  Returns whether it
/// lowered a return.
bool lowerX86ReturnTransfers(MedFunc &Func, Arch Architecture,
                             BinaryFormat Format,
                             const std::function<int()> &NewTemp);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86RETURNSLOT_H
