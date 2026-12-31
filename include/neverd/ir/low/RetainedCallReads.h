//===- RetainedCallReads.h - Cached entry reads -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_RETAINEDCALLREADS_H
#define NEVERD_IR_LOW_RETAINEDCALLREADS_H

#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/DenseMap.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace neverd {

/// The entry reads of one completed call graph. The caller supplies weak
/// references to immutable effects that may occur in another graph. A
/// reference does not extend a cached body's lifetime or permit reuse by
/// address alone.
struct RetainedCallReads {
  struct Record {
    std::weak_ptr<const LocalRegisterEffect> Owner;
    std::optional<GPRFamilyMask> Writes;
    bool SavesVectorArguments = false;
    // Recompute a default return width after explicit reads stabilize.
    // Seeding a later solve with it would make it look like an observation.
    bool ReturnDefault = false;
    enum { None, Complete, Partial } Kind = None;
    GPRReadWidths Widths{};
    // Only bodies with no tail classification to redo can refer to a row.
    size_t DependencyRow = SIZE_MAX;
  };
  llvm::DenseMap<va_t, Record> Entries;
  // Each row stores the addresses named in one immutable body's steps.
  // Row numbers are local to this solve. Targets can change between solves.
  std::vector<size_t> DependencyStarts;
  std::vector<va_t> Dependencies;
  GPRFamilyMask Volatile = 0;
  GPRFamilyMask Arguments = 0;
};

/// ReadsAndWrites only promises EntryReads, MayWrite and BodyMayWrite.
/// Intermediate stack summaries may still be needed for register reads.
enum class CallRegisterOutput { All, ReadsAndWrites };

/// Solve the current graph with no external call contracts. Next starts
/// with only this run's owners. Previous, when present, stays immutable.
CallRegisterSummaries solveRetainingCallReads(
    const LocalRegisterEffectRefs &Funcs, GPRFamilyMask VolatileFamilies,
    GPRFamilyMask ArgumentFamilies, const RetainedCallReads *Previous,
    RetainedCallReads &Next,
    CallRegisterOutput Output = CallRegisterOutput::All);

} // namespace neverd

#endif // NEVERD_IR_LOW_RETAINEDCALLREADS_H
