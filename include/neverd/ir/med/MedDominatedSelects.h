//===- MedDominatedSelects.h - Selections a branch decides ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Fold a selection whose condition a dominating conditional branch, or its
/// own operands, decide, and a branch whose condition the branches above it
/// decide.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDDOMINATEDSELECTS_H
#define NEVERD_IR_MED_MEDDOMINATEDSELECTS_H

#include "neverd/Common.h"

namespace neverd {
struct MedFunc;

/// Replace each SELECT of \p Func whose condition a dominating conditional
/// branch decides by a copy of the arm it takes.  A branch decides its
/// condition in a successor that only its edge enters: true where it jumps,
/// false where it falls through, and so in every block that successor
/// dominates.  A selection's condition is decided where it is the branch's
/// value, or the same comparison of the same values, or the negation of
/// either.  `test rdx, rdx; je skip; ...; bsf rcx, rdx` selects RCX's old
/// value where RDX is zero, which the branch has ruled out.  A comparison
/// with zero of a value an OR with a constant sets a bit of is decided
/// anywhere: `or rax, 1; bsr r8, rax`, as Rust's sort computes a logarithm.
/// An arm that is a selection on the same condition or its negation becomes
/// the arm that one takes: `ite eq; moveq r4, #2; movne r4, #1` reads no old
/// R4.  Below such a branch, a read of a PHI that a predicated ARM load or
/// call left behind takes what the one edge its condition allows brings, if
/// that is a constant or, for a PHI that may be unset, a value from above.
/// Requires SSA; returns whether anything was folded.
bool foldDominatedSelects(MedFunc &Func);
/// Replace each read of a stack pointer that a SELECT of \p Func chose by the
/// arm it took, where a dominating branch decides the test.  ARM code can
/// return by a predicated epilogue (`addeq sp, sp, #16; popeq {r11, pc}`) and
/// go on below it where the test fails.  The SELECT stays: a call reads the
/// stack pointer without naming it.  Requires SSA; returns whether any read
/// was replaced.
bool readDecidedStackPointers(MedFunc &Func, Arch Architecture);

/// Replace each conditional branch of \p Func whose condition the branches
/// that dominate it decide by a jump to the successor it always takes.  They
/// decide it where it is the same comparison, another comparison of the same
/// two values, or one of a value they compared with another constant: a
/// compiler leaves `cmp r15d, 0x59; jg` after `cmp r15d, 0x5a; jge` where it
/// threads no jumps, and spills nothing and sets no result on the way the
/// second test never takes.  The edge goes only where another way still
/// reaches its block, and a test above a computed jump, the bound of its
/// table, stays.  Requires SSA; returns whether any branch was replaced.
bool foldDecidedBranches(MedFunc &Func);
/// At a settled scalar ARM source call, whether every path discards the
/// second argument. Requires a complete body with a single-word result.
bool armSourceSecondArgumentUnread(MedFunc &Func);

/// Replace with zero each PHI arm of \p Func that no read sees: the PHI's
/// one use is a selection later in its block that writes the PHI's own
/// register, after nothing that reads registers it does not name (a call, a
/// return, an intrinsic, a branch), and the conditional branch that leaves
/// on the arm's edge, which does not come back into the block, decides the
/// selection for its other arm.  `ite ne; ldrne r3, [r5, #0xc]; addeq r3,
/// r0, #0xc` skips the load where Z is set and then selects r0 + 12: what R3
/// held before is never read.  A merge of a register that only fed such an
/// arm goes too, where no call, return or intrinsic after it could read the
/// register before every way on writes it. For an ARM argument register the
/// proof follows copies, pure operations and successor PHIs on each feasible
/// path. A guarded load can follow an earlier selection, or another
/// guarded load, with no intervening SELECT. The same proof can discard
/// a skipped selection's old ARM register value while retaining its other
/// users. An unused entry copy can then be removed before ABI discovery.
/// Requires SSA and returns whether any arm was replaced.
bool foldUnobservedPhiArms(MedFunc &Func);

/// Replace with zero each PHI arm of \p Func that brings what an earlier
/// call left in a register, or what a register no parameter arrives in held
/// on entry, where a conditional branch has ruled out that edge wherever the
/// PHI is read, itself or through the PHIs that pass it on: no read sees the
/// arm.  Such a branch finds the opposite of what one on that edge did, of
/// values defined above the PHI, as compilers test one condition twice; or
/// it finds that another PHI of the block is not the constant it is on that
/// edge, as C++ and Rust leave a value unset where a flag or a null pointer
/// beside it says so (a Rust `Option` of a boxed trait object, whose vtable
/// is unset where its data pointer is null).  The branch must not dominate
/// the PHIs' block, so a way back through the block tests no other instance
/// of them.  A return reads the registers of the result, and a call whose
/// arguments are not bound to it those that can bring one, though neither
/// names them.  Requires SSA, the function's parameters and the last decision
/// on what it returns; returns whether any arm was replaced.
bool foldGuardedUndefinedArms(MedFunc &Func, Arch Architecture);
} // namespace neverd

#endif // NEVERD_IR_MED_MEDDOMINATEDSELECTS_H
