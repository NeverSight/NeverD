//===- FastPropagation.h - Changes to call facts ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Dependencies among the call facts of functions in a fast listing.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTPROPAGATION_H
#define NEVERD_LIB_FAST_FASTPROPAGATION_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <vector>

namespace neverd::fast {

/// A list of indices for each of a number of items, one after the other.
class IndexLists {
public:
  /// Stands for what is none of the items.
  static constexpr size_t None = ~size_t(0);

  void reserve(size_t Count) { Ends.reserve(Count + 1); }
  void add(size_t Index) { All.push_back(Index); }
  /// Ends the list of the next item.
  void close() { Ends.push_back(All.size()); }
  size_t size() const { return Ends.size() - 1; }
  llvm::ArrayRef<size_t> operator[](size_t Item) const {
    return llvm::ArrayRef(All).slice(Ends[Item], Ends[Item + 1] - Ends[Item]);
  }
  /// For each of \p Count items, the ones whose lists name it, in order.
  IndexLists inverted(size_t Count) const;

private:
  std::vector<size_t> All;
  /// Where the list of each item ends, from the second on.
  std::vector<size_t> Ends{0};
};

/// Finish propagation in the order of a complete scan, revisiting only
/// steps whose inputs changed. Inputs[Step] lists the functions read by a
/// step. Update returns the index of the function it changed or None.
/// The facts must converge under repeated scans in this order.
void propagateChanges(size_t Count, const IndexLists &Inputs,
                      llvm::function_ref<size_t(size_t)> Update);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTPROPAGATION_H
