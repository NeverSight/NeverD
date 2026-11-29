//===- AllocLifetime.h - Heap allocation lifetime audit ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tracks each heap handle across a function's control-flow graph and reports
/// the three lifetime defects: a handle that is never released and never
/// escapes (leak), a handle released twice on a path (double free), and a
/// handle used after it is released (use after free).  Allocation and release
/// wrappers are recognised through per-function escape summaries so an
/// indirection such as a `malloc`/`free` forwarder does not hide the defect.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SAFETY_ALLOCLIFETIME_H
#define NEVERD_SAFETY_ALLOCLIFETIME_H

#include "neverd/safety/SafetyContext.h"
#include "neverd/safety/SafetyTypes.h"
#include "neverd/safety/SinkCatalog.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <vector>

namespace neverd::safety {

/// One native LOAD, identified by instruction address and lifted op sequence.
struct IndexedCallSourceRead {
  va_t Address;
  int Seq;
  unsigned SourceCases;
  bool AlsoStack; ///< The same occurrence can also reload a private frame.
};

struct IndexedCallBody {
  va_t Function;
  uint64_t UnreachedLoads = 0;
  uint64_t StackOnlyLoads = 0;
  std::vector<IndexedCallSourceRead> SourceReads;
};

/// A completed enumeration of source distance and destination alignment.
struct IndexedCallContext {
  unsigned Cases = 0;
  std::vector<IndexedCallBody> Bodies;
};

/// One bounded call-site query, distinct from an unrestricted callee entry.
struct IndexedCallSite {
  va_t Function, Call, Target;
  bool WrittenBeforeRead = false;
  bool ReturnedStorage = false;
  IndexedCallContext Context;

  /// A private reload has a reaching store, but it may restore unrelated data.
  bool sourceReachesOutput(const IndexedCallSourceRead &Read) const {
    return ReturnedStorage && !Read.AlsoStack;
  }
};

/// Evidence for reads with a recovered runtime index, on normal return.
struct IndexedReadOutput {
  uint64_t ReturnedValue = 0;
  uint64_t ReturnedStorage = 0;
  uint64_t NoOutput = 0;
  uint64_t OutputUnknown = 0; ///< The source bytes were proved initialized.
  uint64_t WriteUnknown = 0;
  uint64_t UnmatchedNative = 0; ///< A native indexed load has no MedIR origin.
  std::vector<IndexedCallSite> CallSites;
};

/// Counts direct MedIR loads and read-modify-write operations visited by Audit.
struct DirectReadInitialization {
  uint64_t PrecedingConstantStore = 0;
  uint64_t LocalStack = 0;
  uint64_t OutsideOrUnresolved = 0;
  uint64_t BoundedIndexStore = 0;
  IndexedReadOutput Indexed;
};

/// Run the heap-lifetime audit over every lifted function and return one
/// finding per detected defect.
std::vector<Finding> auditHeap(const AnalysisInput &In, const SinkCatalog &Cat,
                               const SafetyBudgets &Budgets);

/// Run the complete audit track, including heap lifetime and local stack
/// initialization checks.
std::vector<Finding> auditMemory(const AnalysisInput &In,
                                 const SinkCatalog &Cat,
                                 const SafetyBudgets &Budgets);

/// Return the findings already corroborated if the caller requests a stop.
std::vector<Finding> auditMemory(const AnalysisInput &In,
                                 const SinkCatalog &Cat,
                                 const SafetyBudgets &Budgets,
                                 llvm::function_ref<bool()> Canceled);

/// Collect initialization coverage in the same traversal as the audit.
std::vector<Finding> auditMemory(const AnalysisInput &In,
                                 const SinkCatalog &Cat,
                                 const SafetyBudgets &Budgets,
                                 llvm::function_ref<bool()> Canceled,
                                 DirectReadInitialization &DirectReads);

} // namespace neverd::safety

#endif // NEVERD_SAFETY_ALLOCLIFETIME_H
