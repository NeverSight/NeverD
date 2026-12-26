//===- LowMaskedMerges.h - Partial register writes in full ones -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tells the writes of a register's low bytes that LowIR spells as a write of
/// the whole register.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_LOWMASKEDMERGES_H
#define NEVERD_IR_LOW_LOWMASKEDMERGES_H

#include "neverd/ir/low/LowIR.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>

namespace neverd {

/// The byte and word writes in \p Block that the lifter spells as a masked
/// merge inside one instruction, `t = R & ~low; u = t | x; R = u` (`setbe
/// r8b` keeps R8[63:8]).  The old R reaches only the bytes the merge keeps,
/// so the AND is no read of R and the copy writes only R's low bytes, as a
/// direct byte write does.  \p Writes maps the copy's op index to the bytes
/// it writes; \p Reads gets the AND's.
void findMaskedMerges(const LowBlock &Block, std::map<size_t, uint8_t> &Writes,
                      std::set<size_t> &Reads);

} // namespace neverd

#endif // NEVERD_IR_LOW_LOWMASKEDMERGES_H
