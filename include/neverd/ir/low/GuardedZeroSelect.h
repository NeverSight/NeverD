//===- GuardedZeroSelect.h - Selects a zero test has decided ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// `bsr r8, rdx` leaves R8 unchanged when RDX is zero, which the lifter spells
// `R8 = (RDX == 0) ? R8 : 63 - clz(RDX)`.  Compiled code tests the source
// first (`test rdx, rdx; je` before the bsr), and on the path where it is
// nonzero the old R8 is never the result: reading it would make R8 an
// incoming value the function never uses.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_GUARDEDZEROSELECT_H
#define NEVERD_IR_LOW_GUARDEDZEROSELECT_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <optional>

namespace neverd {

struct BinaryImage;

/// In each block of \p F where every incoming branch (including a loop
/// back edge) establishes that the same register is nonzero,
/// replace `SELECT d, (x == 0), a, b` on that register (or a wider view of
/// it) by `COPY d, b` while the register keeps its value. With the image,
/// also recognize an immediate reload from a proven x86 frame spill.
/// Returns the number of selects replaced.
unsigned foldGuardedZeroSelects(LowFunc &F, const BinaryImage *Image = nullptr);

/// The register known to be nonzero at the exit of this conditional branch
/// along the selected edge. A suffix ending at COND_BR suffices. A missing
/// definition supplies no proof.
std::optional<NdVar> guardedNonzeroRegister(llvm::ArrayRef<LowOp> Ops,
                                            bool Taken);

} // namespace neverd

#endif // NEVERD_IR_LOW_GUARDEDZEROSELECT_H
