//===- MetadataOrder.h - Address order for loader metadata -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_METADATAORDER_H
#define NEVERD_LOADER_METADATAORDER_H

#include <algorithm>
#include <functional>
#include <vector>

namespace neverd {

/// A loader can contribute an ordered symbol table between smaller sets
/// of independently recovered entries. Keep its longest ordered run, sort
/// the rest and merge. Preserve source order at equal addresses. Even
/// many short runs need only two merges.
template <class T, class Compare = std::less<>>
void stableSortMetadata(std::vector<T> &Items, Compare Less = {}) {
  auto First = Items.begin(), Last = First;
  for (auto I = First; I != Items.end();) {
    const auto J = std::is_sorted_until(I, Items.end(), Less);
    if (J - I > Last - First) {
      First = I;
      Last = J;
    }
    I = J;
  }
  if (First != Items.begin()) {
    std::stable_sort(Items.begin(), First, Less);
    std::inplace_merge(Items.begin(), First, Last, Less);
  }
  if (Last != Items.end()) {
    std::stable_sort(Last, Items.end(), Less);
    std::inplace_merge(Items.begin(), Last, Items.end(), Less);
  }
}

} // namespace neverd

#endif // NEVERD_LOADER_METADATAORDER_H
