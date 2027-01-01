//===- IndirectJumpScope.h - Jumps that stay in their function -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which jumps through a register cannot be tail calls.
///
/// A jump that no jump table explains is taken for a tail call of whatever
/// its register names (CFGBuilder::convertIndirectTailCalls).  For a switch
/// whose table was not recognized that is wrong, and nothing shows it: the
/// output calls a case label.  On x86-64 and AArch64 a jump has to prove that
/// it is a tail call (IndirectTailFrame.h).  On the machines here it counts
/// as one unless it breaks a rule every tail call keeps.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_INDIRECTJUMPSCOPE_H
#define NEVERD_LIB_IR_LOW_INDIRECTJUMPSCOPE_H

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/loader/ExceptionCommon.h"

#include <cstddef>
#include <set>

namespace neverd {

struct BinaryImage;
struct LowFunc;

/// The indirect jumps of \p Function that do not leave it, because
///
///  - its frame is still allocated: the stack pointer lies below its value at
///    the entry, so a callee would return through this frame or take it for
///    its stack arguments;
///  - the calling convention passes a callee its own address in a register,
///    and that register holds another value than the jump goes to; or
///  - the target is an address of the function's own code, or was read from a
///    table of such addresses.
///
/// These are switches and computed gotos whose targets are not known.  A jump
/// that is missing here is not proven to be a tail call.  A function that
/// takes more than \p MaxWork gives all its indirect jumps: one that large
/// has them for its switches.  Empty for the machines of IndirectTailFrame.h
/// and for those whose frames this analysis does not follow.
///
/// \p Owned is what the image states for the function's code, not a guess
/// from the next entry.  \p Entries are the known functions of the image: an
/// address one of them starts at is a call target.  \p Labels are the places
/// of the function whose addresses the image's data holds.  No branch leads to
/// them: an interpreter goes from each of its cases to the next through a table
/// of them, whose address only the code before the first keeps in a register.
std::set<va_t>
indirectJumpsWithin(const LowFunc &Function, const BinaryImage &Image,
                    ExceptionAddressRange Owned, const std::set<va_t> *Entries,
                    const std::set<va_t> &Labels = {},
                    size_t MaxWork = limits::kMaxIndirectTailFrameWork);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_INDIRECTJUMPSCOPE_H
