//===- FastImageNames.h - Fast image names --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Names and immutable image metadata shared by the fast route.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTIMAGENAMES_H
#define NEVERD_LIB_FAST_FASTIMAGENAMES_H

#include "FastKeys.h"

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd::fast {

/// Points into a stable listing or the index's own spelling storage.
using ListedNames = llvm::DenseMap<va_t, const std::string *>;

/// The names an image gives addresses. Built once, read by every worker.
struct ImageNames {
  explicit ImageNames(const ListedNames &Functions) : Functions(Functions) {}

  /// Function names from the unchanged inventory.
  const ListedNames &Functions;
  /// Import slots and the stubs that jump through them.
  llvm::DenseMap<va_t, std::string> Imports;
  /// A listed body may prove to be an import thunk in the first pass.
  /// A slice that tests such an address for an import needs that body.
  llvm::DenseSet<va_t> *ImportReads = nullptr;
  const std::string *importAt(va_t Address) const {
    if (!isAddressKey(Address))
      return nullptr;
    if (ImportReads)
      ImportReads->insert(Address);
    const auto Found = Imports.find(Address);
    return Found == Imports.end() ? nullptr : &Found->second;
  }
  /// The name of the listed function at \p Address, or null.
  const std::string *functionAt(va_t Address) const {
    if (!isAddressKey(Address))
      return nullptr;
    const auto Found = Functions.find(Address);
    return Found == Functions.end() ? nullptr : Found->second;
  }
  /// The stubs of imports, ascending: a jump to one leaves the function
  /// whether or not the stub is one of the functions written.
  std::vector<va_t> ImportStubs;
  /// The slot each stub the route paired with one by its jump goes through,
  /// where no import of the loader's owns the slot: a call of the stub calls
  /// what the slot holds.
  llvm::DenseMap<va_t, va_t> StubSlots;
  /// Those of them whose slot's name never returns wherever it is defined
  /// (libc::isNoReturnWhereverDefined): a call of one does not return,
  /// whichever module's routine of the name the slot holds.
  llvm::DenseSet<va_t> NeverReturningStubs;
  /// Whether the route reads a jump table's entries itself, because the
  /// loader's reads of immutable memory do not take the image's machine;
  /// and every address the loader writes at when it relocates the image,
  /// ascending.
  bool ReadsOwnTables = false;
  llvm::ArrayRef<va_t> RelocatedAt;
  /// For an ELF image, whose RelocatedAt is always there: what
  /// relativeAddresses() gives for it, by which a jump table of addresses
  /// is read.
  llvm::ArrayRef<va_t> RelativeAt;
  /// The address of its module every function starts with in the register
  /// the convention keeps for it, where the image has one such address.
  std::optional<va_t> SharedModule;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTIMAGENAMES_H
