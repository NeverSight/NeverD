//===- FastKeys.h - Addresses that hash maps can look up -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Which addresses the fast route's hash maps of addresses can look up.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTKEYS_H
#define NEVERD_LIB_FAST_FASTKEYS_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMapInfo.h"

namespace neverd::fast {

/// Whether \p Address can be looked up in an llvm::DenseMap or DenseSet keyed
/// by addresses. Such a map keeps the two largest values for its own empty
/// and erased slots, and a lookup of either finds one of those slots, whose
/// value was never made: a name looked up there is whatever the memory
/// holds. A value the code computes may be either, and no image maps its
/// code or data there, so the route takes neither for an address of the
/// image.
inline bool isAddressKey(va_t Address) {
  return Address != llvm::DenseMapInfo<va_t>::getEmptyKey() &&
         Address != llvm::DenseMapInfo<va_t>::getTombstoneKey();
}

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTKEYS_H
