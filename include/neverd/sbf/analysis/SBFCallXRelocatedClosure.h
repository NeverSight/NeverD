//===- SBFCallXRelocatedClosure.h - Code-address closure --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Loader-rooted CALLX reachability under a stated premise about where code
/// addresses come from, for compiled Rust programs that load addresses with
/// LDDW:
///
/// - Every CALLX target is a code address the loaded image already holds
///   verbatim, as an LDDW immediate or as eight bytes at any offset outside
///   the text. No CALLX target is computed or read from the input.
/// - A word group shaped like a Rust vtable (drop glue or zero, size,
///   power-of-two alignment, then at least one code address) whose first
///   word an LDDW immediate or a data word points at is a separate object.
///   Code reaches its entries only through an address inside it.
///
/// Code words outside every such vtable, including vtable-shaped groups nothing
/// points at by their first word, and vtables that data refers to, are released
/// to every CALLX, wherever the data word starts. Any other code address is
/// released by the reachable LDDW or move that materializes it, unless every
/// path from there reaches a never-returning call that reaches no CALLX, CPI or
/// unresolved call, or a never-returning syscall, before any return, CALLX or
/// other call. Panic payloads in programs whose panic handler never formats
/// them are withheld that way. Reachability then follows control flow, direct
/// calls and released addresses from the loader entry. With MedIR available,
/// a bounded replay can additionally exclude a guarded CALLX if all its
/// incoming paths contradict a scalar predicate.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_ANALYSIS_SBFCALLXRELOCATEDCLOSURE_H
#define NEVERD_SBF_ANALYSIS_SBFCALLXRELOCATEDCLOSURE_H

#include "llvm/Support/Error.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace neverd::sbf {

struct SBFProgram;

struct CallXRelocatedClosure {
  /// False when a reachable call is neither a direct call nor a syscall.
  /// Nothing is then excluded. A syscall outside NeverD's catalogue is assumed
  /// to return; the loader's registry makes an unknown key fault.
  bool Closed = false;
  /// CALLX slots that no loader-rooted path reaches under the premise.
  std::vector<size_t> UnreachableSlots;
  /// The direct paths contradict a guard, but the closure also admits
  /// indirect entry into one or more of them. These sites remain reachable.
  /// An independent upper bound must exclude *all* listed indirect entries
  /// before the guard can be used as an exclusion.
  struct PendingGuard {
    size_t Slot;
    std::vector<size_t> IndirectEntries;
  };
  std::vector<PendingGuard> PendingGuards;
  /// Code slots that a reachable CALLX may enter.
  std::vector<size_t> ReleasedSlots;
  /// Call targets that never return and reach no CALLX, CPI or unresolved
  /// call.
  std::vector<size_t> PanicSinks;
  /// Reachable LDDW or move slots whose addresses only a panic receives.
  std::vector<size_t> PanicOnlyMaterializations;
  /// Recognized vtables, vtable-shaped groups nothing refers to by their
  /// first word, and the code words that belong to no vtable.
  size_t VTables = 0;
  size_t UnreferencedVTableShapes = 0;
  size_t LooseCodeWords = 0;
  size_t ReachableSlots = 0;
  /// Half-open slot ranges the closure reaches, LDDW continuations included,
  /// so execution traces can be checked against it.
  std::vector<std::pair<size_t, size_t>> ReachableRanges;
};

/// Fails for SBF versions that retire LDDW, where the premise does not apply.
llvm::Expected<CallXRelocatedClosure>
proveCallXRelocatedClosure(const SBFProgram &Program);

} // namespace neverd::sbf

#endif // NEVERD_SBF_ANALYSIS_SBFCALLXRELOCATEDCLOSURE_H
