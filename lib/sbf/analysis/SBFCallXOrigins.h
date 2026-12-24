//===- SBFCallXOrigins.h - Relocated code address sources -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Optional provenance retained by the relocated closure. The conditional
/// analyses must account for every source, including unaligned data and
/// overlapping table shapes, before narrowing a released entry.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SBF_ANALYSIS_SBFCALLXORIGINS_H
#define NEVERD_LIB_SBF_ANALYSIS_SBFCALLXORIGINS_H

#include "neverd/sbf/analysis/SBFCallXRelocatedClosure.h"

#include "llvm/ADT/DenseMap.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd::sbf::callx {

struct Origins {
  struct Table {
    uint64_t Base;
    std::optional<size_t> Drop;
    std::vector<size_t> Methods;
  };

  std::vector<Table> Tables;
  /// Including packed occurrences. Removing one owner of a code word
  /// cannot remove another occurrence outside the table.
  std::vector<std::pair<uint64_t, size_t>> CodeWords;
  llvm::DenseMap<size_t, std::vector<size_t>> Releases;
  std::set<size_t> AlwaysReleased;
  std::set<size_t> NoReturn;
};

llvm::Expected<CallXRelocatedClosure>
relocatedClosure(const SBFProgram &Program, Origins *Sources);

} // namespace neverd::sbf::callx

#endif // NEVERD_LIB_SBF_ANALYSIS_SBFCALLXORIGINS_H
