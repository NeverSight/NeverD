//===- AnalysisDispatch.h - PE32 switch evidence ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An instruction can have a checked switch index and table read even
/// when the surrounding function has only a display frame.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_ANALYSISDISPATCH_H
#define NEVERD_IR_LOW_X86_ANALYSISDISPATCH_H

#include "neverd/ir/low/LowIR.h"

#include <cstdint>

namespace neverd {

/// A direct, single-table dispatch that the resolver bounded independently
/// of the bytes available for the table. A tentative list of targets has
/// neither a domain proof nor a certified load.
inline bool hasIndexedX86Dispatch(const JumpTable &Table) {
  return Table.IndexDomainAuthenticated && !Table.MutatedUnsafe &&
         Table.HasBaseAddr && !Table.ValueDispatch && !Table.IsRelative &&
         !Table.TwoLevelIndex && !Table.TwoTableSelect &&
         Table.EntrySize == sizeof(uint32_t) &&
         Table.EntryStride == Table.EntrySize && !Table.Targets.empty() &&
         Table.HasDispatchSlotMap &&
         Table.SlotIndices.size() == Table.Targets.size() &&
         !Table.StorageRanges.empty() && Table.SelectorUseRefs.size() == 1 &&
         Table.SelectorUseRefs.front().Addr != InvalidVA &&
         Table.SelectorUseRefs.front().Seq >= 0 &&
         Table.SelectorUseRefs.front().ExpectedSize != 0 &&
         Table.TableLoadAddr != InvalidVA &&
         Table.AuthenticatedTableLoads.size() == 1 &&
         Table.AuthenticatedTableLoads.front().Seq >= 0 &&
         Table.AuthenticatedTableLoads.front().Addr == Table.TableLoadAddr &&
         Table.AuthenticatedTableLoads.front().Size == Table.EntrySize;
}

/// A display frame never authorizes dropping relocation slots. Preserve a
/// resolver's independent load identity so that a source switch can check
/// whether it alone consumes that read after SSA.
inline void markX86AnalysisDispatch(JumpTable &Table) {
  Table.AnalysisOnly = true;
  Table.SuppressibleRelocationSlots.clear();
  if (!hasIndexedX86Dispatch(Table))
    Table.AuthenticatedTableLoads.clear();
}

} // namespace neverd

#endif // NEVERD_IR_LOW_X86_ANALYSISDISPATCH_H
