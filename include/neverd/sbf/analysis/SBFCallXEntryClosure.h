//===- SBFCallXEntryClosure.h - Loader-rooted CALLX evidence ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bound guest indirect transfers from the actual VM entry, matching each EXIT
/// to invocations of its callee. An open transfer or an unfinished fixed point
/// precludes any whole-program conclusion.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_ANALYSIS_SBFCALLXENTRYCLOSURE_H
#define NEVERD_SBF_ANALYSIS_SBFCALLXENTRYCLOSURE_H

#include "llvm/Support/Error.h"

#include <cstddef>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace neverd::sbf {

struct SBFProgram;

struct CallXEntryClosure {
  size_t InstructionVisits = 0;
  size_t BlockStates = 0;
  std::set<size_t> OpenTransfers;
  /// Every definition reaching this use after a normal invocation at Entry
  /// supplies one of these raw targets. Independent of whole-program closure.
  std::map<std::pair<size_t, size_t>, std::set<size_t>> EntryLiteralTargets;
  std::vector<size_t> UnreachableSlots;
  /// Exhaustive upper bounds for the original unresolved CALLX inventory.
  /// Published only after all loader-rooted transfers have been discharged.
  std::map<size_t, std::set<size_t>> TargetSlots;
};

llvm::Expected<CallXEntryClosure>
proveCallXEntryClosure(const SBFProgram &Program,
                       bool AssumeNeverReturningSyscalls);

} // namespace neverd::sbf

#endif // NEVERD_SBF_ANALYSIS_SBFCALLXENTRYCLOSURE_H
